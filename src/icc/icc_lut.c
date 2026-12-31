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
 * ICC LUT tag parse and apply (mft1, mft2, mAB , mBA ).
 *
 * Colorimetric intents apply the CLUT as stored. Perceptual applies
 * A2B0/B2A0 when present; saturation applies A2B2/B2A2 when present;
 * inventing a gamut map when those tags are absent is refused at transform
 * create (see design.md).
 */

#include "icc_lut.h"

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#define GCOL_ICC_SIG_MFT1 GCOL_ICC_SIG('m', 'f', 't', '1')
#define GCOL_ICC_SIG_MFT2 GCOL_ICC_SIG('m', 'f', 't', '2')
#define GCOL_ICC_SIG_MAB GCOL_ICC_SIG('m', 'A', 'B', ' ')
#define GCOL_ICC_SIG_MBA GCOL_ICC_SIG('m', 'B', 'A', ' ')
#define GCOL_ICC_SIG_CURV_TYPE GCOL_ICC_SIG('c', 'u', 'r', 'v')

static void * gcol_alloc(const GCOL_Allocator * a, size_t n, size_t sz) {
  return a->calloc_fn(a->ctx, n, sz);
}

static double clamp01(double v) {
  if (!(v > 0.0)) {
    return 0.0; /* NaN too: what follows converts to an integer. */
  }
  if (v > 1.0) {
    return 1.0;
  }
  return v;
}

void gcol_icc_lut_clear(gcol_icc_lut_t * lut, const GCOL_Allocator * alloc) {
  if (!lut) {
    return;
  }
  if (lut->in_curves) {
    for (uint8_t i = 0; i < lut->input_chan; i++) {
      gcol_icc_curve_clear(&lut->in_curves[i], alloc);
    }
    alloc->free_fn(alloc->ctx, lut->in_curves);
  }
  if (lut->m_curves) {
    for (uint8_t i = 0; i < 3u; i++) {
      gcol_icc_curve_clear(&lut->m_curves[i], alloc);
    }
    alloc->free_fn(alloc->ctx, lut->m_curves);
  }
  if (lut->out_curves) {
    for (uint8_t i = 0; i < lut->output_chan; i++) {
      gcol_icc_curve_clear(&lut->out_curves[i], alloc);
    }
    alloc->free_fn(alloc->ctx, lut->out_curves);
  }
  if (lut->clut) {
    alloc->free_fn(alloc->ctx, lut->clut);
  }
  memset(lut, 0, sizeof(*lut));
  lut->e[0] = lut->e[4] = lut->e[8] = 1.0;
}

GCOL_Result gcol_icc_read_curve(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * p, size_t avail,
    gcol_icc_curve_t * out, size_t * consumed) {
  if (avail < 12u) {
    return GCOL_ERR_CORRUPT;
  }
  uint32_t sig = gcol_icc_read_u32(p);
  if (sig == GCOL_ICC_SIG_CURV_TYPE) {
    uint32_t count = gcol_icc_read_u32(p + 8);
    if ((size_t)count > lim->curve_samples) {
      return GCOL_ERR_LIMIT;
    }
    if (count > 1u && (size_t)count > (avail - 12u) / 2u) {
      return GCOL_ERR_CORRUPT;
    }
    size_t need = (count == 1u) ? 14u : (12u + (size_t)count * 2u);
    if (need > avail) {
      return GCOL_ERR_CORRUPT;
    }
    gcol_icc_curve_clear(out, alloc);
    if (count == 0u) {
      out->kind = GCOL_ICC_CURVE_IDENTITY;
      out->gamma = 1.0;
    } else if (count == 1u) {
      out->kind = GCOL_ICC_CURVE_GAMMA;
      out->gamma = (double)gcol_icc_read_u16(p + 12) / 256.0;
      if (!(out->gamma > 0.0)) {
        return GCOL_ERR_CORRUPT;
      }
    } else {
      out->kind = GCOL_ICC_CURVE_SAMPLED;
      out->sample_count = count;
      out->samples = (uint16_t *)gcol_alloc(alloc, count, sizeof(uint16_t));
      if (!out->samples) {
        return GCOL_ERR_OOM;
      }
      for (uint32_t i = 0; i < count; i++) {
        out->samples[i] = gcol_icc_read_u16(p + 12 + (size_t)i * 2u);
      }
    }
    /* Tags are 4-byte aligned. */
    *consumed = (need + 3u) & ~3u;
    if (*consumed > avail) {
      *consumed = need;
    }
    return GCOL_OK;
  }
  if (sig == GCOL_ICC_SIG_PARA) {
    /* parametricCurveType: function uInt16, reserved, then s15Fixed16 params. */
    if (avail < 12u) {
      return GCOL_ERR_CORRUPT;
    }
    uint16_t fn = gcol_icc_read_u16(p + 8);
    static const uint8_t k_params[5] = {1, 3, 4, 5, 7};
    if (fn > 4u) {
      return GCOL_ERR_CORRUPT;
    }
    uint8_t np = k_params[fn];
    size_t need = 12u + (size_t)np * 4u;
    if (avail < need) {
      return GCOL_ERR_CORRUPT;
    }
    gcol_icc_curve_clear(out, alloc);
    out->kind = GCOL_ICC_CURVE_PARAMETRIC;
    out->para_function = fn;
    out->para_count = np;
    for (uint8_t i = 0; i < np; i++) {
      out->para[i] = gcol_icc_read_s15f16(p + 12 + (size_t)i * 4u);
    }
    *consumed = (need + 3u) & ~3u;
    if (*consumed > avail) {
      *consumed = need;
    }
    return GCOL_OK;
  }
  return GCOL_ERR_CORRUPT;
}

