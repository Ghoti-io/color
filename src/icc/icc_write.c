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
 * Build an ICC profile (ICC.1:2022 matrix/TRC or grayTRC) from a description.
 *
 * --- Design ---
 *
 * GCOL_OK means the bytes returned state what the description states.  What
 * cannot be stated is an error, never an empty success or a nearby profile.
 *
 * The version is the oldest that states the curves exactly.  Version 2.1 is
 * read by everything and its curveType holds the identity, a u8Fixed8 gamma
 * and a table: enough for linear, for a gamma that is a multiple of 1/256, for
 * a sampled curve and for sRGB, which v2 profiles have always tabulated.  A
 * parametric curve, any other gamma and BT.1886 need parametricCurveType, and
 * PQ and HLG need the cicp tag to be named; those are written as version 4.4.
 * GCOL_ICC_WRITE_V2 asks for 2.1 regardless, with the nearest curveType.
 *
 * Colorants are the gamut's matrix adapted to the PCS white with Bradford
 * (ICC.1 Annex E), for any gamut the maths accepts, and the adaptation is
 * recorded in chad, so a reader recovers the native primaries and white.
 *
 * PQ, HLG, the logarithmic curves and BT.1361 are not curves a profile can
 * name: the TRC is a 4096-entry table of the published function over [0, 1]
 * (for PQ, as a fraction of 10000 cd/m^2) and cicp states which function it
 * is.
 */

#include "icc_internal.h"

#include "../math/matrix_internal.h"
#include "../transfer/transfer_internal.h"

#include <ghoti.io/color/cicp.h>
#include <ghoti.io/color/math.h>

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>
#include <ghoti.io/security/md5.h>

#include <float.h>
#include <stdio.h>
#include <string.h>

/** Sample points of the sRGB table.  Linear interpolation between 256 samples
 * is within 0.78 of 65535 of the curve, the floor set by rounding the samples
 * themselves. */
#define GCOL_ICC_SRGB_POINTS 256u
/** Sample points where a function is tabulated because no curve type names
 * it. */
#define GCOL_ICC_TABLE_POINTS 4096u
/** The largest table this writes; the profile size field holds far more. */
#define GCOL_ICC_MAX_TABLE ((size_t)1u << 24)
#define GCOL_ICC_MAX_TAGS 14u

/** The PCS illuminant, D50, as the header encodes it. */
static const uint32_t gcol_icc_d50_fixed[3] = {0xF6D6u, 0x10000u, 0xD32Du};

/** One tag's data while the profile is assembled. */
typedef struct {
  uint32_t sig;
  unsigned char * data;
  size_t size;
} gcol_icc_tag_t;

typedef struct {
  const GCOL_Allocator * alloc;
  gcol_icc_tag_t tag[GCOL_ICC_MAX_TAGS];
  unsigned count;
} gcol_icc_build_t;

static void put_u16(unsigned char * p, unsigned int v) {
  p[0] = (unsigned char)((v >> 8) & 0xFFu);
  p[1] = (unsigned char)(v & 0xFFu);
}

static void put_u32(unsigned char * p, uint32_t v) {
  p[0] = (unsigned char)((v >> 24) & 0xFFu);
  p[1] = (unsigned char)((v >> 16) & 0xFFu);
  p[2] = (unsigned char)((v >> 8) & 0xFFu);
  p[3] = (unsigned char)(v & 0xFFu);
}

/** True when @p v is finite and inside s15Fixed16Number's range. */
static bool fits_s15f16(double v) {
  return v > -32768.0 && v < 32767.99999;
}

static int32_t to_s15f16(double v) {
  const double scaled = v * 65536.0;
  return (int32_t)(scaled < 0.0 ? scaled - 0.5 : scaled + 0.5);
}

static void put_s15f16(unsigned char * p, double v) {
  put_u32(p, (uint32_t)to_s15f16(v));
}

