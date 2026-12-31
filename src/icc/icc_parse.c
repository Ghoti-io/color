/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Color.
 *
 * Ghoti.io Color is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Color is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Parse ICC v2/v4 matrix/TRC and LUT (mft1/mft2/mAB) profiles.
 */

#include "icc_internal.h"
#include "icc_lut.h"

#include <ghoti.io/color/cicp.h>
#include <ghoti.io/color/math.h>

#include "../math/matrix_internal.h"
#include "../transfer/transfer_internal.h"

#include <ghoti.io/security/md5.h>

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>
#include <math.h>
#include <string.h>

static void * gcol_alloc(const GCOL_Allocator * a, size_t n, size_t sz) {
  return a->calloc_fn(a->ctx, n, sz);
}

/** Points, less one, that a gray table is resampled to at least. */
#define GCOL_ICC_GRAY_LAB_STEPS 4095u

/**
 * Turn a gray TRC whose output is PCSLAB L* into one whose output is relative
 * luminance, which is what a description and a transform hold.  ICC.1 F.2: the
 * TRC gives the achromatic channel from 0 to 1, and that times the PCS white's
 * values is the connection value, so L* = 100 kTRC(device), with a* = b* = 0,
 * and Y = f^-1((L* + 16) / 116) as CIE 15 defines L*.
 *
 * A straight kTRC makes that CIE's own two-segment curve, which
 * parametricCurveType function 3 states exactly.  Any other is tabulated, with
 * every node of a sampled kTRC among the table's points.
 */
static GCOL_Result gray_lab_to_luminance(
    const GCOL_Allocator * alloc, gcol_icc_curve_t * curve) {
  if (curve->kind == GCOL_ICC_CURVE_IDENTITY) {
    curve->kind = GCOL_ICC_CURVE_PARAMETRIC;
    curve->para_function = 3u;
    curve->para_count = 5u;
    curve->para[0] = 3.0;
    curve->para[1] = 100.0 / 116.0;
    curve->para[2] = 16.0 / 116.0;
    curve->para[3] = 100.0 * 27.0 / 24389.0;
    curve->para[4] = 0.08;
    return GCOL_OK;
  }
  size_t steps = GCOL_ICC_GRAY_LAB_STEPS;
  if (curve->kind == GCOL_ICC_CURVE_SAMPLED) {
    const size_t nodes = curve->sample_count - 1u;
    steps = nodes >= steps ? nodes : nodes * ((steps + nodes - 1u) / nodes);
  }
  uint16_t * table =
      (uint16_t *)gcol_alloc(alloc, steps + 1u, sizeof(uint16_t));
  if (!table) {
    return GCOL_ERR_OOM;
  }
  for (size_t i = 0; i <= steps; i++) {
    double t = 0.0;
    GCOL_Result r =
        gcol_icc_curve_decode(curve, (double)i / (double)steps, &t);
    if (r != GCOL_OK) {
      alloc->free_fn(alloc->ctx, table);
      return r;
    }
    const double L = 100.0 * t;
    const double f = (L + 16.0) / 116.0;
    double Y = L > 8.0 ? f * f * f : L * 27.0 / 24389.0;
    Y = Y > 1.0 ? 1.0 : (Y > 0.0 ? Y : 0.0);
    table[i] = (uint16_t)(Y * 65535.0 + 0.5);
  }
  gcol_icc_curve_clear(curve, alloc);
  curve->kind = GCOL_ICC_CURVE_SAMPLED;
  curve->samples = table;
  curve->sample_count = steps + 1u;
  return GCOL_OK;
}

/* True when [offset, offset + length) lies inside size bytes.  Written without
 * the addition, which wraps where size_t is 32 bits. */
static bool in_range(size_t size, uint32_t offset, uint32_t length) {
  return (size_t)offset <= size && (size_t)length <= size - (size_t)offset;
}

static GCOL_Result read_xyz_tag(const unsigned char * bytes, size_t size,
    uint32_t offset, uint32_t tag_size, double out[3]) {
  if (tag_size < 20u || !in_range(size, offset, tag_size)) {
    return GCOL_ERR_CORRUPT;
  }
  const unsigned char * p = bytes + offset;
  if (gcol_icc_read_u32(p) != GCOL_ICC_SIG_XYZ_TYPE) {
    return GCOL_ERR_CORRUPT;
  }
  out[0] = gcol_icc_read_s15f16(p + 8);
  out[1] = gcol_icc_read_s15f16(p + 12);
  out[2] = gcol_icc_read_s15f16(p + 16);
  return GCOL_OK;
}

/* A TRC tag: curveType or parametricCurveType. */
static GCOL_Result read_trc_tag(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * bytes, size_t size,
    uint32_t offset, uint32_t tag_size, gcol_icc_curve_t * out) {
  if (tag_size < 12u || !in_range(size, offset, tag_size)) {
    return GCOL_ERR_CORRUPT;
  }
  const unsigned char * p = bytes + offset;
  const uint32_t type = gcol_icc_read_u32(p);
  if (type != GCOL_ICC_SIG_CURV && type != GCOL_ICC_SIG_PARA) {
    return GCOL_ERR_UNSUPPORTED;
  }
  size_t consumed = 0;
  return gcol_icc_read_curve(alloc, lim, p, tag_size, out, &consumed);
}

/* multiLocalizedUnicodeType: the first English record, else the first, as
 * UTF-8. */