static GCOL_Result alloc_identity_curves(const GCOL_Allocator * alloc,
    uint8_t n, gcol_icc_curve_t ** out) {
  gcol_icc_curve_t * c =
      (gcol_icc_curve_t *)gcol_alloc(alloc, n, sizeof(gcol_icc_curve_t));
  if (!c) {
    return GCOL_ERR_OOM;
  }
  for (uint8_t i = 0; i < n; i++) {
    c[i].kind = GCOL_ICC_CURVE_IDENTITY;
    c[i].gamma = 1.0;
  }
  *out = c;
  return GCOL_OK;
}

/* Entries in a CLUT, or 0 when that does not fit a size_t. */
static size_t clut_len(const uint8_t grid[4], uint8_t in_ch, uint8_t out_ch) {
  size_t n = out_ch;
  for (uint8_t i = 0; i < in_ch; i++) {
    if (n > (SIZE_MAX / sizeof(uint16_t)) / (size_t)grid[i]) {
      return 0;
    }
    n *= (size_t)grid[i];
  }
  return n;
}

static GCOL_Result parse_mft(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * tag, size_t tag_size,
    int is16, bool pcs_lab, gcol_icc_lut_t * out) {
  if (tag_size < 48u) {
    return GCOL_ERR_CORRUPT;
  }
  uint8_t in_ch = tag[8];
  uint8_t out_ch = tag[9];
  uint8_t grid = tag[10];
  if (in_ch < 1u || in_ch > 4u || out_ch < 1u || out_ch > 4u) {
    return GCOL_ERR_UNSUPPORTED;
  }
  if (grid < 2u) {
    return GCOL_ERR_CORRUPT;
  }
  if ((size_t)grid > lim->lut_grid) {
    return GCOL_ERR_LIMIT;
  }

  gcol_icc_lut_clear(out, alloc);
  out->input_chan = in_ch;
  out->output_chan = out_ch;
  memset(out->grid, grid, in_ch);
  out->pcs_lab = pcs_lab;
  out->mft = true;
  out->xyz8 = !is16;
  out->lab_legacy = is16 != 0;
  out->has_matrix = true;
  for (int i = 0; i < 9; i++) {
    out->e[i] = gcol_icc_read_s15f16(tag + 12 + (size_t)i * 4u);
  }

  size_t in_entries;
  size_t out_entries;
  size_t pos;
  if (is16) {
    if (tag_size < 52u) {
      return GCOL_ERR_CORRUPT;
    }
    in_entries = gcol_icc_read_u16(tag + 48);
    out_entries = gcol_icc_read_u16(tag + 50);
    if (in_entries < 2u || out_entries < 2u) {
      return GCOL_ERR_CORRUPT;
    }
    if (in_entries > lim->curve_samples || out_entries > lim->curve_samples) {
      return GCOL_ERR_LIMIT;
    }
    pos = 52u;
  } else {
    in_entries = 256u;
    out_entries = 256u;
    pos = 48u;
  }

  GCOL_Result r = alloc_identity_curves(alloc, in_ch, &out->in_curves);
  if (r != GCOL_OK) {
    gcol_icc_lut_clear(out, alloc);
    return r;
  }
  r = alloc_identity_curves(alloc, out_ch, &out->out_curves);
  if (r != GCOL_OK) {
    gcol_icc_lut_clear(out, alloc);
    return r;
  }

  /* Input tables. */
  for (uint8_t c = 0; c < in_ch; c++) {
    size_t bytes = is16 ? in_entries * 2u : in_entries;
    if (pos + bytes > tag_size) {
      gcol_icc_lut_clear(out, alloc);
      return GCOL_ERR_CORRUPT;
    }
    gcol_icc_curve_t * cv = &out->in_curves[c];
    gcol_icc_curve_clear(cv, alloc);
    cv->kind = GCOL_ICC_CURVE_SAMPLED;
    cv->sample_count = in_entries;
    cv->samples = (uint16_t *)gcol_alloc(alloc, in_entries, sizeof(uint16_t));
    if (!cv->samples) {
      gcol_icc_lut_clear(out, alloc);
      return GCOL_ERR_OOM;
    }
    for (size_t i = 0; i < in_entries; i++) {
      if (is16) {
        cv->samples[i] = gcol_icc_read_u16(tag + pos + i * 2u);
      } else {
        cv->samples[i] = (uint16_t)((uint16_t)tag[pos + i] * 257u);
      }
    }
    pos += bytes;
  }

  size_t nclut = clut_len(out->grid, in_ch, out_ch);
  if (nclut == 0u) {
    gcol_icc_lut_clear(out, alloc);
    return GCOL_ERR_LIMIT;
  }
  size_t clut_bytes = is16 ? nclut * 2u : nclut;
  if (pos > tag_size || clut_bytes > tag_size - pos) {
    gcol_icc_lut_clear(out, alloc);
    return GCOL_ERR_CORRUPT;
  }
  out->clut = (uint16_t *)gcol_alloc(alloc, nclut, sizeof(uint16_t));
  if (!out->clut) {
    gcol_icc_lut_clear(out, alloc);
    return GCOL_ERR_OOM;
  }
  out->clut_count = nclut;
  for (size_t i = 0; i < nclut; i++) {
    if (is16) {
      out->clut[i] = gcol_icc_read_u16(tag + pos + i * 2u);
    } else {
      out->clut[i] = (uint16_t)((uint16_t)tag[pos + i] * 257u);
    }
  }
  pos += clut_bytes;

  for (uint8_t c = 0; c < out_ch; c++) {
    size_t bytes = is16 ? out_entries * 2u : out_entries;
    if (pos + bytes > tag_size) {
      gcol_icc_lut_clear(out, alloc);
      return GCOL_ERR_CORRUPT;
    }
    gcol_icc_curve_t * cv = &out->out_curves[c];
    gcol_icc_curve_clear(cv, alloc);
    cv->kind = GCOL_ICC_CURVE_SAMPLED;
    cv->sample_count = out_entries;
    cv->samples = (uint16_t *)gcol_alloc(alloc, out_entries, sizeof(uint16_t));
    if (!cv->samples) {
      gcol_icc_lut_clear(out, alloc);
      return GCOL_ERR_OOM;
    }
    for (size_t i = 0; i < out_entries; i++) {
      if (is16) {
        cv->samples[i] = gcol_icc_read_u16(tag + pos + i * 2u);
      } else {
        cv->samples[i] = (uint16_t)((uint16_t)tag[pos + i] * 257u);
      }
    }
    pos += bytes;
  }

  return GCOL_OK;
}

