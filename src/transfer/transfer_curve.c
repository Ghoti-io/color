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
 * Transfer encode/decode for every GCOL_Transfer the description can name.
 *
 * sRGB uses the piecewise IEC 61966-2.1 form (not a pure 2.2 power). PQ is
 * ST 2084; HLG is BT.2100's OETF/inverse. Parametric uses the type-4 form
 * stored in transfer_params.  The logarithmic and BT.1361 curves are H.273
 * Table 3's.  Sampled tables follow ICC.1's curveType and its Annex F.1
 * inversion rules.
 */

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/math.h>

#include "transfer_internal.h"

#include <float.h>
#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>
#include <math.h>

/* Not isfinite: the Windows headers' macro converts its argument to float on one path, which -Wfloat-conversion refuses. */
#define gcol_finite(x) (gmath_fabs((double) (x)) <= DBL_MAX)

/* ST 2084 constants. */
static const double gcol_pq_m1 = 2610.0 / 16384.0;
static const double gcol_pq_m2 = 2523.0 / 4096.0 * 128.0;
static const double gcol_pq_c1 = 3424.0 / 4096.0;
static const double gcol_pq_c2 = 2413.0 / 4096.0 * 32.0;
static const double gcol_pq_c3 = 2392.0 / 4096.0 * 32.0;

/* HLG constants (BT.2100). */
static const double gcol_hlg_a = 0.17883277;
static const double gcol_hlg_b = 0.28466892; /* 1 - 4*a */
static const double gcol_hlg_c = 0.55991073; /* 0.5 - a*ln(4*a) */

static double clamp01(double x) {
  if (!(x > 0.0)) {
    return 0.0; /* NaN too: what follows converts to an integer. */
  }
  if (x > 1.0) {
    return 1.0;
  }
  return x;
}

static double srgb_decode(double e) {
  if (e <= 0.04045) {
    return e / 12.92;
  }
  return gmath_pow((e + 0.055) / 1.055, 2.4);
}

static double srgb_encode(double L) {
  if (L <= 0.0031308) {
    return L * 12.92;
  }
  return 1.055 * gmath_pow(L, 1.0 / 2.4) - 0.055;
}

static double pq_decode(double e) {
  /* EOTF: encoded in [0,1] → normalised linear [0,1] of 10000 cd/m^2. */
  e = clamp01(e);
  const double ep = gmath_pow(e, 1.0 / gcol_pq_m2);
  const double num = gmath_fmax(ep - gcol_pq_c1, 0.0);
  const double den = gcol_pq_c2 - gcol_pq_c3 * ep;
  if (!(den > 0.0)) {
    return 0.0;
  }
  return gmath_pow(num / den, 1.0 / gcol_pq_m1);
}

static double pq_encode(double L) {
  L = clamp01(L);
  const double Lm = gmath_pow(L, gcol_pq_m1);
  const double num = gcol_pq_c1 + gcol_pq_c2 * Lm;
  const double den = 1.0 + gcol_pq_c3 * Lm;
  return gmath_pow(num / den, gcol_pq_m2);
}

static double hlg_decode(double e) {
  /* Inverse OETF (scene-referred). */
  e = clamp01(e);
  if (e <= 0.5) {
    return (e * e) / 3.0;
  }
  return (gmath_exp((e - gcol_hlg_c) / gcol_hlg_a) + gcol_hlg_b) / 12.0;
}

static double hlg_encode(double L) {
  L = gmath_fmax(L, 0.0);
  if (L <= 1.0 / 12.0) {
    return gmath_sqrt(3.0 * L);
  }
  return gcol_hlg_a * gmath_log(12.0 * L - gcol_hlg_b) + gcol_hlg_c;
}

static double parametric_decode(const double p[GCOL_TRANSFER_PARAM_COUNT],
    double X) {
  /* Type 4: Y = (aX+b)^g + e for X >= d; Y = cX + f below. */
  const double g = p[0], a = p[1], b = p[2], c = p[3], d = p[4], e = p[5],
               f = p[6];
  if (X >= d) {
    double v = a * X + b;
    if (v < 0.0 && g != gmath_floor(g)) {
      v = 0.0;
    }
    return gmath_pow(v, g) + e;
  }
  return c * X + f;
}

