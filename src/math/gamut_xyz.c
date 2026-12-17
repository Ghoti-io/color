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
 * Build RGB↔XYZ matrices from a stated gamut.
 *
 * Columns are the primaries' XYZ, scaled so that RGB=(1,1,1) lands on the
 * white point.
 */

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/math.h>

#include "matrix_internal.h"

#include <float.h>
#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>
#include <math.h>

/* Not isfinite: the Windows headers' macro converts its argument to float on one path, which -Wfloat-conversion refuses. */
#define gcol_finite(x) (gmath_fabs((double) (x)) <= DBL_MAX)

/* Any finite point of the chromaticity plane can be a primary: a negative y,
 * as ACES AP0's blue has, or y == 0, as CIE X and Z have. */
static int chroma_finite(const GCOL_Chromaticity * c) {
  return gcol_finite(c->x) && gcol_finite(c->y);
}

/* Twice the signed area of the triangle abc in the xy plane. */
static double area2(const GCOL_Chromaticity * a, const GCOL_Chromaticity * b,
    const GCOL_Chromaticity * c) {
  return (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
}

/* The matrix is singular exactly when the three primaries are collinear, or
 * the white lies on a line through two of them (that third primary's scale is
 * then zero).  Asked of the chromaticities, where the tolerance does not
 * depend on how large a small y makes the XYZ; 1e-9 is far below what any
 * format can state and far above rounding. */
static int gamut_spans(const GCOL_Gamut * g) {
  const double least = 1e-9;
  return gmath_fabs(area2(&g->red, &g->green, &g->blue)) > least &&
      gmath_fabs(area2(&g->white, &g->green, &g->blue)) > least &&
      gmath_fabs(area2(&g->red, &g->white, &g->blue)) > least &&
      gmath_fabs(area2(&g->red, &g->green, &g->white)) > least;
}

GCOL_API GCOL_Result gcol_gamut_to_xyz(const GCOL_Gamut * g, double m[9]) {
  if (!g || !m) {
    return GCOL_ERR_INVALID;
  }
  /* The white is scaled to Y = 1, so its y alone cannot be 0. */
  if (!chroma_finite(&g->white) || g->white.y == 0.0 ||
      !chroma_finite(&g->red) || !chroma_finite(&g->green) ||
      !chroma_finite(&g->blue)) {
    return GCOL_ERR_INVALID;
  }
  if (!gamut_spans(g)) {
    return GCOL_ERR_UNSUPPORTED;
  }

  double r[3], gr[3], b[3], w[3];
  /* A column may be any multiple of the primary's XYZ, since the white fixes
   * the scale: Y = 1 where every primary has a Y, and the chromaticity
   * coordinates themselves where one has none. */
  if (g->red.y != 0.0 && g->green.y != 0.0 && g->blue.y != 0.0) {
    gcol_xy_to_xyz(g->red.x, g->red.y, r);
    gcol_xy_to_xyz(g->green.x, g->green.y, gr);
    gcol_xy_to_xyz(g->blue.x, g->blue.y, b);
  }
  else {
    const GCOL_Chromaticity * p[3] = {&g->red, &g->green, &g->blue};
    double * column[3] = {r, gr, b};
    for (int i = 0; i < 3; i++) {
      column[i][0] = p[i]->x;
      column[i][1] = p[i]->y;
      column[i][2] = 1.0 - p[i]->x - p[i]->y;
    }
  }
  gcol_xy_to_xyz(g->white.x, g->white.y, w);

  /* Columns are the unscaled primaries. */
  double prim[9] = {r[0], gr[0], b[0], r[1], gr[1], b[1], r[2], gr[2], b[2]};
  double inv[9];
  if (!gcol_mat3_inv(prim, inv)) {
    return GCOL_ERR_UNSUPPORTED;
  }
  double scale[3];
  gcol_mat3_vec(inv, w, scale);
  double out[9];
  for (int col = 0; col < 3; col++) {
    out[0 + col] = prim[0 + col] * scale[col];
    out[3 + col] = prim[3 + col] * scale[col];
    out[6 + col] = prim[6 + col] * scale[col];
  }
  /* Coordinates so extreme that the XYZ overflows have no matrix either. */
  for (int i = 0; i < 9; i++) {
    if (!gcol_finite(out[i])) {
      return GCOL_ERR_UNSUPPORTED;
    }
  }
  for (int i = 0; i < 9; i++) {
    m[i] = out[i];
  }
  return GCOL_OK;
}

GCOL_API GCOL_Result gcol_xyz_to_gamut(const GCOL_Gamut * g, double m[9]) {
  double forward[9];
  GCOL_Result r = gcol_gamut_to_xyz(g, forward);
  if (r != GCOL_OK) {
    return r;
  }
  if (!gcol_mat3_inv(forward, m)) {
    return GCOL_ERR_UNSUPPORTED;
  }
  return GCOL_OK;
}