static GCOL_Result read_curve_set(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * tag, size_t tag_size,
    uint32_t offset, uint8_t n, gcol_icc_curve_t ** out) {
  if (offset == 0u) {
    return alloc_identity_curves(alloc, n, out);
  }
  if ((size_t)offset >= tag_size) {
    return GCOL_ERR_CORRUPT;
  }
  gcol_icc_curve_t * c =
      (gcol_icc_curve_t *)gcol_alloc(alloc, n, sizeof(gcol_icc_curve_t));
  if (!c) {
    return GCOL_ERR_OOM;
  }
  size_t pos = offset;
  for (uint8_t i = 0; i < n; i++) {
    size_t consumed = 0;
    GCOL_Result r = gcol_icc_read_curve(
        alloc, lim, tag + pos, tag_size - pos, &c[i], &consumed);
    if (r != GCOL_OK) {
      for (uint8_t j = 0; j < i; j++) {
        gcol_icc_curve_clear(&c[j], alloc);
      }
      alloc->free_fn(alloc->ctx, c);
      return r;
    }
    pos += consumed;
  }
  *out = c;
  return GCOL_OK;
}

static GCOL_Result parse_clut(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * tag, size_t tag_size,
    uint32_t off_clut, gcol_icc_lut_t * out) {
  if (tag_size < 20u || (size_t)off_clut > tag_size - 20u) {
    return GCOL_ERR_CORRUPT;
  }
  const unsigned char * c = tag + off_clut;
  const uint8_t precision = c[16];
  if (precision != 1u && precision != 2u) {
    return GCOL_ERR_CORRUPT;
  }
  /* One count of grid points per input; they need not agree. */
  for (uint8_t i = 0; i < out->input_chan; i++) {
    if (c[i] < 2u) {
      return GCOL_ERR_CORRUPT;
    }
    if ((size_t)c[i] > lim->lut_grid) {
      return GCOL_ERR_LIMIT;
    }
    out->grid[i] = c[i];
  }
  const size_t nclut = clut_len(out->grid, out->input_chan, out->output_chan);
  if (nclut == 0u) {
    return GCOL_ERR_LIMIT;
  }
  const size_t data_off = (size_t)off_clut + 20u;
  if (nclut > (tag_size - data_off) / precision) {
    return GCOL_ERR_CORRUPT;
  }
  out->clut = (uint16_t *)gcol_alloc(alloc, nclut, sizeof(uint16_t));
  if (!out->clut) {
    return GCOL_ERR_OOM;
  }
  out->clut_count = nclut;
  for (size_t i = 0; i < nclut; i++) {
    if (precision == 1u) {
      out->clut[i] = (uint16_t)((uint16_t)tag[data_off + i] * 257u);
    }
    else {
      out->clut[i] = gcol_icc_read_u16(tag + data_off + i * 2u);
    }
  }
  return GCOL_OK;
}