/** Add a zeroed tag of @p size bytes with its type signature, or NULL. */
static unsigned char * add_tag(
    gcol_icc_build_t * b, const char * sig, const char * type, size_t size) {
  unsigned char * data =
      (unsigned char *)b->alloc->calloc_fn(b->alloc->ctx, 1, size);
  if (!data) {
    return NULL;
  }
  memcpy(data, type, 4);
  gcol_icc_tag_t * t = &b->tag[b->count++];
  t->sig = GCOL_ICC_SIG(sig[0], sig[1], sig[2], sig[3]);
  t->data = data;
  t->size = size;
  return data;
}

static GCOL_Result add_xyz(
    gcol_icc_build_t * b, const char * sig, const double xyz[3]) {
  unsigned char * p = add_tag(b, sig, "XYZ ", 20u);
  if (!p) {
    return GCOL_ERR_OOM;
  }
  for (int i = 0; i < 3; i++) {
    put_s15f16(p + 8 + 4 * i, xyz[i]);
  }
  return GCOL_OK;
}

static GCOL_Result add_d50(gcol_icc_build_t * b, const char * sig) {
  unsigned char * p = add_tag(b, sig, "XYZ ", 20u);
  if (!p) {
    return GCOL_ERR_OOM;
  }
  for (int i = 0; i < 3; i++) {
    put_u32(p + 8 + 4 * i, gcol_icc_d50_fixed[i]);
  }
  return GCOL_OK;
}

/** A localised string: textDescription or text in v2, mluc in v4.  @p text is
 * ASCII. */
static GCOL_Result add_text(gcol_icc_build_t * b, const char * sig,
    const char * text, bool v4, bool description) {
  const size_t len = strlen(text);
  if (v4) {
    unsigned char * p = add_tag(b, sig, "mluc", 28u + 2u * len);
    if (!p) {
      return GCOL_ERR_OOM;
    }
    put_u32(p + 8, 1u);
    put_u32(p + 12, 12u);
    memcpy(p + 16, "enUS", 4);
    put_u32(p + 20, (uint32_t)(2u * len));
    put_u32(p + 24, 28u);
    for (size_t i = 0; i < len; i++) {
      put_u16(p + 28 + 2u * i, (unsigned char)text[i]);
    }
    return GCOL_OK;
  }
  if (description) {
    /* textDescriptionType: the ASCII form, then the Unicode and ScriptCode
     * forms, present and empty. */
    unsigned char * p =
        add_tag(b, sig, "desc", 12u + len + 1u + 4u + 4u + 2u + 1u + 67u);
    if (!p) {
      return GCOL_ERR_OOM;
    }
    put_u32(p + 8, (uint32_t)(len + 1u));
    memcpy(p + 12, text, len + 1u);
    return GCOL_OK;
  }
  unsigned char * p = add_tag(b, sig, "text", 8u + len + 1u);
  if (!p) {
    return GCOL_ERR_OOM;
  }
  memcpy(p + 8, text, len + 1u);
  return GCOL_OK;
}

static GCOL_Result add_table(gcol_icc_build_t * b, const char * sig,
    const GCOL_Curve * curve, size_t points) {
  unsigned char * p = add_tag(b, sig, "curv", 12u + 2u * points);
  if (!p) {
    return GCOL_ERR_OOM;
  }
  put_u32(p + 8, (uint32_t)points);
  for (size_t i = 0; i < points; i++) {
    double v = gcol_curve_eval_decode(
        curve, (double)i / (double)(points - 1u), false);
    v = v > 1.0 ? 1.0 : (v > 0.0 ? v : 0.0);
    put_u16(p + 12 + 2u * i, (unsigned int)(v * 65535.0 + 0.5));
  }
  return GCOL_OK;
}

static GCOL_Result add_para(gcol_icc_build_t * b, const char * sig,
    unsigned function, const double * terms, unsigned count) {
  for (unsigned i = 0; i < count; i++) {
    if (!fits_s15f16(terms[i])) {
      return GCOL_ERR_UNSUPPORTED;
    }
  }
  /* A g or an a that rounds to zero is another curve altogether. */
  if (to_s15f16(terms[0]) <= 0 ||
      (function > 0u && terms[1] != 0.0 && to_s15f16(terms[1]) == 0)) {
    return GCOL_ERR_UNSUPPORTED;
  }
  unsigned char * p = add_tag(b, sig, "para", 12u + 4u * (size_t)count);
  if (!p) {
    return GCOL_ERR_OOM;
  }
  put_u16(p + 8, function);
  for (unsigned i = 0; i < count; i++) {
    put_s15f16(p + 12 + 4u * i, terms[i]);
  }
  return GCOL_OK;
}