static GCOL_Result read_mluc(const GCOL_Allocator * alloc,
    const unsigned char * p, size_t tag_size, char ** out) {
  if (tag_size < 16u) {
    return GCOL_ERR_CORRUPT;
  }
  const uint32_t count = gcol_icc_read_u32(p + 8);
  const uint32_t record = gcol_icc_read_u32(p + 12);
  if (count == 0u) {
    return GCOL_OK;
  }
  if (record < 12u || (size_t)count > (tag_size - 16u) / record) {
    return GCOL_ERR_CORRUPT;
  }
  const unsigned char * pick = p + 16;
  for (uint32_t i = 0; i < count; i++) {
    const unsigned char * r = p + 16 + (size_t)i * record;
    if (r[0] == 'e' && r[1] == 'n') {
      pick = r;
      break;
    }
  }
  const uint32_t length = gcol_icc_read_u32(pick + 4);
  const uint32_t offset = gcol_icc_read_u32(pick + 8);
  if (!in_range(tag_size, offset, length)) {
    return GCOL_ERR_CORRUPT;
  }
  const size_t units = length / 2u;
  /* At most three bytes of UTF-8 to a UTF-16 unit (four to a pair). */
  char * text = (char *)gcol_alloc(alloc, units * 3u + 1u, 1);
  if (!text) {
    return GCOL_ERR_OOM;
  }
  const unsigned char * s = p + offset;
  size_t n = 0;
  for (size_t i = 0; i < units; i++) {
    uint32_t c = gcol_icc_read_u16(s + 2u * i);
    if (c == 0u) {
      break;
    }
    if (c >= 0xD800u && c <= 0xDFFFu) {
      const uint32_t low = i + 1u < units ? gcol_icc_read_u16(s + 2u * i + 2u)
                                          : 0u;
      if (c <= 0xDBFFu && low >= 0xDC00u && low <= 0xDFFFu) {
        c = 0x10000u + ((c - 0xD800u) << 10) + (low - 0xDC00u);
        i++;
      }
      else {
        c = 0xFFFDu;
      }
    }
    if (c < 0x80u) {
      text[n++] = (char)c;
    }
    else if (c < 0x800u) {
      text[n++] = (char)(0xC0u | (c >> 6));
      text[n++] = (char)(0x80u | (c & 0x3Fu));
    }
    else if (c < 0x10000u) {
      text[n++] = (char)(0xE0u | (c >> 12));
      text[n++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
      text[n++] = (char)(0x80u | (c & 0x3Fu));
    }
    else {
      text[n++] = (char)(0xF0u | (c >> 18));
      text[n++] = (char)(0x80u | ((c >> 12) & 0x3Fu));
      text[n++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
      text[n++] = (char)(0x80u | (c & 0x3Fu));
    }
  }
  text[n] = '\0';
  *out = text;
  return GCOL_OK;
}

static GCOL_Result read_desc_tag(const GCOL_Allocator * alloc,
    const unsigned char * bytes, size_t size, uint32_t offset,
    uint32_t tag_size, char ** out) {
  *out = NULL;
  if (tag_size < 12u || !in_range(size, offset, tag_size)) {
    return GCOL_ERR_CORRUPT;
  }
  const unsigned char * p = bytes + offset;
  if (gcol_icc_read_u32(p) == GCOL_ICC_SIG_MLUC) {
    return read_mluc(alloc, p, tag_size, out);
  }
  if (gcol_icc_read_u32(p) != GCOL_ICC_SIG_DESC_TYPE) {
    return GCOL_OK;
  }
  uint32_t ascii_len = gcol_icc_read_u32(p + 8);
  if (ascii_len == 0u || (size_t)ascii_len > (size_t)tag_size - 12u) {
    return GCOL_ERR_CORRUPT;
  }
  if (p[12 + ascii_len - 1u] != 0) {
    return GCOL_ERR_CORRUPT;
  }
  /* The form is 7-bit ASCII and the answer is UTF-8: a byte outside it, of
   * whatever code page, becomes U+FFFD (three bytes). */
  char * copy = (char *)gcol_alloc(alloc, (size_t)ascii_len * 3u, 1);
  if (!copy) {
    return GCOL_ERR_OOM;
  }
  size_t n = 0;
  for (uint32_t i = 0; i < ascii_len && p[12 + i] != 0; i++) {
    if (p[12 + i] < 0x80u) {
      copy[n++] = (char)p[12 + i];
    }
    else {
      memcpy(copy + n, "\xEF\xBF\xBD", 3);
      n += 3;
    }
  }
  copy[n] = '\0';
  *out = copy;
  return GCOL_OK;
}

/* ::GCOL_OK and the tag's place; ::GCOL_ERR_UNSUPPORTED when the table has no
 * such tag; ::GCOL_ERR_CORRUPT when it names bytes that are not there. */
static GCOL_Result find_tag(const unsigned char * bytes, size_t size,
    uint32_t tag_count, uint32_t sig, uint32_t * offset, uint32_t * tag_size) {
  for (uint32_t i = 0; i < tag_count; i++) {
    const unsigned char * e =
        bytes + GCOL_ICC_HEADER_SIZE + 4u + (size_t)i * GCOL_ICC_TAG_ENTRY_SIZE;
    if (gcol_icc_read_u32(e) == sig) {
      *offset = gcol_icc_read_u32(e + 4);
      *tag_size = gcol_icc_read_u32(e + 8);
      if (*tag_size == 0u || !in_range(size, *offset, *tag_size)) {
        return GCOL_ERR_CORRUPT;
      }
      return GCOL_OK;
    }
  }
  return GCOL_ERR_UNSUPPORTED;
}

/* find_tag() for a tag the profile cannot be read without. */
static GCOL_Result need_tag(const unsigned char * bytes, size_t size,
    uint32_t tag_count, uint32_t sig, uint32_t * offset, uint32_t * tag_size) {
  GCOL_Result r = find_tag(bytes, size, tag_count, sig, offset, tag_size);
  return r == GCOL_ERR_UNSUPPORTED ? GCOL_ERR_CORRUPT : r;
}

/* chad, lumi and cicp: each optional, each wrong if present and malformed. */
static GCOL_Result read_optional_tags(const unsigned char * p, size_t size,
    uint32_t tag_count, GCOL_ICC_Profile * prof) {
  uint32_t off = 0, tsz = 0;
  GCOL_Result r =
      find_tag(p, size, tag_count, GCOL_ICC_SIG_CHAD, &off, &tsz);
  if (r == GCOL_OK) {
    if (tsz < 8u + 36u || gcol_icc_read_u32(p + off) != GCOL_ICC_SIG_SF32) {
      return GCOL_ERR_CORRUPT;
    }
    for (int i = 0; i < 9; i++) {
      prof->chad[i] = gcol_icc_read_s15f16(p + off + 8 + 4 * i);
    }
    prof->has_chad = true;
  }
  else if (r != GCOL_ERR_UNSUPPORTED) {
    return r;
  }

  r = find_tag(p, size, tag_count, GCOL_ICC_SIG_LUMI, &off, &tsz);
  if (r == GCOL_OK) {
    double xyz[3];
    r = read_xyz_tag(p, size, off, tsz, xyz);
    if (r != GCOL_OK) {
      return r;
    }
    prof->luminance = xyz[1] > 0.0 ? xyz[1] : 0.0;
  }
  else if (r != GCOL_ERR_UNSUPPORTED) {
    return r;
  }

  r = find_tag(p, size, tag_count, GCOL_ICC_SIG_CICP, &off, &tsz);
  if (r == GCOL_OK) {
    if (tsz < 12u || gcol_icc_read_u32(p + off) != GCOL_ICC_SIG_CICP) {
      return GCOL_ERR_CORRUPT;
    }
    memcpy(prof->cicp, p + off + 8, 4);
    prof->has_cicp = true;
  }
  else if (r != GCOL_ERR_UNSUPPORTED) {
    return r;
  }
  return GCOL_OK;
}

static GCOL_Result compute_profile_id(const GCOL_Allocator * alloc,
    const unsigned char * bytes, size_t size, unsigned char out[16]) {
  if (size < GCOL_ICC_HEADER_SIZE) {
    return GCOL_ERR_CORRUPT;
  }
  unsigned char * tmp = (unsigned char *)gcol_alloc(alloc, size, 1);
  if (!tmp) {
    return GCOL_ERR_OOM;
  }
  memcpy(tmp, bytes, size);
  memset(tmp + 44, 0, 4);
  memset(tmp + 64, 0, 4);
  memset(tmp + 84, 0, 16);
  GSEC_Result hr = gsec_md5(tmp, size, out);
  alloc->free_fn(alloc->ctx, tmp);
  if (hr != GSEC_OK) {
    return GCOL_ERR_INTERNAL;
  }
  return GCOL_OK;
}

/** The table tags read so far, so that tags naming one element share it. */
typedef struct {
  uint32_t offset[6];
  uint32_t size[6];
  gcol_icc_lut_t * lut[6];
  unsigned count;
} gcol_lut_seen_t;

/**
 * Parse one AToB/BToA tag into @p out_slot.
 * Missing tag leaves *out_slot NULL and returns GCOL_OK.
 *
 * ICC.1 7.3.1 lets tags name one element, with the same offset and size, and
 * forbids elements that overlap in part.  Both are held to here, which keeps
 * what is decoded in proportion to the profile's bytes.
 * @p pcs_to_device selects B2A channel rules (PCS in, device out).
 */
static GCOL_Result load_a2b_tag(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * p, size_t size,
    uint32_t tag_count, uint32_t data_space, bool pcs_lab, uint32_t sig,
    bool pcs_to_device, gcol_lut_seen_t * seen,
    gcol_icc_lut_t ** out_slot) {
  *out_slot = NULL;
  uint32_t off = 0, tsz = 0;
  const GCOL_Result found = find_tag(p, size, tag_count, sig, &off, &tsz);
  if (found != GCOL_OK) {
    return found == GCOL_ERR_UNSUPPORTED ? GCOL_OK : found;
  }
  for (unsigned i = 0; i < seen->count; i++) {
    if (seen->offset[i] == off && seen->size[i] == tsz) {
      /* An AToB and a BToA read an element differently. */
      if (seen->lut[i]->pcs_to_device == pcs_to_device) {
        *out_slot = seen->lut[i];
        return GCOL_OK;
      }
    }
    else if ((size_t)off < (size_t)seen->offset[i] + seen->size[i] &&
        (size_t)seen->offset[i] < (size_t)off + tsz) {
      return GCOL_ERR_CORRUPT;
    }
  }
  gcol_icc_lut_t * lut =
      (gcol_icc_lut_t *)gcol_alloc(alloc, 1, sizeof(gcol_icc_lut_t));
  if (!lut) {
    return GCOL_ERR_OOM;
  }
  lut->e[0] = lut->e[4] = lut->e[8] = 1.0;
  GCOL_Result lr = gcol_icc_lut_parse(alloc, lim, p + off, tsz, pcs_lab, lut);
  if (lr != GCOL_OK) {
    gcol_icc_lut_clear(lut, alloc);
    alloc->free_fn(alloc->ctx, lut);
    return lr;
  }
  if (!lut->mft && lut->b_to_a != pcs_to_device) {
    gcol_icc_lut_clear(lut, alloc);
    alloc->free_fn(alloc->ctx, lut);
    return GCOL_ERR_CORRUPT;
  }
  uint8_t expect = 0;
  if (data_space == GCOL_ICC_SIG_RGB || data_space == GCOL_ICC_SIG_LAB) {
    expect = 3;
  } else if (data_space == GCOL_ICC_SIG_CMYK) {
    expect = 4;
  } else if (data_space == GCOL_ICC_SIG_GRAY) {
    expect = 1;
  }
  if (pcs_to_device) {
    if (lut->input_chan < 3u || (expect != 0 && lut->output_chan != expect)) {
      gcol_icc_lut_clear(lut, alloc);
      alloc->free_fn(alloc->ctx, lut);
      return GCOL_ERR_CORRUPT;
    }
    lut->pcs_to_device = true;
  } else {
    if (expect != 0 && lut->input_chan != expect) {
      gcol_icc_lut_clear(lut, alloc);
      alloc->free_fn(alloc->ctx, lut);
      return GCOL_ERR_CORRUPT;
    }
    if (lut->output_chan < 3u) {
      gcol_icc_lut_clear(lut, alloc);
      alloc->free_fn(alloc->ctx, lut);
      return GCOL_ERR_CORRUPT;
    }
  }
  seen->offset[seen->count] = off;
  seen->size[seen->count] = tsz;
  seen->lut[seen->count] = lut;
  seen->count++;
  *out_slot = lut;
  return GCOL_OK;
}

static const double pcs_white[3] = {0.9642, 1.0, 0.8249};

/* A colorant may sum to a negative number (ACES AP0's blue does); only a zero
 * sum has no chromaticity. */
static void xyz_to_xy(const double xyz[3], GCOL_Chromaticity * c) {
  const double sum = xyz[0] + xyz[1] + xyz[2];
  if (sum == 0.0) {
    c->x = 0.0;
    c->y = 0.0;
    return;
  }
  c->x = xyz[0] / sum;
  c->y = xyz[1] / sum;
}

static void matrix_to_gamut(
    const double m[9], const double white[3], GCOL_Gamut * g) {
  GCOL_Chromaticity * primary[3] = {&g->red, &g->green, &g->blue};
  for (int c = 0; c < 3; c++) {
    const double column[3] = {m[c], m[3 + c], m[6 + c]};
    xyz_to_xy(column, primary[c]);
  }
  xyz_to_xy(white, &g->white);
}

static bool matrix_near(const double a[9], const double b[9], double tol) {
  for (int i = 0; i < 9; i++) {
    if (gmath_fabs(a[i] - b[i]) > tol) {
      return false;
    }
  }
  return true;
}

static GCOL_Chromaticity d50_chromaticity(void) {
  GCOL_Chromaticity c;
  xyz_to_xy(pcs_white, &c);
  return c;
}

/** Try to name the gamut by matching D50-adapted published colorants. */
static bool match_named_gamut(const double rgb_to_xyz_d50[9], GCOL_Gamut * out) {
  for (int p = (int)GCOL_PRIMARIES_UNKNOWN + 1; p < (int)GCOL_PRIMARIES_COUNT;
       p++) {
    GCOL_Gamut g;
    if (!gcol_gamut_named((GCOL_Primaries)p, &g)) {
      continue;
    }
    double m_native[9];
    double adapt[9];
    if (gcol_gamut_to_xyz(&g, m_native) != GCOL_OK ||
        gcol_chromatic_adapt(g.white, d50_chromaticity(), GCOL_CAT_BRADFORD,
            adapt) != GCOL_OK) {
      continue;
    }
    double m_d50[9];
    gcol_mat3_mul(adapt, m_native, m_d50);
    /* s15Fixed16 and published tables agree to ~2e-4. */
    if (matrix_near(m_d50, rgb_to_xyz_d50, 0.0005)) {
      *out = g;
      return true;
    }
  }
  return false;
}

/** The white and, for RGB, the primaries the profile's data was made under. */
static void recover_gamut(
    const GCOL_ICC_Profile * profile, GCOL_Color_Info * out) {
  const bool rgb = profile->has_rgb_matrix;

  /* chad is the adaptation that was applied, so undoing it is the answer. */
  double inverse[9];
  if (profile->has_chad && gcol_mat3_inv(profile->chad, inverse)) {
    double white[3];
    gcol_mat3_vec(inverse, pcs_white, white);
    GCOL_Gamut g = {{0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}};
    if (rgb) {
      double native[9];
      gcol_mat3_mul(inverse, profile->rgb_to_xyz_d50, native);
      matrix_to_gamut(native, white, &g);
      /* The file's numbers carry 1/65536 of rounding; a named space is
       * stated by its published values. */
      const GCOL_Primaries named = gcol_gamut_identify(&g, 2e-4);
      GCOL_Gamut published;
      if (gcol_gamut_named(named, &published)) {
        g = published;
      }
    }
    else {
      xyz_to_xy(white, &g.white);
    }
    out->gamut = g;
    out->white_stated = true;
    out->primaries_stated = rgb;
    return;
  }

  if (rgb && match_named_gamut(profile->rgb_to_xyz_d50, &out->gamut)) {
    out->primaries_stated = true;
    out->white_stated = true;
    return;
  }

  /* Before version 4 a display profile's wtpt held the display's own white,
   * with the colorants adapted to D50 and nothing saying how.  Bradford is
   * the adaptation ICC.1 Annex E recommends. */
  bool off_d50 = false;
  for (int i = 0; i < 3; i++) {
    off_d50 = off_d50 || gmath_fabs(profile->wtpt[i] - pcs_white[i]) > 1e-3;
  }
  const bool native_wtpt = (profile->version >> 24) < 4u &&
      profile->profile_class == GCOL_ICC_SIG_MNTR && off_d50;

  if (!rgb) {
    xyz_to_xy(profile->wtpt, &out->gamut.white);
    out->white_stated = true;
    return;
  }

  if (native_wtpt) {
    GCOL_Chromaticity white;
    xyz_to_xy(profile->wtpt, &white);
    double back[9];
    if (gcol_chromatic_adapt(d50_chromaticity(), white, GCOL_CAT_BRADFORD,
            back) == GCOL_OK) {
      double native[9];
      gcol_mat3_mul(back, profile->rgb_to_xyz_d50, native);
      matrix_to_gamut(native, profile->wtpt, &out->gamut);
      out->primaries_stated = true;
      out->white_stated = true;
      return;
    }
  }

  /* The colorants as they stand, under the white they add up to, so that the
   * description's matrix is the profile's matrix. */
  double sum[3];
  for (int r = 0; r < 3; r++) {
    sum[r] = profile->rgb_to_xyz_d50[3 * r] +
        profile->rgb_to_xyz_d50[3 * r + 1] +
        profile->rgb_to_xyz_d50[3 * r + 2];
  }
  matrix_to_gamut(profile->rgb_to_xyz_d50, sum, &out->gamut);
  out->primaries_stated = true;
  out->white_stated = true;
}

GCOL_API GCOL_Result gcol_icc_parse(const GCOL_Allocator * alloc,
    const GCOL_Limits * limits, const void * bytes, size_t size,
    GCOL_ICC_Profile ** out) {
  if (!out) {
    return GCOL_ERR_INVALID;
  }
  *out = NULL;
  if (!bytes) {
    return GCOL_ERR_INVALID;
  }
  if (!alloc) {
    alloc = gcol_allocator_default();
  }

  GCOL_Limits lim;
  gcol_icc_limits_resolve(limits, &lim);
  if (size > lim.profile_bytes) {
    return GCOL_ERR_LIMIT;
  }
  if (size < GCOL_ICC_HEADER_SIZE + 4u) {
    return GCOL_ERR_FORMAT;
  }

  const unsigned char * p = (const unsigned char *)bytes;
  uint32_t declared = gcol_icc_read_u32(p);
  if (declared != (uint32_t)size) {
    /* Tolerate a declared size that equals the buffer; refuse shadow. */
    if (declared < GCOL_ICC_HEADER_SIZE || (size_t)declared > size) {
      return GCOL_ERR_CORRUPT;
    }
    size = declared;
  }
  if (gcol_icc_read_u32(p + 36) != GCOL_ICC_SIG_ACSP) {
    return GCOL_ERR_FORMAT;
  }

  uint32_t tag_count = gcol_icc_read_u32(p + GCOL_ICC_HEADER_SIZE);
  if ((size_t)tag_count > lim.tag_count) {
    return GCOL_ERR_LIMIT;
  }
  size_t table_end =
      GCOL_ICC_HEADER_SIZE + 4u + (size_t)tag_count * GCOL_ICC_TAG_ENTRY_SIZE;
  if (table_end > size) {
    return GCOL_ERR_CORRUPT;
  }

  GCOL_ICC_Profile * prof =
      (GCOL_ICC_Profile *)gcol_alloc(alloc, 1, sizeof(GCOL_ICC_Profile));
  if (!prof) {
    return GCOL_ERR_OOM;
  }
  prof->alloc = *alloc;
  prof->size = (uint32_t)size;
  prof->version = gcol_icc_read_u32(p + 8);
  prof->profile_class = gcol_icc_read_u32(p + 12);
  prof->data_space = gcol_icc_read_u32(p + 16);
  prof->pcs = gcol_icc_read_u32(p + 20);
  uint32_t intent = gcol_icc_read_u32(p + 64);
  if (intent >= (uint32_t)GCOL_INTENT_COUNT) {
    intent = (uint32_t)GCOL_INTENT_PERCEPTUAL;
  }
  prof->intent = (GCOL_Rendering_Intent)intent;

  GCOL_Result idr = compute_profile_id(alloc, p, size, prof->profile_id);
  if (idr != GCOL_OK) {
    gcol_icc_free(prof);
    return idr;
  }

  uint32_t off = 0, tsz = 0;
  GCOL_Result opt = read_optional_tags(p, size, tag_count, prof);
  if (opt != GCOL_OK) {
    gcol_icc_free(prof);
    return opt;
  }
  opt = find_tag(p, size, tag_count, GCOL_ICC_SIG_DESC, &off, &tsz);
  if (opt == GCOL_OK) {
    opt = read_desc_tag(alloc, p, size, off, tsz, &prof->description);
  }
  if (opt != GCOL_OK && opt != GCOL_ERR_UNSUPPORTED) {
    gcol_icc_free(prof);
    return opt;
  }

  const bool pcs_xyz = (prof->pcs == GCOL_ICC_SIG_XYZ);
  const bool pcs_lab = (prof->pcs == GCOL_ICC_SIG_LAB);
  if (!pcs_xyz && !pcs_lab) {
    gcol_icc_free(prof);
    return GCOL_ERR_UNSUPPORTED;
  }

  /* Load A2B1/A2B0/A2B2 independently so intent can select without inventing. */
  gcol_lut_seen_t seen = {{0}, {0}, {NULL}, 0u};
  {
    GCOL_Result lr = load_a2b_tag(alloc, &lim, p, size, tag_count,
        prof->data_space, pcs_lab, GCOL_ICC_SIG_A2B1, false, &seen,
        &prof->a2b);
    if (lr != GCOL_OK) {
      gcol_icc_free(prof);
      return lr;
    }
    lr = load_a2b_tag(alloc, &lim, p, size, tag_count, prof->data_space,
        pcs_lab, GCOL_ICC_SIG_A2B0, false, &seen,
        &prof->a2b0);
    if (lr != GCOL_OK) {
      gcol_icc_free(prof);
      return lr;
    }
    lr = load_a2b_tag(alloc, &lim, p, size, tag_count, prof->data_space,
        pcs_lab, GCOL_ICC_SIG_A2B2, false, &seen,
        &prof->a2b2);
    if (lr != GCOL_OK) {
      gcol_icc_free(prof);
      return lr;
    }
  }
  {
    GCOL_Result lr = load_a2b_tag(alloc, &lim, p, size, tag_count,
        prof->data_space, pcs_lab, GCOL_ICC_SIG_B2A1, true, &seen,
        &prof->b2a);
    if (lr != GCOL_OK) {
      gcol_icc_free(prof);
      return lr;
    }
    lr = load_a2b_tag(alloc, &lim, p, size, tag_count, prof->data_space,
        pcs_lab, GCOL_ICC_SIG_B2A0, true, &seen,
        &prof->b2a0);
    if (lr != GCOL_OK) {
      gcol_icc_free(prof);
      return lr;
    }
    lr = load_a2b_tag(alloc, &lim, p, size, tag_count, prof->data_space,
        pcs_lab, GCOL_ICC_SIG_B2A2, true, &seen,
        &prof->b2a2);
    if (lr != GCOL_OK) {
      gcol_icc_free(prof);
      return lr;
    }
  }

  /* Media white: needed for absolute colorimetric on the LUT path too. */
  opt = find_tag(p, size, tag_count, GCOL_ICC_SIG_WTPT, &off, &tsz);
  if (opt != GCOL_OK && opt != GCOL_ERR_UNSUPPORTED) {
    gcol_icc_free(prof);
    return opt;
  }
  if (opt == GCOL_OK) {
    double w[3];
    GCOL_Result wr = read_xyz_tag(p, size, off, tsz, w);
    if (wr != GCOL_OK) {
      gcol_icc_free(prof);
      return wr;
    }
    prof->wtpt[0] = w[0];
    prof->wtpt[1] = w[1];
    prof->wtpt[2] = w[2];
    prof->has_wtpt = true;
  }
  opt = find_tag(p, size, tag_count, GCOL_ICC_SIG_BKPT, &off, &tsz);
  if (opt != GCOL_OK && opt != GCOL_ERR_UNSUPPORTED) {
    gcol_icc_free(prof);
    return opt;
  }
  if (opt == GCOL_OK) {
    double b[3];
    GCOL_Result br = read_xyz_tag(p, size, off, tsz, b);
    if (br != GCOL_OK) {
      gcol_icc_free(prof);
      return br;
    }
    prof->bkpt[0] = b[0];
    prof->bkpt[1] = b[1];
    prof->bkpt[2] = b[2];
    prof->has_bkpt = true;
  }

  if (prof->a2b || prof->a2b0 || prof->a2b2 || prof->b2a || prof->b2a0 ||
      prof->b2a2) {
    prof->has_lut = true;
    prof->matrix_trc = false;
    *out = prof;
    return GCOL_OK;
  }

  if (pcs_lab && prof->data_space != GCOL_ICC_SIG_GRAY) {
    /* The three-component matrix model is defined on PCSXYZ alone (ICC.1
     * 8.3.3, 8.4.3), so Lab without a table states no transform. */
    gcol_icc_free(prof);
    return GCOL_ERR_UNSUPPORTED;
  }

  if (prof->data_space == GCOL_ICC_SIG_RGB) {
    static const uint32_t xyz_sigs[3] = {
        GCOL_ICC_SIG_RXYZ, GCOL_ICC_SIG_GXYZ, GCOL_ICC_SIG_BXYZ};
    static const uint32_t trc_sigs[3] = {
        GCOL_ICC_SIG_RTRC, GCOL_ICC_SIG_GTRC, GCOL_ICC_SIG_BTRC};
    gcol_icc_curve_t * curves[3] = {
        &prof->trc_r, &prof->trc_g, &prof->trc_b};
    /* The media white is required of every profile this reads. */
    if (!prof->has_wtpt) {
      gcol_icc_free(prof);
      return GCOL_ERR_CORRUPT;
    }
    for (int i = 0; i < 3; i++) {
      double column[3];
      GCOL_Result rr =
          need_tag(p, size, tag_count, xyz_sigs[i], &off, &tsz);
      if (rr == GCOL_OK) {
        rr = read_xyz_tag(p, size, off, tsz, column);
      }
      if (rr == GCOL_OK) {
        /* Columns are the colorants. */
        prof->rgb_to_xyz_d50[i] = column[0];
        prof->rgb_to_xyz_d50[3 + i] = column[1];
        prof->rgb_to_xyz_d50[6 + i] = column[2];
        rr = need_tag(p, size, tag_count, trc_sigs[i], &off, &tsz);
      }
      if (rr == GCOL_OK) {
        rr = read_trc_tag(alloc, &lim, p, size, off, tsz, curves[i]);
      }
      if (rr != GCOL_OK) {
        gcol_icc_free(prof);
        return rr;
      }
    }
    prof->has_rgb_matrix = true;
    prof->matrix_trc = true;
  } else if (prof->data_space == GCOL_ICC_SIG_GRAY) {
    if (!prof->has_wtpt) {
      gcol_icc_free(prof);
      return GCOL_ERR_CORRUPT;
    }
    GCOL_Result rr =
        need_tag(p, size, tag_count, GCOL_ICC_SIG_KTRC, &off, &tsz);
    if (rr == GCOL_OK) {
      rr = read_trc_tag(alloc, &lim, p, size, off, tsz, &prof->trc_k);
    }
    if (rr == GCOL_OK && pcs_lab) {
      rr = gray_lab_to_luminance(&prof->alloc, &prof->trc_k);
    }
    if (rr != GCOL_OK) {
      gcol_icc_free(prof);
      return rr;
    }
    prof->has_gray_trc = true;
    prof->matrix_trc = true;
  } else {
    gcol_icc_free(prof);
    return GCOL_ERR_UNSUPPORTED;
  }

  *out = prof;
  return GCOL_OK;
}

GCOL_API void gcol_icc_free(GCOL_ICC_Profile * profile) {
  if (!profile) {
    return;
  }
  const GCOL_Allocator * a = &profile->alloc;
  gcol_icc_curve_clear(&profile->trc_r, a);
  gcol_icc_curve_clear(&profile->trc_g, a);
  gcol_icc_curve_clear(&profile->trc_b, a);
  gcol_icc_curve_clear(&profile->trc_k, a);
  /* Tags that name one element share one table: free each once. */
  gcol_icc_lut_t * const luts[6] = {profile->a2b, profile->a2b0,
      profile->a2b2, profile->b2a, profile->b2a0, profile->b2a2};
  for (int i = 0; i < 6; i++) {
    bool freed = false;
    for (int j = 0; j < i; j++) {
      freed = freed || luts[j] == luts[i];
    }
    if (luts[i] && !freed) {
      gcol_icc_lut_clear(luts[i], a);
      a->free_fn(a->ctx, luts[i]);
    }
  }
  if (profile->description) {
    a->free_fn(a->ctx, profile->description);
  }
  a->free_fn(a->ctx, profile);
}

bool gcol_icc_has_lut(const GCOL_ICC_Profile * profile) {
  return profile &&
      (profile->a2b != NULL || profile->a2b0 != NULL || profile->a2b2 != NULL);
}

const gcol_icc_lut_t * gcol_icc_a2b_for_intent(
    const GCOL_ICC_Profile * profile, GCOL_Rendering_Intent intent) {
  if (!profile) {
    return NULL;
  }
  /* ICC.1:2022 8.10.2: the intent's own table, else A2B0. */
  if (intent == GCOL_INTENT_PERCEPTUAL) {
    return profile->a2b0;
  }
  if (intent == GCOL_INTENT_SATURATION) {
    return profile->a2b2 ? profile->a2b2 : profile->a2b0;
  }
  if (intent == GCOL_INTENT_RELATIVE_COLORIMETRIC ||
      intent == GCOL_INTENT_ABSOLUTE_COLORIMETRIC) {
    return profile->a2b ? profile->a2b : profile->a2b0;
  }
  return NULL;
}

const gcol_icc_lut_t * gcol_icc_a2b(const GCOL_ICC_Profile * profile) {
  return gcol_icc_a2b_for_intent(profile, GCOL_INTENT_RELATIVE_COLORIMETRIC);
}

bool gcol_icc_has_b2a(const GCOL_ICC_Profile * profile) {
  return profile &&
      (profile->b2a != NULL || profile->b2a0 != NULL || profile->b2a2 != NULL);
}

const gcol_icc_lut_t * gcol_icc_b2a_for_intent(
    const GCOL_ICC_Profile * profile, GCOL_Rendering_Intent intent) {
  if (!profile) {
    return NULL;
  }
  if (intent == GCOL_INTENT_PERCEPTUAL) {
    return profile->b2a0;
  }
  if (intent == GCOL_INTENT_SATURATION) {
    return profile->b2a2 ? profile->b2a2 : profile->b2a0;
  }
  if (intent == GCOL_INTENT_RELATIVE_COLORIMETRIC ||
      intent == GCOL_INTENT_ABSOLUTE_COLORIMETRIC) {
    return profile->b2a ? profile->b2a : profile->b2a0;
  }
  return NULL;
}

const gcol_icc_lut_t * gcol_icc_b2a(const GCOL_ICC_Profile * profile) {
  return gcol_icc_b2a_for_intent(profile, GCOL_INTENT_RELATIVE_COLORIMETRIC);
}

GCOL_API uint32_t gcol_icc_version(const GCOL_ICC_Profile * profile) {
  return profile ? profile->version : 0;
}

GCOL_API uint32_t gcol_icc_class(const GCOL_ICC_Profile * profile) {
  return profile ? profile->profile_class : 0;
}

GCOL_API uint32_t gcol_icc_data_space(const GCOL_ICC_Profile * profile) {
  return profile ? profile->data_space : 0;
}

GCOL_API uint32_t gcol_icc_pcs(const GCOL_ICC_Profile * profile) {
  return profile ? profile->pcs : 0;
}

GCOL_API GCOL_Rendering_Intent gcol_icc_intent(
    const GCOL_ICC_Profile * profile) {
  return profile ? profile->intent : GCOL_INTENT_PERCEPTUAL;
}

GCOL_API const char * gcol_icc_description(const GCOL_ICC_Profile * profile) {
  return profile ? profile->description : NULL;
}

GCOL_API bool gcol_icc_is_matrix_trc(const GCOL_ICC_Profile * profile) {
  return profile && profile->matrix_trc;
}

GCOL_API GCOL_Result gcol_icc_profile_id(
    const GCOL_ICC_Profile * profile, unsigned char out[16]) {
  if (!profile || !out) {
    return GCOL_ERR_INVALID;
  }
  memcpy(out, profile->profile_id, 16);
  return GCOL_OK;
}

GCOL_API GCOL_Result gcol_icc_cicp(
    const GCOL_ICC_Profile * profile, uint8_t out[4]) {
  if (!profile || !out) {
    return GCOL_ERR_INVALID;
  }
  if (!profile->has_cicp) {
    return GCOL_ERR_UNSUPPORTED;
  }
  memcpy(out, profile->cicp, 4);
  return GCOL_OK;
}

static void set_curve(GCOL_Color_Info * out, const GCOL_Curve * c) {
  out->transfer = c->transfer;
  out->gamma_value = c->gamma_value;
  memcpy(out->transfer_params, c->transfer_params,
      sizeof(out->transfer_params));
  out->transfer_samples = c->samples;
  out->transfer_sample_count = c->sample_count;
  if (c->transfer == GCOL_TRANSFER_SRGB) {
    (void)gcol_transfer_conventions(GCOL_TRANSFER_SRGB, &out->reference,
        &out->sample_scale, &out->white_luminance);
  }
}

/* cicp names the data's encoding; take its transfer only where the profile's
 * own curve is that function, since a profile whose curve differs (a
 * tone-mapped rendition of HDR content, say) means its curve. */
static void apply_cicp(const GCOL_ICC_Profile * profile,
    const GCOL_Curve * curve, GCOL_Color_Info * out) {
  if (!profile->has_cicp || profile->cicp[2] != 0u) {
    return;
  }
  GCOL_Color_Info named;
  gcol_color_info_default(&named);
  (void)gcol_cicp_to_color_info(profile->cicp[0], profile->cicp[1], &named);
  GCOL_Curve c;
  if (gcol_color_info_curve(&named, 0u, &c) != GCOL_OK) {
    return;
  }
  for (int i = 0; i <= 256; i++) {
    const double x = (double)i / 256.0;
    if (gmath_fabs(gcol_curve_decode(&c, x) - gcol_curve_decode(curve, x)) >
        1e-3) {
      return;
    }
  }
  set_curve(out, &c);
  out->reference = named.reference;
  out->sample_scale = named.sample_scale;
  out->white_luminance = named.white_luminance;
}

GCOL_API GCOL_Result gcol_icc_to_color_info(
    const GCOL_ICC_Profile * profile, GCOL_Color_Info * out) {
  if (!profile || !out) {
    return GCOL_ERR_INVALID;
  }
  if (!profile->matrix_trc) {
    return GCOL_ERR_UNSUPPORTED;
  }
  gcol_color_info_default(out);
  out->intent = profile->intent;

  GCOL_Curve curve[3];
  if (profile->has_gray_trc) {
    GCOL_Result r = gcol_icc_curve_describe(&profile->trc_k, &curve[0]);
    if (r != GCOL_OK) {
      return r;
    }
    set_curve(out, &curve[0]);
  }
  else {
    if (!profile->has_rgb_matrix) {
      return GCOL_ERR_UNSUPPORTED;
    }
    const gcol_icc_curve_t * trc[3] = {
        &profile->trc_r, &profile->trc_g, &profile->trc_b};
    for (int i = 0; i < 3; i++) {
      GCOL_Result r = gcol_icc_curve_describe(trc[i], &curve[i]);
      if (r != GCOL_OK) {
        return r;
      }
    }
    if (gcol_curve_equal(&curve[0], &curve[1]) &&
        gcol_curve_equal(&curve[0], &curve[2])) {
      set_curve(out, &curve[0]);
      apply_cicp(profile, &curve[0], out);
    }
    else {
      out->transfer = GCOL_TRANSFER_PER_CHANNEL;
      memcpy(out->channel_curves, curve, sizeof(curve));
    }
  }
  recover_gamut(profile, out);
  if (profile->luminance > 0.0) {
    out->white_luminance = profile->luminance;
  }
  return GCOL_OK;
}