/* lutAtoBType and lutBtoAType (ICC.1 10.12, 10.13) share a layout: offsets to
 * B curves, matrix, M curves, CLUT and A curves.  B and M are on the PCS
 * side, A on the device side. */
static GCOL_Result parse_mab(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * tag, size_t tag_size,
    bool b_to_a, bool pcs_lab, gcol_icc_lut_t * out) {
  if (tag_size < 32u) {
    return GCOL_ERR_CORRUPT;
  }
  const uint8_t in_ch = tag[8];
  const uint8_t out_ch = tag[9];
  if (in_ch < 1u || in_ch > 4u || out_ch < 1u || out_ch > 4u) {
    return GCOL_ERR_UNSUPPORTED;
  }
  const uint32_t off_b = gcol_icc_read_u32(tag + 12);
  const uint32_t off_mat = gcol_icc_read_u32(tag + 16);
  const uint32_t off_m = gcol_icc_read_u32(tag + 20);
  const uint32_t off_clut = gcol_icc_read_u32(tag + 24);
  const uint32_t off_a = gcol_icc_read_u32(tag + 28);
  const uint8_t pcs_ch = b_to_a ? in_ch : out_ch;
  if (pcs_ch != 3u || off_b == 0u ||
      (off_clut == 0u && in_ch != out_ch)) {
    return GCOL_ERR_CORRUPT;
  }

  gcol_icc_lut_clear(out, alloc);
  out->input_chan = in_ch;
  out->output_chan = out_ch;
  out->pcs_lab = pcs_lab;
  out->b_to_a = b_to_a;

  GCOL_Result r = read_curve_set(alloc, lim, tag, tag_size,
      b_to_a ? off_b : off_a, in_ch, &out->in_curves);
  if (r == GCOL_OK) {
    r = read_curve_set(
        alloc, lim, tag, tag_size, off_m, 3u, &out->m_curves);
  }
  if (r == GCOL_OK) {
    r = read_curve_set(alloc, lim, tag, tag_size, b_to_a ? off_a : off_b,
        out_ch, &out->out_curves);
  }
  if (r == GCOL_OK && off_mat != 0u) {
    if (tag_size < 48u || (size_t)off_mat > tag_size - 48u) {
      r = GCOL_ERR_CORRUPT;
    }
    else {
      for (int i = 0; i < 12; i++) {
        out->e[i] = gcol_icc_read_s15f16(tag + off_mat + (size_t)i * 4u);
      }
      out->has_matrix = true;
    }
  }
  if (r == GCOL_OK && off_clut != 0u) {
    r = parse_clut(alloc, lim, tag, tag_size, off_clut, out);
  }
  if (r != GCOL_OK) {
    gcol_icc_lut_clear(out, alloc);
  }
  return r;
}