/** Whether v2's curveType states @p curve as it is. */
static bool curve_is_v2_exact(const GCOL_Curve * c) {
  switch (c->transfer) {
  case GCOL_TRANSFER_LINEAR:
  case GCOL_TRANSFER_SRGB:
  case GCOL_TRANSFER_SAMPLED:
    return true;
  case GCOL_TRANSFER_GAMMA: {
    const double q = c->gamma_value * 256.0;
    return q >= 1.0 && q <= 65535.0 && q == gmath_floor(q);
  }
  default:
    return false;
  }
}

/** The TRC tag for one channel. */
static GCOL_Result add_curve(gcol_icc_build_t * b, const char * sig,
    const GCOL_Curve * c, bool v4) {
  switch (c->transfer) {
  case GCOL_TRANSFER_LINEAR: {
    unsigned char * p = add_tag(b, sig, "curv", 12u);
    return p ? GCOL_OK : GCOL_ERR_OOM;
  }
  case GCOL_TRANSFER_GAMMA: {
    if (!v4 || curve_is_v2_exact(c)) {
      const double q = gmath_floor(c->gamma_value * 256.0 + 0.5);
      if (!(q >= 1.0 && q <= 65535.0)) {
        return GCOL_ERR_UNSUPPORTED;
      }
      unsigned char * p = add_tag(b, sig, "curv", 14u);
      if (!p) {
        return GCOL_ERR_OOM;
      }
      put_u32(p + 8, 1u);
      put_u16(p + 12, (unsigned int)q);
      return GCOL_OK;
    }
    return add_para(b, sig, 0u, &c->gamma_value, 1u);
  }
  case GCOL_TRANSFER_SRGB:
    return add_table(b, sig, c, GCOL_ICC_SRGB_POINTS);
  case GCOL_TRANSFER_PARAMETRIC: {
    if (!v4) {
      return add_table(b, sig, c, GCOL_ICC_TABLE_POINTS);
    }
    const double * t = c->transfer_params;
    if (t[5] == 0.0 && t[6] == 0.0) {
      return add_para(b, sig, 3u, t, 5u);
    }
    return add_para(b, sig, 4u, t, 7u);
  }
  case GCOL_TRANSFER_BT1886: {
    if (!v4) {
      return add_table(b, sig, c, GCOL_ICC_TABLE_POINTS);
    }
    const double g = 2.4;
    if (!(c->black_level > 0.0)) {
      return add_para(b, sig, 0u, &g, 1u);
    }
    /* L/Lw = (A V + B)^2.4, function type 3 with nothing below d = 0. */
    const double B = gmath_pow(c->black_level, 1.0 / g);
    const double terms[5] = {g, 1.0 - B, B, 0.0, 0.0};
    return add_para(b, sig, 3u, terms, 5u);
  }
  case GCOL_TRANSFER_PQ:
  case GCOL_TRANSFER_HLG:
  case GCOL_TRANSFER_LOG100:
  case GCOL_TRANSFER_LOG316:
  case GCOL_TRANSFER_BT1361:
    return add_table(b, sig, c, GCOL_ICC_TABLE_POINTS);
  case GCOL_TRANSFER_SAMPLED: {
    if (c->sample_count > GCOL_ICC_MAX_TABLE) {
      return GCOL_ERR_LIMIT;
    }
    unsigned char * p = add_tag(b, sig, "curv", 12u + 2u * c->sample_count);
    if (!p) {
      return GCOL_ERR_OOM;
    }
    put_u32(p + 8, (uint32_t)c->sample_count);
    for (size_t i = 0; i < c->sample_count; i++) {
      put_u16(p + 12 + 2u * i, c->samples[i]);
    }
    return GCOL_OK;
  }
  default:
    return GCOL_ERR_INVALID;
  }
}

