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
 * Shared ICC helpers: byte readers, limits, tone curves.
 */

#include "icc_internal.h"

#include <ghoti.io/color/math.h>

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>
#include <math.h>
#include <string.h>

uint32_t gcol_icc_read_u32(const unsigned char * p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

uint16_t gcol_icc_read_u16(const unsigned char * p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

int32_t gcol_icc_read_s32(const unsigned char * p) {
  return (int32_t)gcol_icc_read_u32(p);
}

double gcol_icc_read_s15f16(const unsigned char * p) {
  return (double)gcol_icc_read_s32(p) / 65536.0;
}

void gcol_icc_limits_resolve(const GCOL_Limits * in, GCOL_Limits * out) {
  gcol_limits_default(out);
  if (!in) {
    return;
  }
  if (in->tag_count) {
    out->tag_count = in->tag_count;
  }
  if (in->curve_samples) {
    out->curve_samples = in->curve_samples;
  }
  if (in->profile_bytes) {
    out->profile_bytes = in->profile_bytes;
  }
  if (in->lut_grid) {
    out->lut_grid = in->lut_grid;
  }
}

void gcol_icc_curve_clear(gcol_icc_curve_t * c, const GCOL_Allocator * alloc) {
  if (!c) {
    return;
  }
  if (c->samples) {
    alloc->free_fn(alloc->ctx, c->samples);
    c->samples = NULL;
  }
  c->sample_count = 0;
  c->kind = GCOL_ICC_CURVE_IDENTITY;
  c->gamma = 1.0;
  c->para_function = 0;
  c->para_count = 0;
  memset(c->para, 0, sizeof(c->para));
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

/* pow() of a negative base with a fractional exponent is NaN, and a file's
 * parameters can put one there.  Such a base reads as 0. */
static double power(double base, double g) {
  if (base < 0.0 && g != gmath_floor(g)) {
    base = 0.0;
  }
  return gmath_pow(base, g);
}

GCOL_Result gcol_icc_curve_decode(
    const gcol_icc_curve_t * c, double encoded, double * linear) {
  if (!c || !linear) {
    return GCOL_ERR_INVALID;
  }
  encoded = clamp01(encoded);
  switch (c->kind) {
  case GCOL_ICC_CURVE_IDENTITY:
    *linear = encoded;
    return GCOL_OK;
  case GCOL_ICC_CURVE_GAMMA:
    if (!(c->gamma > 0.0)) {
      return GCOL_ERR_CORRUPT;
    }
    *linear = gmath_pow(encoded, c->gamma);
    return GCOL_OK;
  case GCOL_ICC_CURVE_SAMPLED: {
    if (!c->samples || c->sample_count < 2) {
      return GCOL_ERR_CORRUPT;
    }
    double pos = encoded * (double)(c->sample_count - 1u);
    size_t i = (size_t)pos;
    if (i >= c->sample_count - 1u) {
      *linear = (double)c->samples[c->sample_count - 1u] / 65535.0;
      return GCOL_OK;
    }
    double t = pos - (double)i;
    double a = (double)c->samples[i] / 65535.0;
    double b = (double)c->samples[i + 1u] / 65535.0;
    *linear = a + t * (b - a);
    return GCOL_OK;
  }
  case GCOL_ICC_CURVE_PARAMETRIC: {
    /* ICC.1:2010 §10.15. Params: g,a,b,c,d,e,f depending on function. */
    const double * p = c->para;
    const double X = encoded;
    double Y = 0.0;
    switch (c->para_function) {
    case 0:
      Y = gmath_pow(X, p[0]);
      break;
    case 1:
      Y = (X >= -p[2] / p[1]) ? power(p[1] * X + p[2], p[0]) : 0.0;
      break;
    case 2:
      Y = (X >= -p[2] / p[1]) ? power(p[1] * X + p[2], p[0]) + p[3] : p[3];
      break;
    case 3:
      Y = (X >= p[4]) ? power(p[1] * X + p[2], p[0]) : p[3] * X;
      break;
    case 4:
      Y = (X >= p[4]) ? power(p[1] * X + p[2], p[0]) + p[5]
                      : p[3] * X + p[6];
      break;
    default:
      return GCOL_ERR_CORRUPT;
    }
    *linear = clamp01(Y);
    return GCOL_OK;
  }
  }
  return GCOL_ERR_INTERNAL;
}

/* How far @p c strays from the IEC 61966-2.1 decode curve, over a fine grid
 * and every node of a table. */
static double distance_from_srgb(const GCOL_Curve * c) {
  GCOL_Curve srgb = {0};
  srgb.transfer = GCOL_TRANSFER_SRGB;
  const size_t grids[2] = {4096u,
      c->transfer == GCOL_TRANSFER_SAMPLED ? c->sample_count : 2u};
  double worst = 0.0;
  for (int g = 0; g < 2; g++) {
    for (size_t i = 0; i < grids[g]; i++) {
      const double x = (double)i / (double)(grids[g] - 1u);
      const double d = gmath_fabs(
          gcol_curve_decode(c, x) - gcol_curve_decode(&srgb, x));
      if (d > worst) {
        worst = d;
      }
    }
  }
  return worst;
}

GCOL_Result gcol_icc_curve_describe(
    const gcol_icc_curve_t * c, GCOL_Curve * out) {
  if (!c || !out) {
    return GCOL_ERR_INVALID;
  }
  memset(out, 0, sizeof(*out));
  switch (c->kind) {
  case GCOL_ICC_CURVE_IDENTITY:
    out->transfer = GCOL_TRANSFER_LINEAR;
    out->gamma_value = 1.0;
    return GCOL_OK;
  case GCOL_ICC_CURVE_GAMMA:
    out->transfer = c->gamma == 1.0 ? GCOL_TRANSFER_LINEAR
                                    : GCOL_TRANSFER_GAMMA;
    out->gamma_value = c->gamma;
    return GCOL_OK;
  case GCOL_ICC_CURVE_SAMPLED:
    if (!c->samples || c->sample_count < 2u) {
      return GCOL_ERR_CORRUPT;
    }
    out->transfer = GCOL_TRANSFER_SAMPLED;
    out->samples = c->samples;
    out->sample_count = c->sample_count;
    /* Rounding and interpolation of a table of sRGB stay within 2.5 codes. */
    if (distance_from_srgb(out) <= 2.5 / 65535.0) {
      memset(out, 0, sizeof(*out));
      out->transfer = GCOL_TRANSFER_SRGB;
    }
    return GCOL_OK;
  case GCOL_ICC_CURVE_PARAMETRIC: {
    /* Functions 0..4 (ICC.1 10.18) in the terms of the fullest, type 4:
     * {g, a, b, c, d, e, f}. */
    const double * p = c->para;
    double * t = out->transfer_params;
    if (!(p[0] > 0.0)) {
      return GCOL_ERR_CORRUPT;
    }
    if (c->para_function == 0u) {
      out->transfer = p[0] == 1.0 ? GCOL_TRANSFER_LINEAR : GCOL_TRANSFER_GAMMA;
      out->gamma_value = p[0];
      return GCOL_OK;
    }
    out->transfer = GCOL_TRANSFER_PARAMETRIC;
    t[0] = p[0];
    t[1] = p[1];
    t[2] = p[2];
    switch (c->para_function) {
    case 1: /* (aX+b)^g for X >= -b/a, else 0 */
    case 2: /* (aX+b)^g + c for X >= -b/a, else c */
      t[4] = p[1] != 0.0 ? -p[2] / p[1] : 0.0;
      if (c->para_function == 2u) {
        t[5] = p[3];
        t[6] = p[3];
      }
      break;
    case 3: /* (aX+b)^g for X >= d, else cX */
      t[3] = p[3];
      t[4] = p[4];
      break;
    case 4:
      for (int i = 3; i < 7; i++) {
        t[i] = p[i];
      }
      break;
    default:
      return GCOL_ERR_CORRUPT;
    }
    if (distance_from_srgb(out) <= 1e-4) {
      memset(out, 0, sizeof(*out));
      out->transfer = GCOL_TRANSFER_SRGB;
    }
    return GCOL_OK;
  }
  }
  return GCOL_ERR_INTERNAL;
}