GCOL_Result gcol_icc_lut_parse(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * tag, size_t tag_size,
    bool pcs_lab, gcol_icc_lut_t * out) {
  if (!alloc || !lim || !tag || !out) {
    return GCOL_ERR_INVALID;
  }
  if (tag_size < 8u) {
    return GCOL_ERR_CORRUPT;
  }
  uint32_t sig = gcol_icc_read_u32(tag);
  if (sig == GCOL_ICC_SIG_MFT1) {
    return parse_mft(alloc, lim, tag, tag_size, 0, pcs_lab, out);
  }
  if (sig == GCOL_ICC_SIG_MFT2) {
    return parse_mft(alloc, lim, tag, tag_size, 1, pcs_lab, out);
  }
  if (sig == GCOL_ICC_SIG_MAB || sig == GCOL_ICC_SIG_MBA) {
    return parse_mab(
        alloc, lim, tag, tag_size, sig == GCOL_ICC_SIG_MBA, pcs_lab, out);
  }
  return GCOL_ERR_UNSUPPORTED;
}

/* The cell of @p in: its low node on each input and the place within it. */
static void clut_cell(const gcol_icc_lut_t * lut, const double * in,
    size_t idx[4], double t[4]) {
  for (uint8_t i = 0; i < lut->input_chan; i++) {
    const size_t g = lut->grid[i];
    const double coord = clamp01(in[i]) * (double)(g - 1u);
    idx[i] = (size_t)coord;
    if (idx[i] >= g - 1u) {
      idx[i] = g - 2u;
    }
    t[i] = coord - (double)idx[i];
  }
}

/* Add @p weight of the node idx + high (one bit per input). */
static void clut_add(const gcol_icc_lut_t * lut, const size_t idx[4],
    unsigned high, double weight, double * out) {
  size_t flat = 0;
  for (uint8_t i = 0; i < lut->input_chan; i++) {
    flat = flat * (size_t)lut->grid[i] + idx[i] + ((high >> i) & 1u);
  }
  for (uint8_t o = 0; o < lut->output_chan; o++) {
    out[o] += weight *
        ((double)lut->clut[flat * (size_t)lut->output_chan + (size_t)o] /
            65535.0);
  }
}

/*
 * CLUT interpolation.  ICC.1 leaves the method to the CMM, and two are in use:
 * multilinear over the whole cell, and, asked for with @p tetrahedral, linear
 * over the tetrahedron of the cell that holds the point (the last three
 * inputs; a fourth is interpolated linearly between two of those), which is
 * littleCMS's.
 */