/**
 * Format a gamma value the way "%.4g" writes it in the C locale, whatever
 * LC_NUMERIC the calling application happens to have set: this string becomes
 * the profile's description, and the bytes of a saved document must not be a
 * function of the caller's locale.  Everything %.4g can emit for a finite
 * value is a digit, a sign or an exponent marker, so whatever else appears is
 * the separator; a multi-byte one collapses to a single '.'.
 */
static void format_gamma(char * buf, size_t size, double gamma) {
  (void)snprintf(buf, size, "%.4g", gamma);
  char * w = buf;
  const char * r = buf;
  while (*r) {
    const int numeric = (*r >= '0' && *r <= '9') || *r == '-' || *r == '+' ||
        *r == 'e' || *r == 'E';
    if (numeric) {
      *w++ = *r++;
      continue;
    }
    *w++ = '.';
    while (*r && !((*r >= '0' && *r <= '9') || *r == '-' || *r == '+' ||
        *r == 'e' || *r == 'E')) {
      r++;
    }
  }
  *w = '\0';
}

/** A name for the space, as someone reading the profile would want it. */
static void describe(GCOL_Primaries named, bool gray,
    const GCOL_Color_Info * info, char * out, size_t out_size) {
  static const char * const names[GCOL_PRIMARIES_COUNT] = {
      "RGB", "sRGB", "Adobe RGB (1998)", "Display P3", "BT.2020", "ProPhoto"};
  const char * space = gray ? "Gray" : names[named];
  const char * curve = NULL;
  switch (info->transfer) {
  case GCOL_TRANSFER_SRGB:
    curve = named == GCOL_PRIMARIES_SRGB && !gray ? NULL : "sRGB curve";
    break;
  case GCOL_TRANSFER_GAMMA: {
    char g[32];
    format_gamma(g, sizeof(g), info->gamma_value);
    (void)snprintf(out, out_size, "%s, gamma %s", space, g);
    return;
  }
  case GCOL_TRANSFER_LINEAR:
    curve = "linear";
    break;
  case GCOL_TRANSFER_PARAMETRIC:
    curve = "parametric curve";
    break;
  case GCOL_TRANSFER_BT1886:
    curve = "BT.1886";
    break;
  case GCOL_TRANSFER_PQ:
    curve = "PQ";
    break;
  case GCOL_TRANSFER_HLG:
    curve = "HLG";
    break;
  case GCOL_TRANSFER_LOG100:
    curve = "log 100:1";
    break;
  case GCOL_TRANSFER_LOG316:
    curve = "log 316:1";
    break;
  case GCOL_TRANSFER_BT1361:
    curve = "BT.1361";
    break;
  case GCOL_TRANSFER_SAMPLED:
    curve = "sampled curve";
    break;
  case GCOL_TRANSFER_PER_CHANNEL:
    curve = "per-channel curves";
    break;
  default:
    break;
  }
  if (curve) {
    (void)snprintf(out, out_size, "%s, %s", space, curve);
  }
  else {
    (void)snprintf(out, out_size, "%s", space);
  }
}

/** A curve no curveType or parametricCurveType names, written as a table. */
static bool curve_is_named_table(const GCOL_Curve * c) {
  switch (c->transfer) {
  case GCOL_TRANSFER_PQ:
  case GCOL_TRANSFER_HLG:
  case GCOL_TRANSFER_LOG100:
  case GCOL_TRANSFER_LOG316:
  case GCOL_TRANSFER_BT1361:
    return true;
  default:
    return false;
  }
}

/** The cicp tag for @p info, whose channels share @p c: the code points a
 * profile states beside a table, or beside BT.709's curve.  False where the
 * TRC states the curve itself. */
static bool cicp_for(const GCOL_Color_Info * info, const GCOL_Curve * c,
    unsigned * primaries, unsigned * transfer) {
  GCOL_Color_Info stated = *info;
  stated.primaries_stated = false;
  stated.white_stated = false;
  if (!gcol_color_info_to_cicp(&stated, primaries, transfer) ||
      !(curve_is_named_table(c) || *transfer == 1u)) {
    return false;
  }
  stated = *info;
  stated.transfer = GCOL_TRANSFER_UNKNOWN;
  unsigned unused = 0u;
  if (!gcol_color_info_to_cicp(&stated, primaries, &unused)) {
    *primaries = 2u; /* Unspecified: the colorants say. */
  }
  return true;
}