/** A curve that is constant below d > 0: nothing to reflect about zero. */
static bool parametric_flat_start(
    const double p[GCOL_TRANSFER_PARAM_COUNT]) {
  return p[3] == 0.0 && p[4] > 0.0;
}

/* The inverse of the type-4 form as written.  Y below the power segment's
 * start is on the linear segment; a flat one gives its highest X (ICC.1
 * F.1 a). */
static double parametric_invert(const double p[GCOL_TRANSFER_PARAM_COUNT],
    double Y) {
  const double g = p[0], a = p[1], b = p[2], c = p[3], d = p[4], e = p[5],
               f = p[6];
  if (!(a > 0.0) || !(g > 0.0)) {
    return Y;
  }
  const double yd = parametric_decode(p, d);
  if (Y >= yd) {
    const double v = Y - e;
    return (gmath_pow(v > 0.0 ? v : 0.0, 1.0 / g) - b) / a;
  }
  if (c == 0.0) {
    return d;
  }
  const double x = (Y - f) / c;
  return x < d ? x : d;
}

/* The linear value of table entry i. */
static double table_at(const uint16_t * s, size_t i) {
  return (double)s[i] / 65535.0;
}

static double table_decode(const uint16_t * s, size_t n, double e) {
  const double pos = clamp01(e) * (double)(n - 1u);
  const size_t i = (size_t)pos;
  if (i >= n - 1u) {
    return table_at(s, n - 1u);
  }
  const double t = pos - (double)i;
  return table_at(s, i) + t * (table_at(s, i + 1u) - table_at(s, i));
}

bool gcol_table_falls(const uint16_t * samples, size_t n) {
  return samples[n - 1u] < samples[0];
}

void gcol_table_envelope(const uint16_t * samples, size_t n, uint16_t * out) {
  const bool falls = gcol_table_falls(samples, n);
  uint16_t high = 0u;
  for (size_t i = 0; i < n; i++) {
    const uint16_t v = falls ? (uint16_t)(65535u - samples[i]) : samples[i];
    if (v > high) {
      high = v;
    }
    out[i] = high;
  }
}

double gcol_table_invert_envelope(
    const uint16_t * envelope, size_t n, bool falls, double linear) {
  double target = clamp01(linear) * 65535.0;
  if (falls) {
    target = 65535.0 - target;
  }
  if (target >= (double)envelope[n - 1u]) {
    /* The top: the lowest x of a flat end. */
    size_t lo = 0, hi = n - 1u;
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2u;
      if (envelope[mid] >= envelope[n - 1u]) {
        hi = mid;
      }
      else {
        lo = mid + 1u;
      }
    }
    return (double)lo / (double)(n - 1u);
  }
  if (target < (double)envelope[0]) {
    target = (double)envelope[0]; /* The nearest value in range. */
  }
  /* The last entry at or below the target: the highest x of a flat. */
  size_t lo = 0, hi = n - 1u;
  while (hi - lo > 1u) {
    const size_t mid = lo + (hi - lo) / 2u;
    if ((double)envelope[mid] <= target) {
      lo = mid;
    }
    else {
      hi = mid;
    }
  }
  const double a = (double)envelope[lo];
  const double b = (double)envelope[hi];
  const double t = b > a ? (target - a) / (b - a) : 0.0;
  return ((double)lo + t) / (double)(n - 1u);
}

/* The same answer as gcol_table_invert_envelope() without a stored envelope,
 * in one pass. */