static void clut_sample(const gcol_icc_lut_t * lut, const double * in,
    bool tetrahedral, double * out) {
  const uint8_t n = lut->input_chan;
  size_t idx[4];
  double t[4];
  clut_cell(lut, in, idx, t);
  for (uint8_t o = 0; o < lut->output_chan; o++) {
    out[o] = 0.0;
  }
  if (!tetrahedral || n < 3u) {
    for (unsigned mask = 0; mask < (1u << n); mask++) {
      double w = 1.0;
      for (uint8_t i = 0; i < n; i++) {
        w *= (mask >> i) & 1u ? t[i] : 1.0 - t[i];
      }
      clut_add(lut, idx, mask, w, out);
    }
    return;
  }
  const unsigned first = n - 3u; /* 0 or 1 inputs outside the tetrahedron. */
  /* The three inner inputs, largest place in the cell first. */
  unsigned order[3] = {first, first + 1u, first + 2u};
  for (int i = 1; i < 3; i++) {
    for (int j = i; j > 0 && t[order[j]] > t[order[j - 1]]; j--) {
      const unsigned swap = order[j];
      order[j] = order[j - 1];
      order[j - 1] = swap;
    }
  }
  for (unsigned outer = 0; outer <= first; outer++) {
    const double share =
        first == 0u ? 1.0 : (outer ? t[0] : 1.0 - t[0]);
    unsigned high = outer;
    double previous = 1.0;
    for (int k = 0; k <= 3; k++) {
      const double next = k < 3 ? t[order[k]] : 0.0;
      clut_add(lut, idx, high, share * (previous - next), out);
      previous = next;
      if (k < 3) {
        high |= 1u << order[k];
      }
    }
  }
}

/* PCSLAB (ICC.1 6.3.4.2): L* spans 0..100 and a* and b* -128..127 over the
 * whole code range, except in mft2 whose 16-bit codes put 100 at FF00 and
 * 127 + 255/256 at FFFF. */
static void lab_scales(
    const gcol_icc_lut_t * lut, double * l_range, double * ab_range) {
  *l_range = lut->lab_legacy ? 100.0 * 65535.0 / 65280.0 : 100.0;
  *ab_range = lut->lab_legacy ? 65535.0 / 256.0 : 255.0;
}

static void lab_encoded_to_xyz(
    const gcol_icc_lut_t * lut, const double enc[3], double xyz[3]) {
  double l_range, ab_range;
  lab_scales(lut, &l_range, &ab_range);
  const double L = enc[0] * l_range;
  const double a = enc[1] * ab_range - 128.0;
  const double b = enc[2] * ab_range - 128.0;
  const double eps = 216.0 / 24389.0;
  const double kappa = 24389.0 / 27.0;
  const double fy = (L + 16.0) / 116.0;
  const double fx = fy + a / 500.0;
  const double fz = fy - b / 200.0;
  double xr = (fx * fx * fx > eps) ? fx * fx * fx : (116.0 * fx - 16.0) / kappa;
  double yr = (L > kappa * eps) ? fy * fy * fy : L / kappa;
  double zr = (fz * fz * fz > eps) ? fz * fz * fz : (116.0 * fz - 16.0) / kappa;
  /* D50 white. */
  xyz[0] = xr * 0.9642;
  xyz[1] = yr * 1.0000;
  xyz[2] = zr * 0.8249;
}

void gcol_icc_lut_encode_lab(
    const gcol_icc_lut_t * lut, const double lab[3], double enc[3]) {
  double l_range, ab_range;
  lab_scales(lut, &l_range, &ab_range);
  enc[0] = clamp01(lab[0] / l_range);
  enc[1] = clamp01((lab[1] + 128.0) / ab_range);
  enc[2] = clamp01((lab[2] + 128.0) / ab_range);
}

static void xyz_to_lab_encoded(
    const gcol_icc_lut_t * lut, const double xyz[3], double enc[3]) {
  const double eps = 216.0 / 24389.0;
  const double kappa = 24389.0 / 27.0;
  double xr = xyz[0] / 0.9642;
  double yr = xyz[1] / 1.0000;
  double zr = xyz[2] / 0.8249;
  double fx = (xr > eps) ? gmath_cbrt(xr) : (kappa * xr + 16.0) / 116.0;
  double fy = (yr > eps) ? gmath_cbrt(yr) : (kappa * yr + 16.0) / 116.0;
  double fz = (zr > eps) ? gmath_cbrt(zr) : (kappa * zr + 16.0) / 116.0;
  const double L = 116.0 * fy - 16.0;
  const double a = 500.0 * (fx - fy);
  const double b = 200.0 * (fy - fz);
  const double lab[3] = {L, a, b};
  gcol_icc_lut_encode_lab(lut, lab, enc);
}

/* The PCSXYZ code of 1.0 on the unit interval the samples are held in:
 * u8 codes are XYZ * 128, u16 codes u1Fixed15. */
static double xyz_scale(const gcol_icc_lut_t * lut) {
  return lut->xyz8 ? 255.0 / 128.0 : 65535.0 / 32768.0;
}