/** Lay the tags out after the table, sharing identical data. */
static GCOL_Result assemble(const gcol_icc_build_t * b, bool v4, bool gray,
    uint32_t intent, uint32_t header_flags, unsigned char ** out,
    size_t * out_size) {
  size_t offset[GCOL_ICC_MAX_TAGS];
  size_t total = GCOL_ICC_HEADER_SIZE + 4u +
      (size_t)b->count * GCOL_ICC_TAG_ENTRY_SIZE;
  for (unsigned i = 0; i < b->count; i++) {
    unsigned same = i;
    for (unsigned j = 0; j < i; j++) {
      if (b->tag[j].size == b->tag[i].size &&
          memcmp(b->tag[j].data, b->tag[i].data, b->tag[i].size) == 0) {
        same = j;
        break;
      }
    }
    if (same != i) {
      offset[i] = offset[same];
      continue;
    }
    offset[i] = total;
    total += (b->tag[i].size + 3u) & ~(size_t)3u;
  }

  unsigned char * buf =
      (unsigned char *)b->alloc->calloc_fn(b->alloc->ctx, 1, total);
  if (!buf) {
    return GCOL_ERR_OOM;
  }
  /* Header (ICC.1 7.2).  Fields not set here are zero. */
  put_u32(buf, (uint32_t)total);
  put_u32(buf + 8, v4 ? 0x04400000u : 0x02100000u);
  memcpy(buf + 12, "mntr", 4);
  memcpy(buf + 16, gray ? "GRAY" : "RGB ", 4);
  memcpy(buf + 20, "XYZ ", 4);
  memcpy(buf + 36, "acsp", 4);
  put_u32(buf + 64, intent);
  for (int i = 0; i < 3; i++) {
    put_u32(buf + 68 + 4 * i, gcol_icc_d50_fixed[i]);
  }

  put_u32(buf + GCOL_ICC_HEADER_SIZE, b->count);
  for (unsigned i = 0; i < b->count; i++) {
    unsigned char * e = buf + GCOL_ICC_HEADER_SIZE + 4u +
        (size_t)i * GCOL_ICC_TAG_ENTRY_SIZE;
    put_u32(e, b->tag[i].sig);
    put_u32(e + 4, (uint32_t)offset[i]);
    put_u32(e + 8, (uint32_t)b->tag[i].size);
    memcpy(buf + offset[i], b->tag[i].data, b->tag[i].size);
  }

  if (v4) {
    /* The profile ID, computed with the flags, intent and ID fields zero. */
    unsigned char id[16];
    unsigned char intent_bytes[4];
    memcpy(intent_bytes, buf + 64, 4);
    memset(buf + 64, 0, 4);
    if (gsec_md5(buf, total, id) != GSEC_OK) {
      b->alloc->free_fn(b->alloc->ctx, buf);
      return GCOL_ERR_INTERNAL;
    }
    memcpy(buf + 64, intent_bytes, 4);
    memcpy(buf + 84, id, 16);
  }
  put_u32(buf + 44, header_flags);
  *out = buf;
  *out_size = total;
  return GCOL_OK;
}

/** Everything the tags are made from, checked. */
typedef struct {
  GCOL_Curve curve[3];
  unsigned channels;
  GCOL_Primaries named;
  double chad[9];
  double colorant[9]; /**< Row-major RGB to PCS XYZ. */
  double luminance;   /**< 0 when the profile states none. */
} gcol_icc_plan_t;