static double table_invert(const uint16_t * s, size_t n, double linear) {
  const bool falls = gcol_table_falls(s, n);
  double target = clamp01(linear) * 65535.0;
  if (falls) {
    target = 65535.0 - target;
  }
  const double first = (double)(falls ? 65535u - s[0] : s[0]);
  if (target < first) {
    target = first;
  }
  double high = first, below = first, above = first;
  size_t at = 0, top = 0;
  bool have_above = false;
  for (size_t i = 0; i < n; i++) {
    const double v = (double)(falls ? 65535u - s[i] : s[i]);
    if (v > high) {
      high = v;
      top = i;
    }
    if (high <= target) {
      at = i;
      below = high;
    }
    else if (!have_above) {
      above = high;
      have_above = true;
    }
  }
  if (target >= high) {
    return (double)top / (double)(n - 1u);
  }
  const double t = above > below ? (target - below) / (above - below) : 0.0;
  return ((double)at + t) / (double)(n - 1u);
}

/* BT.1886 Annex 1 normalised to white: L/Lw = max(A V + B, 0)^2.4, with
 * B = (Lb/Lw)^(1/2.4) and A = 1 - B. */
static double bt1886_decode(double e, double black_level) {
  const double B =
      black_level > 0.0 ? gmath_pow(black_level, 1.0 / 2.4) : 0.0;
  const double v = (1.0 - B) * e + B;
  return v > 0.0 ? gmath_pow(v, 2.4) : 0.0;
}

static double bt1886_encode(double L, double black_level) {
  const double B =
      black_level > 0.0 ? gmath_pow(black_level, 1.0 / 2.4) : 0.0;
  const double v = L > 0.0 ? gmath_pow(L, 1.0 / 2.4) : 0.0;
  return (v - B) / (1.0 - B);
}

/* H.273 Table 3, values 9 and 10: V = 1 + log10(L) / decades above the floor
 * 10^-decades, and 0 below it.  V = 0 stands for every L under the floor and
 * decodes as black. */
static double log_decode(double e, double decades) {
  e = clamp01(e);
  return e > 0.0 ? gmath_pow(10.0, (e - 1.0) * decades) : 0.0;
}

static double log_encode(double L, double decades) {
  L = clamp01(L);
  if (!(L >= gmath_pow(10.0, -decades))) {
    return 0.0;
  }
  return 1.0 + gmath_log10(L) / decades;
}

/* BT.1361 extended colour gamut (H.273 Table 3, value 12): BT.709's curve
 * above zero and, below -beta/4, a quarter-scale mirror of it.  Gamma = beta/4
 * is where the lower segment meets the linear one. */
static const double gcol_1361_alpha = 1.099296826809442;
static const double gcol_1361_beta = 0.018053968510807;

static double bt1361_decode(double e) {
  const double a = gcol_1361_alpha;
  if (e >= 4.5 * gcol_1361_beta) {
    return gmath_pow((e + a - 1.0) / a, 1.0 / 0.45);
  }
  if (e >= -4.5 * gcol_1361_beta / 4.0) {
    return e / 4.5;
  }
  return -gmath_pow((-4.0 * e + a - 1.0) / a, 1.0 / 0.45) / 4.0;
}

static double bt1361_encode(double L) {
  const double a = gcol_1361_alpha;
  if (L >= gcol_1361_beta) {
    return a * gmath_pow(L, 0.45) - (a - 1.0);
  }
  if (L >= -gcol_1361_beta / 4.0) {
    return 4.5 * L;
  }
  return -(a * gmath_pow(-4.0 * L, 0.45) - (a - 1.0)) / 4.0;
}

bool gcol_curve_is_valid(const GCOL_Curve * c) {
  switch (c->transfer) {
  case GCOL_TRANSFER_LINEAR:
  case GCOL_TRANSFER_SRGB:
  case GCOL_TRANSFER_PQ:
  case GCOL_TRANSFER_HLG:
  case GCOL_TRANSFER_LOG100:
  case GCOL_TRANSFER_LOG316:
  case GCOL_TRANSFER_BT1361:
    return true;
  case GCOL_TRANSFER_GAMMA:
    return c->gamma_value > 0.0 && gcol_finite(c->gamma_value);
  case GCOL_TRANSFER_BT1886:
    return c->black_level >= 0.0 && c->black_level < 1.0;
  case GCOL_TRANSFER_PARAMETRIC:
    for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      if (!gcol_finite(c->transfer_params[i])) {
        return false;
      }
    }
    return c->transfer_params[0] > 0.0;
  case GCOL_TRANSFER_SAMPLED:
    return c->samples != NULL && c->sample_count >= 2u;
  default:
    return false;
  }
}