static GCOL_Result run_curves(
    const gcol_icc_curve_t * curves, uint8_t n, double * v) {
  if (!curves) {
    return GCOL_OK;
  }
  for (uint8_t i = 0; i < n; i++) {
    GCOL_Result r = gcol_icc_curve_decode(&curves[i], v[i], &v[i]);
    if (r != GCOL_OK) {
      return r;
    }
  }
  return GCOL_OK;
}

/* The 3x3 and offsets of the PCS side, clipped as every stage is. */
static void run_matrix(const gcol_icc_lut_t * lut, double v[3]) {
  double t[3];
  for (int i = 0; i < 3; i++) {
    t[i] = lut->e[3 * i] * v[0] + lut->e[3 * i + 1] * v[1] +
        lut->e[3 * i + 2] * v[2] + lut->e[9 + i];
  }
  for (int i = 0; i < 3; i++) {
    v[i] = clamp01(t[i]);
  }
}

/* Every stage between the encoded input and the encoded output; @p v holds
 * four channels. */
static GCOL_Result run_stages(
    const gcol_icc_lut_t * lut, bool tetrahedral, double v[4]) {
  GCOL_Result r;
  /* mft's matrix applies to PCSXYZ input alone, and before the tables. */
  if (lut->mft && lut->has_matrix && lut->pcs_to_device && !lut->pcs_lab) {
    run_matrix(lut, v);
  }
  r = run_curves(lut->in_curves, lut->input_chan, v);
  if (r == GCOL_OK && lut->b_to_a) {
    if (lut->has_matrix) {
      run_matrix(lut, v);
    }
    r = run_curves(lut->m_curves, 3u, v);
  }
  if (r != GCOL_OK) {
    return r;
  }
  if (lut->clut) {
    double mid[4] = {0.0, 0.0, 0.0, 0.0};
    clut_sample(lut, v, tetrahedral, mid);
    memcpy(v, mid, sizeof(mid));
  }
  if (!lut->mft && !lut->b_to_a) {
    r = run_curves(lut->m_curves, 3u, v);
    if (r != GCOL_OK) {
      return r;
    }
    if (lut->has_matrix) {
      run_matrix(lut, v);
    }
  }
  return run_curves(lut->out_curves, lut->output_chan, v);
}

GCOL_Result gcol_icc_lut_apply(const gcol_icc_lut_t * lut,
    const double * device, bool tetrahedral, double xyz[3]) {
  if (!lut || !device || !xyz) {
    return GCOL_ERR_INVALID;
  }
  if (lut->output_chan < 3u) {
    return GCOL_ERR_UNSUPPORTED;
  }
  double v[4] = {0.0, 0.0, 0.0, 0.0};
  for (uint8_t i = 0; i < lut->input_chan; i++) {
    v[i] = clamp01(device[i]);
  }
  GCOL_Result r = run_stages(lut, tetrahedral, v);
  if (r != GCOL_OK) {
    return r;
  }
  if (lut->pcs_lab) {
    lab_encoded_to_xyz(lut, v, xyz);
  }
  else {
    for (int i = 0; i < 3; i++) {
      xyz[i] = v[i] * xyz_scale(lut);
    }
  }
  return GCOL_OK;
}

GCOL_Result gcol_icc_lut_apply_b2a(const gcol_icc_lut_t * lut,
    const double xyz[3], bool tetrahedral, double * device) {
  if (!lut || !xyz || !device) {
    return GCOL_ERR_INVALID;
  }
  if (lut->input_chan < 3u) {
    return GCOL_ERR_UNSUPPORTED;
  }
  double v[4] = {0.0, 0.0, 0.0, 0.0};
  if (lut->pcs_lab) {
    xyz_to_lab_encoded(lut, xyz, v);
  }
  else {
    for (int i = 0; i < 3; i++) {
      v[i] = clamp01(xyz[i] / xyz_scale(lut));
    }
  }
  /* littleCMS, whose method this is, interpolates a PCSLAB input
   * multilinearly. */
  GCOL_Result r = run_stages(lut, tetrahedral && !lut->pcs_lab, v);
  if (r != GCOL_OK) {
    return r;
  }
  for (uint8_t i = 0; i < lut->output_chan; i++) {
    device[i] = clamp01(v[i]);
  }
  return GCOL_OK;
}