static GCOL_Result plan_profile(
    const GCOL_Color_Info * info, bool gray, gcol_icc_plan_t * plan) {
  if ((unsigned)info->intent >= (unsigned)GCOL_INTENT_COUNT ||
      (unsigned)info->reference >= (unsigned)GCOL_REFERENCE_COUNT ||
      (unsigned)info->sample_scale >= (unsigned)GCOL_SAMPLE_SCALE_COUNT ||
      (unsigned)info->transfer >= (unsigned)GCOL_TRANSFER_COUNT ||
      !(info->white_luminance >= 0.0) || !(info->black_luminance >= 0.0)) {
    return GCOL_ERR_INVALID;
  }
  if (info->transfer == GCOL_TRANSFER_UNKNOWN ||
      (gray && info->transfer == GCOL_TRANSFER_PER_CHANNEL)) {
    return GCOL_ERR_INVALID;
  }
  plan->channels = gray ? 1u : 3u;
  for (unsigned i = 0; i < plan->channels; i++) {
    GCOL_Result r = gcol_color_info_curve(info, i, &plan->curve[i]);
    if (r != GCOL_OK) {
      return GCOL_ERR_INVALID;
    }
  }

  /* The white and primaries.  Named primaries stated without a white carry
   * their space's white, which is what the name means. */
  GCOL_Gamut g = info->gamut;
  plan->named = GCOL_PRIMARIES_UNKNOWN;
  if (!gray) {
    if (!info->primaries_stated) {
      return GCOL_ERR_INVALID;
    }
    if (!info->white_stated) {
      memset(&g.white, 0, sizeof(g.white));
    }
    plan->named = gcol_gamut_identify(&g, GCOL_GAMUT_TOLERANCE_DEFAULT);
    if (!info->white_stated) {
      GCOL_Gamut named;
      if (!gcol_gamut_named(plan->named, &named)) {
        return GCOL_ERR_INVALID;
      }
      g.white = named.white;
    }
  }
  else if (!info->white_stated) {
    return GCOL_ERR_INVALID;
  }
  if (g.white.y == 0.0 || !(gmath_fabs(g.white.x) <= DBL_MAX) ||
      !(gmath_fabs(g.white.y) <= DBL_MAX)) {
    return GCOL_ERR_INVALID;
  }

  const double sum = 0.9642 + 1.0 + 0.8249;
  const GCOL_Chromaticity d50 = {0.9642 / sum, 1.0 / sum};
  GCOL_Result r =
      gcol_chromatic_adapt(g.white, d50, GCOL_CAT_BRADFORD, plan->chad);
  if (r != GCOL_OK) {
    return r;
  }
  for (int i = 0; i < 9; i++) {
    if (!fits_s15f16(plan->chad[i])) {
      return GCOL_ERR_UNSUPPORTED;
    }
  }
  if (!gray) {
    double native[9];
    r = gcol_gamut_to_xyz(&g, native);
    if (r != GCOL_OK) {
      return r;
    }
    gcol_mat3_mul(plan->chad, native, plan->colorant);
    for (int i = 0; i < 9; i++) {
      if (!fits_s15f16(plan->colorant[i])) {
        return GCOL_ERR_UNSUPPORTED;
      }
    }
  }

  plan->luminance = info->white_luminance;
  if (!(plan->luminance > 0.0) && plan->curve[0].transfer == GCOL_TRANSFER_PQ) {
    plan->luminance = 10000.0;
  }
  if (plan->luminance > 0.0 && !fits_s15f16(plan->luminance)) {
    return GCOL_ERR_UNSUPPORTED;
  }
  return GCOL_OK;
}

