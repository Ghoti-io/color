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
 * Transforms through PCS XYZ: descriptions (RGB, gray, Lab, XYZ) and ICC
 * tables, with optional BPC and BT.2390 PQ EETF.
 */

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/math.h>
#include <ghoti.io/color/transform.h>

#include "../icc/icc_internal.h"
#include "../icc/icc_lut.h"
#include "../math/matrix_internal.h"
#include "../transfer/transfer_internal.h"

#include <float.h>
#include <ghoti.io/math/basic.h>
#include <math.h>
#include <string.h>

/* Not isfinite: the Windows headers' macro converts its argument to float on one path, which -Wfloat-conversion refuses. */
#define gcol_finite(x) (gmath_fabs((double) (x)) <= DBL_MAX)

enum {
  GCOL_XFORM_MATRIX = 0,
  GCOL_XFORM_ICC_LUT = 1,  ///< Device→PCS→RGB destination.
  GCOL_XFORM_ICC_B2A = 2   ///< RGB→PCS→device (BToA / destination CMYK).
};

/** One channel's curve as the transform holds it: its own copy of a table,
 * and for a sampled destination the envelope the inverse searches. */
typedef struct {
  GCOL_Curve curve;
  uint16_t * table;    ///< Owned; curve.samples points here when SAMPLED.
  uint16_t * envelope; ///< Owned; NULL unless a sampled destination.
  bool falls;          ///< The sampled table falls.
} gcol_xform_curve_t;

struct GCOL_Transform {
  GCOL_Allocator alloc;
  GCOL_Color_Info src;
  GCOL_Color_Info dst;
  int kind;
  /**
   * Matrix path: src linear RGB → PCS XYZ (D50 for relative; native for
   * absolute). LUT A2B path: PCS XYZ → dst linear RGB. LUT B2A path: src
   * linear RGB → PCS XYZ.
   */
  double src_to_pcs[9];
  double pcs_to_dst[9];
  /**
   * Absolute colorimetric scale applied to PCS XYZ after A2B / before B2A.
   * Relative intents leave this as (1,1,1). Absolute uses media_white / D50.
   */
  double abs_scale[3];
  /** BPC endpoints in PCS XYZ; identity when BPC is off or unavailable. */
  double bpc_src_black[3];
  double bpc_src_white[3];
  double bpc_dst_black[3];
  double bpc_dst_white[3];
  int bpc_enabled;
  /** PQ EETF: source/target peaks in nits; enabled when TONE_MAP + PQ abs. */
  int tone_map_enabled;
  double tone_src_peak;
  double tone_dst_peak;
  double tone_dst_black;
  uint32_t flags;
  GCOL_CMYK_Polarity cmyk_polarity;
  /** Borrowed from the profile passed to create_icc; not owned. */
  const gcol_icc_lut_t * lut;
  /** Borrowed profile for LUT BPC (bkpt); may be NULL. */
  const GCOL_ICC_Profile * icc_profile;
  uint8_t src_channels;
  uint8_t dst_channels;
  /** LAB or XYZ when the source takes that layout; RGB otherwise, where the
   * channel count says which layout fits. */
  GCOL_Pixel_Model src_model;
  /** XYZ of a Lab source's white. */
  double src_white[3];
  gcol_xform_curve_t src_curve[3];
  gcol_xform_curve_t dst_curve[3];
  /** Source over destination white when both are absolute, else 1. */
  double absolute_ratio;
};

/** ICC PCS illuminant XYZ (D50). */
static const double gcol_pcs_d50_xyz[3] = {0.9642, 1.0000, 0.8249};
/** The same white as a chromaticity, for adapting to and from it.  It is
 * derived, because the rounded (0.3457, 0.3585) is a slightly different white
 * from the one the tables and gray profiles state. */
static const GCOL_Chromaticity gcol_pcs_d50 = {
    0.9642 / (0.9642 + 1.0 + 0.8249), 1.0 / (0.9642 + 1.0 + 0.8249)};

static void abs_scale_from_profile(const GCOL_ICC_Profile * profile,
    GCOL_Rendering_Intent intent, double out[3]) {
  out[0] = out[1] = out[2] = 1.0;
  if (intent != GCOL_INTENT_ABSOLUTE_COLORIMETRIC || !profile) {
    return;
  }
  if (!profile->has_wtpt) {
    return;
  }
  for (int i = 0; i < 3; i++) {
    if (profile->wtpt[i] > 0.0) {
      out[i] = profile->wtpt[i] / gcol_pcs_d50_xyz[i];
    }
  }
}

static void bpc_identity(double black[3], double white[3]) {
  black[0] = black[1] = black[2] = 0.0;
  white[0] = gcol_pcs_d50_xyz[0];
  white[1] = gcol_pcs_d50_xyz[1];
  white[2] = gcol_pcs_d50_xyz[2];
}

/** Map PCS XYZ through source/dest black–white ranges (opt-in BPC). */
static void apply_bpc(const GCOL_Transform * x, double xyz[3]) {
  if (!x->bpc_enabled) {
    return;
  }
  for (int i = 0; i < 3; i++) {
    const double span_s = x->bpc_src_white[i] - x->bpc_src_black[i];
    const double span_d = x->bpc_dst_white[i] - x->bpc_dst_black[i];
    if (span_s > 1e-12) {
      xyz[i] = (xyz[i] - x->bpc_src_black[i]) / span_s * span_d +
          x->bpc_dst_black[i];
    }
  }
}

/**
 * Chromaticity-preserving PQ EETF on PCS XYZ: remap Y in nits, scale XZ.
 * @p xyz is relative to the source peak (Y≈1 at source white); output is
 * relative to the destination peak (Y≈1 at destination white).
 */