bool gcol_curve_is_invertible(const GCOL_Curve * c) {
  if (c->transfer == GCOL_TRANSFER_PARAMETRIC) {
    return c->transfer_params[1] > 0.0 && c->transfer_params[3] >= 0.0;
  }
  if (c->transfer == GCOL_TRANSFER_SAMPLED) {
    for (size_t i = 1; i < c->sample_count; i++) {
      if (c->samples[i] != c->samples[0]) {
        return true;
      }
    }
    return false;
  }
  return true;
}

bool gcol_curve_equal(const GCOL_Curve * a, const GCOL_Curve * b) {
  if (a->transfer != b->transfer) {
    return false;
  }
  switch (a->transfer) {
  case GCOL_TRANSFER_GAMMA:
    return a->gamma_value == b->gamma_value;
  case GCOL_TRANSFER_BT1886:
    return a->black_level == b->black_level;
  case GCOL_TRANSFER_PARAMETRIC:
    for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      if (a->transfer_params[i] != b->transfer_params[i]) {
        return false;
      }
    }
    return true;
  case GCOL_TRANSFER_SAMPLED:
    if (a->sample_count != b->sample_count) {
      return false;
    }
    for (size_t i = 0; i < a->sample_count; i++) {
      if (a->samples[i] != b->samples[i]) {
        return false;
      }
    }
    return true;
  default:
    return true;
  }
}

double gcol_curve_eval_decode(
    const GCOL_Curve * c, double e, bool unmirrored) {
  switch (c->transfer) {
  case GCOL_TRANSFER_SRGB:
    if (e < 0.0 && !unmirrored) {
      return -srgb_decode(-e);
    }
    return srgb_decode(e);
  case GCOL_TRANSFER_GAMMA:
    if (e < 0.0) {
      return unmirrored ? 0.0 : -gmath_pow(-e, c->gamma_value);
    }
    return gmath_pow(e, c->gamma_value);
  case GCOL_TRANSFER_PARAMETRIC:
    if (e < 0.0 && !unmirrored &&
        !parametric_flat_start(c->transfer_params)) {
      return 2.0 * parametric_decode(c->transfer_params, 0.0) -
          parametric_decode(c->transfer_params, -e);
    }
    return parametric_decode(c->transfer_params, e);
  case GCOL_TRANSFER_BT1886:
    return bt1886_decode(e, c->black_level);
  case GCOL_TRANSFER_PQ:
    return pq_decode(e);
  case GCOL_TRANSFER_HLG:
    return hlg_decode(e);
  case GCOL_TRANSFER_LOG100:
    return log_decode(e, 2.0);
  case GCOL_TRANSFER_LOG316:
    return log_decode(e, 2.5);
  case GCOL_TRANSFER_BT1361:
    return bt1361_decode(e);
  case GCOL_TRANSFER_SAMPLED:
    return table_decode(c->samples, c->sample_count, e);
  default:
    return e;
  }
}