static GCOL_Result add_tags(gcol_icc_build_t * b,
    const GCOL_Color_Info * info, const gcol_icc_plan_t * plan, bool v4) {
  const bool gray = plan->channels == 1u;
  char desc[96];
  describe(plan->named, gray, info, desc, sizeof(desc));
  GCOL_Result r = add_text(b, "desc", desc, v4, true);
  if (r == GCOL_OK) {
    r = add_text(b, "cprt", "No copyright, use freely.", v4, false);
  }
  if (r == GCOL_OK) {
    r = add_d50(b, "wtpt");
  }
  if (r != GCOL_OK) {
    return r;
  }

  /* chad, unless the white already is the PCS white. */
  bool adapts = false;
  for (int i = 0; i < 9; i++) {
    if (to_s15f16(plan->chad[i]) != (i % 4 == 0 ? 65536 : 0)) {
      adapts = true;
    }
  }
  if (adapts) {
    unsigned char * p = add_tag(b, "chad", "sf32", 8u + 36u);
    if (!p) {
      return GCOL_ERR_OOM;
    }
    for (int i = 0; i < 9; i++) {
      put_s15f16(p + 8 + 4 * i, plan->chad[i]);
    }
  }

  if (gray) {
    r = add_curve(b, "kTRC", &plan->curve[0], v4);
  }
  else {
    static const char * const xyz_sig[3] = {"rXYZ", "gXYZ", "bXYZ"};
    static const char * const trc_sig[3] = {"rTRC", "gTRC", "bTRC"};
    for (int c = 0; c < 3 && r == GCOL_OK; c++) {
      const double column[3] = {
          plan->colorant[c], plan->colorant[3 + c], plan->colorant[6 + c]};
      r = add_xyz(b, xyz_sig[c], column);
    }
    for (int c = 0; c < 3 && r == GCOL_OK; c++) {
      r = add_curve(b, trc_sig[c], &plan->curve[c], v4);
    }
  }
  if (r == GCOL_OK && plan->luminance > 0.0) {
    const double lumi[3] = {0.0, plan->luminance, 0.0};
    r = add_xyz(b, "lumi", lumi);
  }
  if (r == GCOL_OK && v4 && !gray) {
    unsigned primaries = 0u, transfer = 0u;
    if (cicp_for(info, &plan->curve[0], &primaries, &transfer)) {
      unsigned char * p = add_tag(b, "cicp", "cicp", 12u);
      if (!p) {
        return GCOL_ERR_OOM;
      }
      p[8] = (unsigned char)primaries;
      p[9] = (unsigned char)transfer;
      p[10] = 0u; /* RGB: no matrix. */
      p[11] = 1u; /* Full range. */
    }
  }
  return r;
}

GCOL_API GCOL_Result gcol_icc_write(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * info, uint32_t flags, void ** out_bytes,
    size_t * out_size) {
  if (out_bytes) {
    *out_bytes = NULL;
  }
  if (out_size) {
    *out_size = 0;
  }
  const uint32_t known =
      GCOL_ICC_WRITE_EMBEDDED | GCOL_ICC_WRITE_V2 | GCOL_ICC_WRITE_GRAY;
  if (!out_bytes || !out_size || !info || (flags & ~known) != 0u) {
    return GCOL_ERR_INVALID;
  }
  if (!alloc) {
    alloc = gcol_allocator_default();
  }
  const bool gray = (flags & GCOL_ICC_WRITE_GRAY) != 0u;
  gcol_icc_plan_t plan;
  memset(&plan, 0, sizeof(plan));
  GCOL_Result r = plan_profile(info, gray, &plan);
  if (r != GCOL_OK) {
    return r;
  }

  bool v4 = false;
  for (unsigned i = 0; i < plan.channels; i++) {
    const GCOL_Curve * c = &plan.curve[i];
    if (!curve_is_v2_exact(c) &&
        /* A table is all v4 could add for a curve only cicp names, and cicp
         * is for RGB alone. */
        !(gray && curve_is_named_table(c))) {
      v4 = true;
    }
  }
  if (flags & GCOL_ICC_WRITE_V2) {
    v4 = false;
  }

  gcol_icc_build_t b;
  memset(&b, 0, sizeof(b));
  b.alloc = alloc;
  r = add_tags(&b, info, &plan, v4);
  if (r == GCOL_OK) {
    unsigned char * bytes = NULL;
    r = assemble(&b, v4, gray, (uint32_t)info->intent,
        (flags & GCOL_ICC_WRITE_EMBEDDED) ? 1u : 0u, &bytes, out_size);
    if (r == GCOL_OK) {
      *out_bytes = bytes;
    }
  }
  for (unsigned i = 0; i < b.count; i++) {
    alloc->free_fn(alloc->ctx, b.tag[i].data);
  }
  return r;
}

GCOL_API void gcol_icc_bytes_free(const GCOL_Allocator * alloc, void * bytes) {
  if (!bytes) {
    return;
  }
  if (!alloc) {
    alloc = gcol_allocator_default();
  }
  alloc->free_fn(alloc->ctx, bytes);
}