static void apply_tone_map(const GCOL_Transform * x, double xyz[3]) {
  if (!x->tone_map_enabled) {
    return;
  }
  const double y = xyz[1];
  if (!(y > 0.0) || !(x->tone_dst_peak > 0.0)) {
    return;
  }
  const double nits_in = y * x->tone_src_peak;
  const double nits_out = gcol_tone_map_pq_eetf(
      nits_in, x->tone_src_peak, x->tone_dst_peak, x->tone_dst_black);
  const double y_out = nits_out / x->tone_dst_peak;
  const double s = y_out / y;
  xyz[0] *= s;
  xyz[1] = y_out;
  xyz[2] *= s;
}

/** Black as a fraction of white_luminance → PCS XYZ under D50. */
static void black_from_luminance(const GCOL_Color_Info * info, double black[3]) {
  black[0] = black[1] = black[2] = 0.0;
  if (info->black_luminance > 0.0 && info->white_luminance > 0.0) {
    const double f = info->black_luminance / info->white_luminance;
    black[0] = f * gcol_pcs_d50_xyz[0];
    black[1] = f * gcol_pcs_d50_xyz[1];
    black[2] = f * gcol_pcs_d50_xyz[2];
  }
}

static void setup_bpc_matrix(GCOL_Transform * x, const GCOL_Color_Info * src,
    const GCOL_Color_Info * dst, uint32_t flags) {
  bpc_identity(x->bpc_src_black, x->bpc_src_white);
  bpc_identity(x->bpc_dst_black, x->bpc_dst_white);
  x->bpc_enabled = 0;
  if ((flags & GCOL_TRANSFORM_BPC) == 0u) {
    return;
  }
  black_from_luminance(src, x->bpc_src_black);
  black_from_luminance(dst, x->bpc_dst_black);
  x->bpc_enabled = 1;
}

/**
 * A profile's bkpt as the colorimetric tables' PCS states it.  The tag is a
 * measured XYZ and that PCS is relative to the media white, which it puts at
 * D50; so the white of either side stays D50 and the black is scaled to it.
 */
static void media_black(const GCOL_ICC_Profile * profile, double black[3]) {
  if (!profile->has_bkpt) {
    return;
  }
  for (int i = 0; i < 3; i++) {
    black[i] = profile->bkpt[i];
    if (profile->has_wtpt && profile->wtpt[i] > 0.0) {
      black[i] *= gcol_pcs_d50_xyz[i] / profile->wtpt[i];
    }
  }
}

/* Absolute colorimetric takes no black-point compensation: it keeps the
 * measured colors, and littleCMS refuses the pair too. */
static void setup_bpc_icc_src(GCOL_Transform * x, const GCOL_ICC_Profile * src,
    const GCOL_Color_Info * dst, GCOL_Rendering_Intent intent,
    uint32_t flags) {
  bpc_identity(x->bpc_src_black, x->bpc_src_white);
  bpc_identity(x->bpc_dst_black, x->bpc_dst_white);
  x->bpc_enabled = 0;
  if ((flags & GCOL_TRANSFORM_BPC) == 0u ||
      intent == GCOL_INTENT_ABSOLUTE_COLORIMETRIC) {
    return;
  }
  media_black(src, x->bpc_src_black);
  black_from_luminance(dst, x->bpc_dst_black);
  x->bpc_enabled = 1;
}

static void setup_bpc_icc_dst(GCOL_Transform * x, const GCOL_Color_Info * src,
    const GCOL_ICC_Profile * dst, GCOL_Rendering_Intent intent,
    uint32_t flags) {
  bpc_identity(x->bpc_src_black, x->bpc_src_white);
  bpc_identity(x->bpc_dst_black, x->bpc_dst_white);
  x->bpc_enabled = 0;
  if ((flags & GCOL_TRANSFORM_BPC) == 0u ||
      intent == GCOL_INTENT_ABSOLUTE_COLORIMETRIC) {
    return;
  }
  black_from_luminance(src, x->bpc_src_black);
  media_black(dst, x->bpc_dst_black);
  x->bpc_enabled = 1;
}