double gcol_curve_eval_encode(
    const GCOL_Curve * c, double L, bool unmirrored) {
  switch (c->transfer) {
  case GCOL_TRANSFER_SRGB:
    if (L < 0.0 && !unmirrored) {
      return -srgb_encode(-L);
    }
    return srgb_encode(L);
  case GCOL_TRANSFER_GAMMA:
    if (L < 0.0) {
      return unmirrored ? 0.0 : -gmath_pow(-L, 1.0 / c->gamma_value);
    }
    return gmath_pow(L, 1.0 / c->gamma_value);
  case GCOL_TRANSFER_PARAMETRIC: {
    if (!unmirrored && !parametric_flat_start(c->transfer_params)) {
      const double zero = parametric_decode(c->transfer_params, 0.0);
      if (L < zero) {
        return -parametric_invert(c->transfer_params, 2.0 * zero - L);
      }
    }
    return parametric_invert(c->transfer_params, L);
  }
  case GCOL_TRANSFER_BT1886:
    return bt1886_encode(L, c->black_level);
  case GCOL_TRANSFER_PQ:
    return pq_encode(L);
  case GCOL_TRANSFER_HLG:
    return hlg_encode(L);
  case GCOL_TRANSFER_LOG100:
    return log_encode(L, 2.0);
  case GCOL_TRANSFER_LOG316:
    return log_encode(L, 2.5);
  case GCOL_TRANSFER_BT1361:
    return bt1361_encode(L);
  case GCOL_TRANSFER_SAMPLED:
    return table_invert(c->samples, c->sample_count, L);
  default:
    return L;
  }
}

GCOL_API GCOL_Result gcol_color_info_curve(
    const GCOL_Color_Info * info, unsigned channel, GCOL_Curve * out) {
  if (!info || !out || channel > 2u) {
    return GCOL_ERR_INVALID;
  }
  GCOL_Curve c = {0};
  if (info->transfer == GCOL_TRANSFER_PER_CHANNEL) {
    c = info->channel_curves[channel];
  }
  else {
    c.transfer = info->transfer;
    c.gamma_value = info->gamma_value;
    for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
      c.transfer_params[i] = info->transfer_params[i];
    }
    c.samples = info->transfer_samples;
    c.sample_count = info->transfer_sample_count;
    if (info->transfer == GCOL_TRANSFER_BT1886 &&
        info->black_luminance > 0.0 &&
        info->white_luminance > info->black_luminance) {
      c.black_level = info->black_luminance / info->white_luminance;
    }
  }
  if (c.transfer == GCOL_TRANSFER_UNKNOWN) {
    return GCOL_ERR_UNSUPPORTED;
  }
  if (!gcol_curve_is_valid(&c)) {
    return GCOL_ERR_INVALID;
  }
  *out = c;
  return GCOL_OK;
}

GCOL_API double gcol_curve_decode(const GCOL_Curve * curve, double encoded) {
  if (!curve || !gcol_curve_is_valid(curve)) {
    return encoded;
  }
  return gcol_curve_eval_decode(curve, encoded, false);
}

GCOL_API double gcol_curve_encode(const GCOL_Curve * curve, double linear) {
  if (!curve || !gcol_curve_is_valid(curve)) {
    return linear;
  }
  return gcol_curve_eval_encode(curve, linear, false);
}

GCOL_API double gcol_transfer_decode_channel(
    const GCOL_Color_Info * info, unsigned channel, double encoded) {
  if (!info) {
    return encoded;
  }
  if (channel > 2u) {
    return (double)NAN;
  }
  GCOL_Curve c;
  if (gcol_color_info_curve(info, channel, &c) != GCOL_OK) {
    return encoded;
  }
  return gcol_curve_eval_decode(&c, encoded, false);
}

GCOL_API double gcol_transfer_encode_channel(
    const GCOL_Color_Info * info, unsigned channel, double linear) {
  if (!info) {
    return linear;
  }
  if (channel > 2u) {
    return (double)NAN;
  }
  GCOL_Curve c;
  if (gcol_color_info_curve(info, channel, &c) != GCOL_OK) {
    return linear;
  }
  return gcol_curve_eval_encode(&c, linear, false);
}

GCOL_API double gcol_transfer_decode(
    const GCOL_Color_Info * info, double encoded) {
  if (info && info->transfer == GCOL_TRANSFER_PER_CHANNEL) {
    return (double)NAN;
  }
  return gcol_transfer_decode_channel(info, 0u, encoded);
}

GCOL_API double gcol_transfer_encode(
    const GCOL_Color_Info * info, double linear) {
  if (info && info->transfer == GCOL_TRANSFER_PER_CHANNEL) {
    return (double)NAN;
  }
  return gcol_transfer_encode_channel(info, 0u, linear);
}