static void setup_tone_map(GCOL_Transform * x, const GCOL_Color_Info * src,
    const GCOL_Color_Info * dst, uint32_t flags) {
  x->tone_map_enabled = 0;
  x->tone_src_peak = 0.0;
  x->tone_dst_peak = 0.0;
  x->tone_dst_black = 0.0;
  if ((flags & GCOL_TRANSFORM_TONE_MAP) == 0u) {
    return;
  }
  if (!src || src->sample_scale != GCOL_SAMPLE_SCALE_ABSOLUTE) {
    return;
  }
  for (unsigned i = 0; i < 3u; i++) {
    GCOL_Curve c;
    if (gcol_color_info_curve(src, i, &c) != GCOL_OK ||
        c.transfer != GCOL_TRANSFER_PQ) {
      return;
    }
  }
  double src_peak = src->white_luminance;
  if (!(src_peak > 0.0)) {
    src_peak = 10000.0;
  }
  double dst_peak = 0.0;
  if (dst) {
    dst_peak = dst->white_luminance;
    if (!(dst_peak > 0.0)) {
      double conv = 0.0;
      (void)gcol_transfer_conventions(dst->transfer, NULL, NULL, &conv);
      dst_peak = conv > 0.0 ? conv : 100.0;
    }
    if (dst->black_luminance > 0.0) {
      x->tone_dst_black = dst->black_luminance;
    }
  } else {
    dst_peak = 100.0;
  }
  x->tone_map_enabled = 1;
  x->tone_src_peak = src_peak;
  x->tone_dst_peak = dst_peak;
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

static bool layout_ok_src(
    const GCOL_Sample_Layout * layout, const GCOL_Transform * x) {
  if (!layout || layout->type >= GCOL_SAMPLE_TYPE_COUNT) {
    return false;
  }
  if (x->src_model == GCOL_PIXEL_LAB || x->src_model == GCOL_PIXEL_XYZ) {
    /* Values, not fractions: an integer type has no way to hold them. */
    return layout->model == x->src_model && layout->type != GCOL_SAMPLE_UINT8 &&
        (layout->channel_count == 3u || layout->channel_count == 4u);
  }
  if (layout->model == GCOL_PIXEL_CMYK) {
    return layout->channel_count == 4u && x->src_channels == 4u;
  }
  if (layout->model == GCOL_PIXEL_GRAY) {
    return x->src_channels == 1u &&
        (layout->channel_count == 1u || layout->channel_count == 2u);
  }
  if (layout->model != GCOL_PIXEL_RGB) {
    return false;
  }
  if (x->src_channels != 3u) {
    /* A CMYK profile needs a CMYK layout, a gray endpoint a gray one. */
    return false;
  }
  return layout->channel_count == 3u || layout->channel_count == 4u;
}

static bool layout_ok_dst(
    const GCOL_Sample_Layout * layout, const GCOL_Transform * x) {
  if (!layout || layout->type >= GCOL_SAMPLE_TYPE_COUNT) {
    return false;
  }
  if (layout->model == GCOL_PIXEL_CMYK) {
    return layout->channel_count == 4u && x->dst_channels == 4u;
  }
  if (layout->model == GCOL_PIXEL_GRAY) {
    return x->dst_channels == 1u &&
        (layout->channel_count == 1u || layout->channel_count == 2u);
  }
  if (layout->model != GCOL_PIXEL_RGB || x->dst_channels != 3u) {
    return false;
  }
  return layout->channel_count == 3u || layout->channel_count == 4u;
}

static size_t sample_stride(const GCOL_Sample_Layout * layout) {
  size_t bytes = 0;
  switch (layout->type) {
  case GCOL_SAMPLE_UINT8:
    bytes = 1;
    break;
  case GCOL_SAMPLE_FLOAT32:
    bytes = 4;
    break;
  case GCOL_SAMPLE_FLOAT64:
    bytes = 8;
    break;
  case GCOL_SAMPLE_TYPE_COUNT:
    break;
  }
  return bytes * (size_t)layout->channel_count;
}

static void read_channels(const GCOL_Sample_Layout * layout,
    const unsigned char * p, double * ch, unsigned n, double * alpha) {
  *alpha = 1.0;
  switch (layout->type) {
  case GCOL_SAMPLE_UINT8:
    for (unsigned i = 0; i < n; i++) {
      ch[i] = (double)p[i] / 255.0;
    }
    if (layout->model != GCOL_PIXEL_CMYK && layout->channel_count == n + 1u) {
      *alpha = (double)p[n] / 255.0;
    }
    break;
  case GCOL_SAMPLE_FLOAT32: {
    const float * f = (const float *)(const void *)p;
    for (unsigned i = 0; i < n; i++) {
      ch[i] = (double)f[i];
    }
    if (layout->model != GCOL_PIXEL_CMYK && layout->channel_count == n + 1u) {
      *alpha = (double)f[n];
    }
    break;
  }
  case GCOL_SAMPLE_FLOAT64: {
    const double * d = (const double *)(const void *)p;
    for (unsigned i = 0; i < n; i++) {
      ch[i] = d[i];
    }
    if (layout->model != GCOL_PIXEL_CMYK && layout->channel_count == n + 1u) {
      *alpha = d[n];
    }
    break;
  }
  case GCOL_SAMPLE_TYPE_COUNT:
    break;
  }
}

/**
 * A unit-interval sample as the nearest 8-bit code.  Rounded, not truncated:
 * a code that comes back through the curves as 4.9999 is 5, and truncating
 * moved 44 of the 256 codes of an sRGB identity down by one.
 */
static unsigned char to_u8(double v) {
  return (unsigned char)(clamp01(v) * 255.0 + 0.5);
}

static void write_channels(const GCOL_Sample_Layout * layout, unsigned char * p,
    const double * ch, unsigned n, double alpha) {
  switch (layout->type) {
  case GCOL_SAMPLE_UINT8:
    for (unsigned i = 0; i < n; i++) {
      p[i] = to_u8(ch[i]);
    }
    if (layout->model != GCOL_PIXEL_CMYK && layout->channel_count == n + 1u) {
      p[n] = to_u8(alpha);
    }
    break;
  case GCOL_SAMPLE_FLOAT32: {
    float * f = (float *)(void *)p;
    for (unsigned i = 0; i < n; i++) {
      f[i] = (float)ch[i];
    }
    if (layout->model != GCOL_PIXEL_CMYK && layout->channel_count == n + 1u) {
      f[n] = (float)alpha;
    }
    break;
  }
  case GCOL_SAMPLE_FLOAT64: {
    double * d = (double *)(void *)p;
    for (unsigned i = 0; i < n; i++) {
      d[i] = ch[i];
    }
    if (layout->model != GCOL_PIXEL_CMYK && layout->channel_count == n + 1u) {
      d[n] = alpha;
    }
    break;
  }
  case GCOL_SAMPLE_TYPE_COUNT:
    break;
  }
}

static GCOL_Result build_rgb_to_pcs(
    const GCOL_Color_Info * info, int absolute, double out[9]) {
  double m[9];
  GCOL_Result r = gcol_gamut_to_xyz(&info->gamut, m);
  if (r != GCOL_OK) {
    return r;
  }
  if (absolute) {
    /* Absolute colorimetric: keep native XYZ; do not Bradford-adapt to D50. */
    memcpy(out, m, sizeof(m));
    return GCOL_OK;
  }
  double adapt[9];
  r = gcol_chromatic_adapt(
      info->gamut.white, gcol_pcs_d50, GCOL_CAT_BRADFORD, adapt);
  if (r != GCOL_OK) {
    return r;
  }
  gcol_mat3_mul(adapt, m, out);
  return GCOL_OK;
}

/** XYZ of a white of Y = 1 stated as a chromaticity. */
static GCOL_Result white_xyz(GCOL_Chromaticity c, double w[3]) {
  if (!gcol_finite(c.x) || !gcol_finite(c.y) || c.y == 0.0) {
    return GCOL_ERR_INVALID;
  }
  w[0] = c.x / c.y;
  w[1] = 1.0;
  w[2] = (1.0 - c.x - c.y) / c.y;
  return GCOL_OK;
}

/**
 * The matrix from a source's XYZ to the PCS: identity under absolute
 * colorimetric, Bradford from its white to D50 otherwise.
 */
static GCOL_Result build_xyz_to_pcs(
    const GCOL_Color_Info * info, int absolute, double out[9]) {
  if (!absolute) {
    return gcol_chromatic_adapt(
        info->gamut.white, gcol_pcs_d50, GCOL_CAT_BRADFORD, out);
  }
  memset(out, 0, 9 * sizeof(double));
  out[0] = out[4] = out[8] = 1.0;
  return GCOL_OK;
}

/** L*a*b* to XYZ relative to @p white (CIE 15). */
static void lab_to_xyz(
    const double white[3], const double lab[3], double xyz[3]) {
  const double edge = 6.0 / 29.0;
  const double slope = 3.0 * edge * edge;
  const double fy = (lab[0] + 16.0) / 116.0;
  const double f[3] = {fy + lab[1] / 500.0, fy, fy - lab[2] / 200.0};
  for (int i = 0; i < 3; i++) {
    const double t = f[i];
    xyz[i] = white[i] * (t > edge ? t * t * t : slope * (t - 4.0 / 29.0));
  }
}

/** cd/m^2 of a full-scale sample of an absolute description, or 0. */
static double absolute_white(
    const GCOL_Color_Info * info, const GCOL_Curve * curve) {
  if (info->white_luminance > 0.0) {
    return info->white_luminance;
  }
  double conventional = 0.0;
  (void)gcol_transfer_conventions(
      curve->transfer, NULL, NULL, &conventional);
  return conventional;
}

/**
 * Decode channel @p c to linear light relative to the source's white.  A PQ
 * sample of an absolute description is divided by white_luminance (10000
 * cd/m^2 when unstated): a hard scale, not a filmic curve.
 */
static double decode_to_relative(
    const GCOL_Transform * x, unsigned c, double encoded) {
  const gcol_xform_curve_t * h = &x->src_curve[c];
  const bool unmirrored =
      (x->flags & GCOL_TRANSFORM_NEGATIVE_UNMIRRORED) != 0u;
  double lin = gcol_curve_eval_decode(&h->curve, encoded, unmirrored);
  if (x->src.sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE &&
      h->curve.transfer == GCOL_TRANSFER_PQ) {
    /* PQ decode yields a fraction of 10000 cd/m^2. */
    lin = lin * 10000.0 / absolute_white(&x->src, &h->curve);
  }
  return lin;
}

static double encode_from_relative(
    const GCOL_Transform * x, unsigned c, double linear) {
  const gcol_xform_curve_t * h = &x->dst_curve[c];
  if (x->dst.sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE &&
      h->curve.transfer == GCOL_TRANSFER_PQ) {
    linear = linear * absolute_white(&x->dst, &h->curve) / 10000.0;
  }
  if (h->envelope) {
    return gcol_table_invert_envelope(
        h->envelope, h->curve.sample_count, h->falls, linear);
  }
  return gcol_curve_eval_encode(&h->curve, linear,
      (x->flags & GCOL_TRANSFORM_NEGATIVE_UNMIRRORED) != 0u);
}

/* The pointers are the caller's; the transform keeps its own curve copies. */
static void copy_info(GCOL_Color_Info * dst, const GCOL_Color_Info * src) {
  *dst = *src;
  dst->icc_bytes = NULL;
  dst->icc_size = 0;
  dst->icc_linked_path = NULL;
  dst->transfer_samples = NULL;
  dst->transfer_sample_count = 0;
  for (int i = 0; i < 3; i++) {
    dst->channel_curves[i].samples = NULL;
    dst->channel_curves[i].sample_count = 0;
  }
}

#define GCOL_TRANSFORM_FLAGS                                             \
  (GCOL_TRANSFORM_CLIP | GCOL_TRANSFORM_BPC | GCOL_TRANSFORM_TONE_MAP |  \
      GCOL_TRANSFORM_NEGATIVE_UNMIRRORED | GCOL_TRANSFORM_TETRAHEDRAL)

/* The arguments every create function takes. */
static bool arguments_ok(
    GCOL_Rendering_Intent intent, uint32_t flags, int cmyk_polarity) {
  return (unsigned)intent < (unsigned)GCOL_INTENT_COUNT &&
      (flags & ~(uint32_t)GCOL_TRANSFORM_FLAGS) == 0u &&
      (unsigned)cmyk_polarity < (unsigned)GCOL_CMYK_POLARITY_COUNT;
}

/**
 * Check one endpoint's description: ::GCOL_OK with its @p channels curves in
 * @p out, ::GCOL_ERR_UNSUPPORTED where it states no transfer (or a
 * destination curve that has no inverse), ::GCOL_ERR_INVALID where it states
 * something that is not a curve.
 */
static GCOL_Result endpoint_curves(const GCOL_Color_Info * info,
    unsigned channels, bool destination, GCOL_Curve out[3]) {
  if ((unsigned)info->transfer >= (unsigned)GCOL_TRANSFER_COUNT ||
      (unsigned)info->reference >= (unsigned)GCOL_REFERENCE_COUNT ||
      (unsigned)info->sample_scale >= (unsigned)GCOL_SAMPLE_SCALE_COUNT) {
    return GCOL_ERR_INVALID;
  }
  if (channels == 1u && info->transfer == GCOL_TRANSFER_PER_CHANNEL) {
    return GCOL_ERR_INVALID;
  }
  for (unsigned i = 0; i < channels; i++) {
    GCOL_Result r = gcol_color_info_curve(info, i, &out[i]);
    if (r != GCOL_OK) {
      return r;
    }
    if (destination && !gcol_curve_is_invertible(&out[i])) {
      return GCOL_ERR_UNSUPPORTED;
    }
  }
  return GCOL_OK;
}

static uint16_t * copy_table(
    const GCOL_Allocator * a, const uint16_t * samples, size_t n) {
  uint16_t * t = (uint16_t *)a->calloc_fn(a->ctx, n, sizeof(uint16_t));
  if (t) {
    memcpy(t, samples, n * sizeof(uint16_t));
  }
  return t;
}

/* Copy @p curves into @p out; on failure the caller frees the transform. */
static GCOL_Result hold_curves(const GCOL_Allocator * a,
    const GCOL_Curve curves[3], unsigned channels, bool destination,
    gcol_xform_curve_t out[3]) {
  for (unsigned i = 0; i < channels; i++) {
    out[i].curve = curves[i];
    out[i].curve.samples = NULL;
    if (curves[i].transfer != GCOL_TRANSFER_SAMPLED) {
      continue;
    }
    const size_t n = curves[i].sample_count;
    out[i].table = copy_table(a, curves[i].samples, n);
    if (!out[i].table) {
      return GCOL_ERR_OOM;
    }
    out[i].curve.samples = out[i].table;
    out[i].falls = gcol_table_falls(out[i].table, n);
    if (destination) {
      out[i].envelope = copy_table(a, out[i].table, n);
      if (!out[i].envelope) {
        return GCOL_ERR_OOM;
      }
      gcol_table_envelope(out[i].table, n, out[i].envelope);
    }
  }
  return GCOL_OK;
}


/**
 * A gray endpoint as a 3x3 on (lin, 0, 0): the white scaled by the sample
 * (ICC.1 F.2) - D50 under relative intent, the stated white under absolute.
 */
static GCOL_Result build_gray_to_pcs(
    const GCOL_Color_Info * info, int absolute, double out[9]) {
  double w[3];
  if (absolute) {
    GCOL_Result r = white_xyz(info->gamut.white, w);
    if (r != GCOL_OK) {
      return r;
    }
  }
  else {
    memcpy(w, gcol_pcs_d50_xyz, sizeof(w));
  }
  memset(out, 0, 9 * sizeof(double));
  out[0] = w[0];
  out[3] = w[1];
  out[6] = w[2];
  return GCOL_OK;
}

GCOL_API GCOL_Result gcol_transform_create(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * src, const GCOL_Color_Info * dst,
    GCOL_Rendering_Intent intent, uint32_t flags, GCOL_Transform ** out) {
  return gcol_transform_create_model(alloc, src, GCOL_PIXEL_RGB, dst,
      GCOL_PIXEL_RGB, intent, flags, out);
}

GCOL_API GCOL_Result gcol_transform_create_model(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * src, GCOL_Pixel_Model src_model,
    const GCOL_Color_Info * dst, GCOL_Pixel_Model dst_model,
    GCOL_Rendering_Intent intent, uint32_t flags, GCOL_Transform ** out) {
  if (!out) {
    return GCOL_ERR_INVALID;
  }
  *out = NULL;
  if (!src || !dst) {
    return GCOL_ERR_INVALID;
  }
  const bool src_cie =
      src_model == GCOL_PIXEL_LAB || src_model == GCOL_PIXEL_XYZ;
  if ((src_model != GCOL_PIXEL_RGB && src_model != GCOL_PIXEL_GRAY &&
          !src_cie) ||
      (dst_model != GCOL_PIXEL_RGB && dst_model != GCOL_PIXEL_GRAY)) {
    return GCOL_ERR_INVALID;
  }
  /* Colorimetry has no transfer curve: whatever the description says about
   * one is not about these samples. */
  GCOL_Color_Info cie;
  if (src_cie) {
    cie = *src;
    cie.transfer = GCOL_TRANSFER_UNKNOWN;
    src = &cie;
  }
  const bool src_gray = src_model == GCOL_PIXEL_GRAY;
  const bool dst_gray = dst_model == GCOL_PIXEL_GRAY;
  // Gray, Lab and XYZ need a white and nothing else; RGB needs primaries too.
  if (!src->white_stated || !dst->white_stated ||
      (!src_gray && !src_cie && !src->primaries_stated) ||
      (!dst_gray && !dst->primaries_stated)) {
    return GCOL_ERR_INVALID;
  }
  if (!arguments_ok(intent, flags, GCOL_CMYK_POLARITY_UNKNOWN)) {
    return GCOL_ERR_INVALID;
  }
  if ((unsigned)src->reference >= (unsigned)GCOL_REFERENCE_COUNT ||
      (unsigned)src->sample_scale >= (unsigned)GCOL_SAMPLE_SCALE_COUNT) {
    return GCOL_ERR_INVALID;
  }
  const unsigned src_channels = src_gray ? 1u : 3u;
  const unsigned dst_channels = dst_gray ? 1u : 3u;
  GCOL_Curve src_curves[3] = {{0}};
  GCOL_Curve dst_curves[3] = {{0}};
  GCOL_Result cr = src_cie
      ? GCOL_OK
      : endpoint_curves(src, src_channels, false, src_curves);
  if (cr == GCOL_OK) {
    cr = endpoint_curves(dst, dst_channels, true, dst_curves);
  }
  if (cr != GCOL_OK) {
    return cr;
  }
  if (!alloc) {
    alloc = gcol_allocator_default();
  }

  const int absolute = (intent == GCOL_INTENT_ABSOLUTE_COLORIMETRIC);
  double src_to_pcs[9];
  double src_white[3] = {1.0, 1.0, 1.0};
  GCOL_Result r = src_cie ? white_xyz(src->gamut.white, src_white) : GCOL_OK;
  if (r == GCOL_OK) {
    r = src_cie    ? build_xyz_to_pcs(src, absolute, src_to_pcs)
        : src_gray ? build_gray_to_pcs(src, absolute, src_to_pcs)
                   : build_rgb_to_pcs(src, absolute, src_to_pcs);
  }
  if (r != GCOL_OK) {
    return r;
  }
  double pcs_to_dst[9];
  if (dst_gray) {
    // The PCS luminance, as a fraction of the destination's white: Y, since
    // both the D50 PCS white and a stated white have Y = 1.
    memset(pcs_to_dst, 0, sizeof(pcs_to_dst));
    pcs_to_dst[1] = 1.0;
  }
  else {
    double dst_to_pcs[9];
    r = build_rgb_to_pcs(dst, absolute, dst_to_pcs);
    if (r != GCOL_OK) {
      return r;
    }
    if (!gcol_mat3_inv(dst_to_pcs, pcs_to_dst)) {
      return GCOL_ERR_UNSUPPORTED;
    }
  }

  GCOL_Transform * x =
      (GCOL_Transform *)alloc->calloc_fn(alloc->ctx, 1, sizeof(GCOL_Transform));
  if (!x) {
    return GCOL_ERR_OOM;
  }
  x->alloc = *alloc;
  copy_info(&x->src, src);
  copy_info(&x->dst, dst);
  x->kind = GCOL_XFORM_MATRIX;
  x->flags = flags;
  x->src_channels = (uint8_t)src_channels;
  x->dst_channels = (uint8_t)dst_channels;
  x->src_model = src_cie ? src_model : GCOL_PIXEL_RGB;
  memcpy(x->src_white, src_white, sizeof(x->src_white));
  x->lut = NULL;
  x->icc_profile = NULL;
  x->cmyk_polarity = GCOL_CMYK_POLARITY_UNKNOWN;
  x->abs_scale[0] = x->abs_scale[1] = x->abs_scale[2] = 1.0;
  memcpy(x->src_to_pcs, src_to_pcs, sizeof(x->src_to_pcs));
  memcpy(x->pcs_to_dst, pcs_to_dst, sizeof(x->pcs_to_dst));
  setup_bpc_matrix(x, src, dst, flags);
  setup_tone_map(x, src, dst, flags);
  x->absolute_ratio = 1.0;
  if (!x->tone_map_enabled &&
      src->sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE &&
      dst->sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE) {
    const double s = absolute_white(src, &src_curves[0]);
    const double d = absolute_white(dst, &dst_curves[0]);
    if (s > 0.0 && d > 0.0) {
      x->absolute_ratio = s / d;
    }
  }
  cr = src_cie
      ? GCOL_OK
      : hold_curves(alloc, src_curves, src_channels, false, x->src_curve);
  if (cr == GCOL_OK) {
    cr = hold_curves(alloc, dst_curves, dst_channels, true, x->dst_curve);
  }
  if (cr != GCOL_OK) {
    gcol_transform_free(x);
    return cr;
  }
  *out = x;
  return GCOL_OK;
}

/* The data color spaces whose samples a pixel layout can state.  YCbCr, HSV,
 * XYZ, the n-color spaces and the rest would be read as RGB. */
static bool data_space_ok(uint32_t space) {
  return space == GCOL_ICC_SIG_RGB || space == GCOL_ICC_SIG_GRAY ||
      space == GCOL_ICC_SIG_CMYK || space == GCOL_ICC_SIG_LAB;
}

GCOL_API GCOL_Result gcol_transform_create_icc(const GCOL_Allocator * alloc,
    const GCOL_ICC_Profile * src, const GCOL_Color_Info * dst,
    GCOL_Rendering_Intent intent, uint32_t flags,
    GCOL_CMYK_Polarity cmyk_polarity, GCOL_Transform ** out) {
  if (!out) {
    return GCOL_ERR_INVALID;
  }
  *out = NULL;
  if (!src || !dst || !arguments_ok(intent, flags, (int)cmyk_polarity)) {
    return GCOL_ERR_INVALID;
  }
  const gcol_icc_lut_t * lut = gcol_icc_a2b_for_intent(src, intent);
  if (!lut || !data_space_ok(src->data_space)) {
    return GCOL_ERR_UNSUPPORTED;
  }
  if (!dst->primaries_stated || !dst->white_stated ||
      dst->transfer == GCOL_TRANSFER_UNKNOWN) {
    return GCOL_ERR_INVALID;
  }
  GCOL_Curve dst_curves[3] = {{0}};
  GCOL_Result cr = endpoint_curves(dst, 3u, true, dst_curves);
  if (cr != GCOL_OK) {
    return cr;
  }
  if (src->data_space == GCOL_ICC_SIG_CMYK) {
    if (cmyk_polarity != GCOL_CMYK_POLARITY_INK &&
        cmyk_polarity != GCOL_CMYK_POLARITY_REFLECTION) {
      return GCOL_ERR_INVALID;
    }
  }
  if (!alloc) {
    alloc = gcol_allocator_default();
  }

  /* LUT PCS is always D50-relative; destination matrix adapts to D50. */
  double dst_to_pcs[9];
  GCOL_Result r = build_rgb_to_pcs(dst, 0, dst_to_pcs);
  if (r != GCOL_OK) {
    return r;
  }
  double pcs_to_dst[9];
  if (!gcol_mat3_inv(dst_to_pcs, pcs_to_dst)) {
    return GCOL_ERR_UNSUPPORTED;
  }

  GCOL_Transform * x =
      (GCOL_Transform *)alloc->calloc_fn(alloc->ctx, 1, sizeof(GCOL_Transform));
  if (!x) {
    return GCOL_ERR_OOM;
  }
  x->alloc = *alloc;
  gcol_color_info_default(&x->src);
  copy_info(&x->dst, dst);
  x->kind = GCOL_XFORM_ICC_LUT;
  x->flags = flags;
  x->lut = lut;
  x->icc_profile = src;
  x->src_channels = lut->input_chan;
  x->dst_channels = 3;
  x->src_model = src->data_space == GCOL_ICC_SIG_LAB ? GCOL_PIXEL_LAB
                                                     : GCOL_PIXEL_RGB;
  x->cmyk_polarity = cmyk_polarity;
  abs_scale_from_profile(src, intent, x->abs_scale);
  memset(x->src_to_pcs, 0, sizeof(x->src_to_pcs));
  memcpy(x->pcs_to_dst, pcs_to_dst, sizeof(x->pcs_to_dst));
  setup_bpc_icc_src(x, src, dst, intent, flags);
  setup_tone_map(x, NULL, dst, flags); /* device→PCS has no PQ Color_Info */
  x->absolute_ratio = 1.0;
  cr = hold_curves(alloc, dst_curves, 3u, true, x->dst_curve);
  if (cr != GCOL_OK) {
    gcol_transform_free(x);
    return cr;
  }
  *out = x;
  return GCOL_OK;
}

GCOL_API GCOL_Result gcol_transform_create_to_icc(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * src, const GCOL_ICC_Profile * dst,
    GCOL_Rendering_Intent intent, uint32_t flags,
    GCOL_CMYK_Polarity cmyk_polarity, GCOL_Transform ** out) {
  if (!out) {
    return GCOL_ERR_INVALID;
  }
  *out = NULL;
  if (!src || !dst || !arguments_ok(intent, flags, (int)cmyk_polarity)) {
    return GCOL_ERR_INVALID;
  }
  const gcol_icc_lut_t * lut = gcol_icc_b2a_for_intent(dst, intent);
  if (!lut || !data_space_ok(dst->data_space) ||
      dst->data_space == GCOL_ICC_SIG_LAB) {
    return GCOL_ERR_UNSUPPORTED;
  }
  if (!src->primaries_stated || !src->white_stated ||
      src->transfer == GCOL_TRANSFER_UNKNOWN) {
    return GCOL_ERR_INVALID;
  }
  GCOL_Curve src_curves[3] = {{0}};
  GCOL_Result cr = endpoint_curves(src, 3u, false, src_curves);
  if (cr != GCOL_OK) {
    return cr;
  }
  if (dst->data_space == GCOL_ICC_SIG_CMYK) {
    if (cmyk_polarity != GCOL_CMYK_POLARITY_INK &&
        cmyk_polarity != GCOL_CMYK_POLARITY_REFLECTION) {
      return GCOL_ERR_INVALID;
    }
  }
  if (!alloc) {
    alloc = gcol_allocator_default();
  }

  double src_to_pcs[9];
  GCOL_Result r = build_rgb_to_pcs(src, 0, src_to_pcs);
  if (r != GCOL_OK) {
    return r;
  }

  GCOL_Transform * x =
      (GCOL_Transform *)alloc->calloc_fn(alloc->ctx, 1, sizeof(GCOL_Transform));
  if (!x) {
    return GCOL_ERR_OOM;
  }
  x->alloc = *alloc;
  copy_info(&x->src, src);
  gcol_color_info_default(&x->dst);
  x->kind = GCOL_XFORM_ICC_B2A;
  x->flags = flags;
  x->lut = lut;
  x->icc_profile = dst;
  x->src_channels = 3;
  x->dst_channels = lut->output_chan;
  x->cmyk_polarity = cmyk_polarity;
  abs_scale_from_profile(dst, intent, x->abs_scale);
  memcpy(x->src_to_pcs, src_to_pcs, sizeof(x->src_to_pcs));
  memset(x->pcs_to_dst, 0, sizeof(x->pcs_to_dst));
  setup_bpc_icc_dst(x, src, dst, intent, flags);
  setup_tone_map(x, src, NULL, flags);
  x->absolute_ratio = 1.0;
  cr = hold_curves(alloc, src_curves, 3u, false, x->src_curve);
  if (cr != GCOL_OK) {
    gcol_transform_free(x);
    return cr;
  }
  *out = x;
  return GCOL_OK;
}

GCOL_API void gcol_transform_free(GCOL_Transform * xform) {
  if (!xform) {
    return;
  }
  const GCOL_Allocator a = xform->alloc;
  for (unsigned i = 0; i < 3u; i++) {
    gcol_xform_curve_t * held[2] = {&xform->src_curve[i], &xform->dst_curve[i]};
    for (unsigned s = 0; s < 2u; s++) {
      if (held[s]->table) {
        a.free_fn(a.ctx, held[s]->table);
      }
      if (held[s]->envelope) {
        a.free_fn(a.ctx, held[s]->envelope);
      }
    }
  }
  a.free_fn(a.ctx, xform);
}

GCOL_API GCOL_Result gcol_transform_apply(const GCOL_Transform * xform,
    const GCOL_Sample_Layout * src_layout, const void * src,
    const GCOL_Sample_Layout * dst_layout, void * dst, size_t pixel_count) {
  if (!xform || !src_layout || !dst_layout) {
    return GCOL_ERR_INVALID;
  }
  if (!layout_ok_src(src_layout, xform) || !layout_ok_dst(dst_layout, xform)) {
    return GCOL_ERR_INVALID;
  }
  if (pixel_count && (!src || !dst)) {
    return GCOL_ERR_INVALID;
  }

  const size_t src_stride = sample_stride(src_layout);
  const size_t dst_stride = sample_stride(dst_layout);
  const unsigned char * sp = (const unsigned char *)src;
  unsigned char * dp = (unsigned char *)dst;
  // An integer can only hold [0, 1], so eight-bit output is always clipped;
  // float output keeps whatever the coordinates come to - brighter than
  // white, outside the gamut - unless the caller asks for CLIP.  That is
  // littleCMS's convention for float transforms, and what keeps a transform
  // a change of coordinates rather than a tone map.
  const int clip = (xform->flags & GCOL_TRANSFORM_CLIP) != 0 ||
      dst_layout->type == GCOL_SAMPLE_UINT8;

  for (size_t i = 0; i < pixel_count; i++) {
    double ch[4] = {0, 0, 0, 0};
    double alpha = 1.0;
    const unsigned nsrc = xform->src_channels;
    read_channels(src_layout, sp + i * src_stride, ch, nsrc, &alpha);

    if (xform->kind == GCOL_XFORM_ICC_B2A) {
      double lin[3];
      lin[0] = decode_to_relative(xform, 0u, ch[0]);
      lin[1] = decode_to_relative(xform, 1u, ch[1]);
      lin[2] = decode_to_relative(xform, 2u, ch[2]);
      double xyz[3];
      gcol_mat3_vec(xform->src_to_pcs, lin, xyz);
      apply_tone_map(xform, xyz);
      apply_bpc(xform, xyz);
      /* Absolute: undo media→D50 mapping before the relative B2A table. */
      xyz[0] /= xform->abs_scale[0];
      xyz[1] /= xform->abs_scale[1];
      xyz[2] /= xform->abs_scale[2];
      double device[4] = {0, 0, 0, 0};
      GCOL_Result lr = gcol_icc_lut_apply_b2a(xform->lut, xyz,
          (xform->flags & GCOL_TRANSFORM_TETRAHEDRAL) != 0u, device);
      if (lr != GCOL_OK) {
        return lr;
      }
      if (dst_layout->model == GCOL_PIXEL_CMYK &&
          xform->cmyk_polarity == GCOL_CMYK_POLARITY_INK) {
        for (unsigned c = 0; c < xform->dst_channels; c++) {
          device[c] = 1.0 - device[c];
        }
      }
      if (clip) {
        for (unsigned c = 0; c < xform->dst_channels; c++) {
          device[c] = clamp01(device[c]);
        }
      }
      write_channels(
          dst_layout, dp + i * dst_stride, device, xform->dst_channels, alpha);
      continue;
    }

    double lin_dst[3];
    double enc_dst[3] = {0.0, 0.0, 0.0};
    if (xform->kind == GCOL_XFORM_ICC_LUT) {
      double device[4];
      if (xform->src_model == GCOL_PIXEL_LAB) {
        gcol_icc_lut_encode_lab(xform->lut, ch, device);
      }
      else {
        for (unsigned c = 0; c < nsrc; c++) {
          double v = clamp01(ch[c]);
          if (src_layout->model == GCOL_PIXEL_CMYK &&
              xform->cmyk_polarity == GCOL_CMYK_POLARITY_INK) {
            v = 1.0 - v;
          }
          device[c] = v;
        }
      }
      double xyz[3];
      GCOL_Result lr = gcol_icc_lut_apply(xform->lut, device,
          (xform->flags & GCOL_TRANSFORM_TETRAHEDRAL) != 0u, xyz);
      if (lr != GCOL_OK) {
        return lr;
      }
      /* Absolute: re-apply media white after the relative A2B table. */
      xyz[0] *= xform->abs_scale[0];
      xyz[1] *= xform->abs_scale[1];
      xyz[2] *= xform->abs_scale[2];
      apply_bpc(xform, xyz);
      apply_tone_map(xform, xyz);
      gcol_mat3_vec(xform->pcs_to_dst, xyz, lin_dst);
    } else {
      double lin[3] = {0.0, 0.0, 0.0};
      if (xform->src_model == GCOL_PIXEL_LAB) {
        lab_to_xyz(xform->src_white, ch, lin);
      }
      else if (xform->src_model == GCOL_PIXEL_XYZ) {
        memcpy(lin, ch, sizeof(lin));
      }
      else {
        for (unsigned c = 0; c < nsrc; c++) {
          lin[c] = decode_to_relative(xform, c, ch[c]);
        }
      }
      double xyz[3];
      gcol_mat3_vec(xform->src_to_pcs, lin, xyz);
      for (unsigned c = 0; c < 3u; c++) {
        xyz[c] *= xform->absolute_ratio;
      }
      apply_bpc(xform, xyz);
      apply_tone_map(xform, xyz);
      gcol_mat3_vec(xform->pcs_to_dst, xyz, lin_dst);
    }

    if (clip) {
      lin_dst[0] = clamp01(lin_dst[0]);
      lin_dst[1] = clamp01(lin_dst[1]);
      lin_dst[2] = clamp01(lin_dst[2]);
    }
    for (unsigned c = 0; c < xform->dst_channels; c++) {
      enc_dst[c] = encode_from_relative(xform, c, lin_dst[c]);
      if (clip) {
        enc_dst[c] = clamp01(enc_dst[c]);
      }
    }
    write_channels(
        dst_layout, dp + i * dst_stride, enc_dst, xform->dst_channels, alpha);
  }
  return GCOL_OK;
}
