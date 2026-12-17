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
 * ITU-T H.273 ColourPrimaries / TransferCharacteristics, both ways.
 *
 * --- Design ---
 *
 * One table of each code point's coordinates and one function for each curve,
 * read by both directions, so that the inverse cannot disagree with the
 * forward mapping.  The numbers are those of Rec. ITU-T H.273 (07/2024),
 * Tables 2 and 3.  Where two code points state the same thing (1, 6, 14 and
 * 15; 6 and 7 as primaries) the inverse gives the lowest.
 */

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/cicp.h>

#include <ghoti.io/math/basic.h>
#include <string.h>

#include "../transfer/transfer_internal.h"

/** H.273 Table 2: white, red, green, blue. */
typedef struct {
  unsigned code;
  GCOL_Gamut gamut;
} gcol_h273_primaries_t;

#define GCOL_D65 {0.3127, 0.3290}
#define GCOL_WHITE_C {0.310, 0.316}

static const gcol_h273_primaries_t gcol_h273_primaries[] = {
    /* BT.709, sRGB. */
    {1u, {GCOL_D65, {0.640, 0.330}, {0.300, 0.600}, {0.150, 0.060}}},
    /* BT.470 System M. */
    {4u, {GCOL_WHITE_C, {0.67, 0.33}, {0.21, 0.71}, {0.14, 0.08}}},
    /* BT.470 System B, G. */
    {5u, {GCOL_D65, {0.64, 0.33}, {0.29, 0.60}, {0.15, 0.06}}},
    /* SMPTE ST 170. */
    {6u, {GCOL_D65, {0.630, 0.340}, {0.310, 0.595}, {0.155, 0.070}}},
    /* SMPTE ST 240: the same numbers as 6. */
    {7u, {GCOL_D65, {0.630, 0.340}, {0.310, 0.595}, {0.155, 0.070}}},
    /* Generic film, illuminant C. */
    {8u, {GCOL_WHITE_C, {0.681, 0.319}, {0.243, 0.692}, {0.145, 0.049}}},
    /* BT.2020, BT.2100. */
    {9u, {GCOL_D65, {0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}}},
    /* SMPTE ST 428-1: CIE XYZ itself, under the equal-energy white. */
    {10u, {{1.0 / 3.0, 1.0 / 3.0}, {1.0, 0.0}, {0.0, 1.0}, {0.0, 0.0}}},
    /* SMPTE RP 431-2: P3 under the DCI white. */
    {11u, {{0.314, 0.351}, {0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}}},
    /* SMPTE EG 432-1: P3 under D65, Display P3. */
    {12u, {GCOL_D65, {0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}}},
    /* "No corresponding industry specification identified". */
    {22u, {GCOL_D65, {0.630, 0.340}, {0.295, 0.605}, {0.155, 0.077}}},
};

/* The alpha and beta of H.273 8.2: the constants that make the two segments
 * meet with equal value and slope. */
#define GCOL_H273_ALPHA_709 1.099296826809442
#define GCOL_H273_BETA_709 0.018053968510807
#define GCOL_H273_ALPHA_240 1.111572195921731
#define GCOL_H273_BETA_240 0.022821585529445

/** V = alpha L^0.45 - (alpha - 1) above beta and V = slope L below it, as the
 * type-4 terms of the decoding function. */
static void oetf_terms(double alpha, double beta, double slope,
    double terms[GCOL_TRANSFER_PARAM_COUNT]) {
  memset(terms, 0, GCOL_TRANSFER_PARAM_COUNT * sizeof(double));
  terms[0] = 1.0 / 0.45;          /* g */
  terms[1] = 1.0 / alpha;         /* a */
  terms[2] = (alpha - 1.0) / alpha; /* b */
  terms[3] = 1.0 / slope;         /* c */
  terms[4] = slope * beta;        /* d */
}

/** Whether @p terms are that curve, to the precision an ICC profile's
 * s15Fixed16Number keeps. */
static bool is_oetf(const double terms[GCOL_TRANSFER_PARAM_COUNT],
    double alpha, double beta, double slope) {
  double want[GCOL_TRANSFER_PARAM_COUNT];
  oetf_terms(alpha, beta, slope, want);
  for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
    if (!(gmath_fabs(terms[i] - want[i]) <= 1.0 / 65536.0)) {
      return false;
    }
  }
  return true;
}

/** ST 428-1's peak in cd/m^2: a sample of 1 is 52.37/48 of its 48 cd/m^2. */
#define GCOL_ST428_WHITE 52.37

/** H.273 Table 3 into @p out. */
static bool transfer_from_h273(unsigned code, GCOL_Color_Info * out) {
  GCOL_Transfer transfer;
  double gamma = 0.0;
  double terms[GCOL_TRANSFER_PARAM_COUNT] = {0.0};
  switch (code) {
  case 1u:
  case 6u:
  case 11u: /* IEC 61966-2-4: the same curve, mirrored below zero. */
  case 14u:
  case 15u:
    transfer = GCOL_TRANSFER_PARAMETRIC;
    oetf_terms(GCOL_H273_ALPHA_709, GCOL_H273_BETA_709, 4.5, terms);
    break;
  case 4u:
    transfer = GCOL_TRANSFER_GAMMA;
    gamma = 2.2;
    break;
  case 5u:
    transfer = GCOL_TRANSFER_GAMMA;
    gamma = 2.8;
    break;
  case 7u: /* SMPTE ST 240. */
    transfer = GCOL_TRANSFER_PARAMETRIC;
    oetf_terms(GCOL_H273_ALPHA_240, GCOL_H273_BETA_240, 4.0, terms);
    break;
  case 8u:
    transfer = GCOL_TRANSFER_LINEAR;
    break;
  case 9u:
    transfer = GCOL_TRANSFER_LOG100;
    break;
  case 10u:
    transfer = GCOL_TRANSFER_LOG316;
    break;
  case 12u:
    transfer = GCOL_TRANSFER_BT1361;
    break;
  case 13u:
    transfer = GCOL_TRANSFER_SRGB;
    break;
  case 16u:
    transfer = GCOL_TRANSFER_PQ;
    break;
  case 17u:
    transfer = GCOL_TRANSFER_GAMMA;
    gamma = 2.6;
    break;
  case 18u:
    transfer = GCOL_TRANSFER_HLG;
    break;
  default:
    return false;
  }
  out->transfer = transfer;
  if (transfer == GCOL_TRANSFER_GAMMA) {
    out->gamma_value = gamma;
  }
  else if (transfer == GCOL_TRANSFER_PARAMETRIC) {
    memcpy(out->transfer_params, terms, sizeof(terms));
  }
  (void)gcol_transfer_conventions(out->transfer, &out->reference,
      &out->sample_scale, &out->white_luminance);
  if (code == 17u) {
    out->reference = GCOL_REFERENCE_DISPLAY;
    out->sample_scale = GCOL_SAMPLE_SCALE_ABSOLUTE;
    out->white_luminance = GCOL_ST428_WHITE;
  }
  return true;
}

GCOL_API bool gcol_cicp_to_color_info(unsigned colour_primaries,
    unsigned transfer_characteristics, GCOL_Color_Info * out) {
  if (!out) {
    return false;
  }
  bool said = false;
  for (size_t i = 0; i < GCOL_ARRAY_SIZE(gcol_h273_primaries); i++) {
    if (gcol_h273_primaries[i].code == colour_primaries) {
      out->gamut = gcol_h273_primaries[i].gamut;
      out->primaries_stated = true;
      out->white_stated = true;
      said = true;
    }
  }
  if (transfer_from_h273(transfer_characteristics, out)) {
    said = true;
  }
  return said;
}

static bool point_near(GCOL_Chromaticity a, GCOL_Chromaticity b) {
  return gmath_fabs(a.x - b.x) <= GCOL_GAMUT_TOLERANCE_DEFAULT &&
      gmath_fabs(a.y - b.y) <= GCOL_GAMUT_TOLERANCE_DEFAULT;
}

/** The ColourPrimaries of @p info's gamut: 2 when it states none, 0 when it
 * states one no code point names. */
static unsigned primaries_to_h273(const GCOL_Color_Info * info) {
  if (!info->primaries_stated) {
    /* A code point names primaries and a white together, so a white alone
     * has none. */
    return info->white_stated ? 0u : 2u;
  }
  GCOL_Gamut g = info->gamut;
  if (!info->white_stated) {
    /* Primaries that are a named space's carry that space's white, as
     * gcol_icc_write() takes them. */
    memset(&g.white, 0, sizeof(g.white));
    GCOL_Gamut named;
    if (!gcol_gamut_named(
            gcol_gamut_identify(&g, GCOL_GAMUT_TOLERANCE_DEFAULT), &named)) {
      return 0u;
    }
    g.white = named.white;
  }
  for (size_t i = 0; i < GCOL_ARRAY_SIZE(gcol_h273_primaries); i++) {
    const GCOL_Gamut * k = &gcol_h273_primaries[i].gamut;
    if (point_near(g.white, k->white) && point_near(g.red, k->red) &&
        point_near(g.green, k->green) && point_near(g.blue, k->blue)) {
      return gcol_h273_primaries[i].code;
    }
  }
  return 0u;
}

/** The TransferCharacteristics of @p info's curve: 2 when it states none, 0
 * when it states one no code point names. */
static unsigned transfer_to_h273(const GCOL_Color_Info * info) {
  if (info->transfer == GCOL_TRANSFER_UNKNOWN) {
    return 2u;
  }
  GCOL_Curve c[3];
  for (unsigned i = 0; i < 3u; i++) {
    if (gcol_color_info_curve(info, i, &c[i]) != GCOL_OK) {
      return 0u;
    }
  }
  /* One code point states one curve for the three channels. */
  if (!gcol_curve_equal(&c[0], &c[1]) || !gcol_curve_equal(&c[0], &c[2])) {
    return 0u;
  }
  switch (c[0].transfer) {
  case GCOL_TRANSFER_LINEAR:
    return 8u;
  case GCOL_TRANSFER_SRGB:
    return 13u;
  case GCOL_TRANSFER_GAMMA:
    if (gmath_fabs(c[0].gamma_value - 2.2) <= 1.0 / 65536.0) {
      return 4u;
    }
    if (gmath_fabs(c[0].gamma_value - 2.8) <= 1.0 / 65536.0) {
      return 5u;
    }
    if (gmath_fabs(c[0].gamma_value - 2.6) <= 1.0 / 65536.0 &&
        info->sample_scale == GCOL_SAMPLE_SCALE_ABSOLUTE &&
        gmath_fabs(info->white_luminance - GCOL_ST428_WHITE) <= 0.005) {
      return 17u;
    }
    return 0u;
  case GCOL_TRANSFER_PARAMETRIC:
    /* BT.709-6 and SMPTE ST 240 print their constants rounded; H.273 states
     * them to the precision that joins the segments.  Both are these code
     * points' curves. */
    if (is_oetf(c[0].transfer_params, GCOL_H273_ALPHA_709,
            GCOL_H273_BETA_709, 4.5) ||
        is_oetf(c[0].transfer_params, 1.099, 0.018, 4.5)) {
      return 1u;
    }
    if (is_oetf(c[0].transfer_params, GCOL_H273_ALPHA_240,
            GCOL_H273_BETA_240, 4.0) ||
        is_oetf(c[0].transfer_params, 1.1115, 0.0228, 4.0)) {
      return 7u;
    }
    return 0u;
  case GCOL_TRANSFER_PQ:
    return 16u;
  case GCOL_TRANSFER_HLG:
    return 18u;
  case GCOL_TRANSFER_LOG100:
    return 9u;
  case GCOL_TRANSFER_LOG316:
    return 10u;
  case GCOL_TRANSFER_BT1361:
    return 12u;
  default:
    return 0u;
  }
}

GCOL_API bool gcol_color_info_to_cicp(const GCOL_Color_Info * info,
    unsigned * colour_primaries, unsigned * transfer_characteristics) {
  if (!info || !colour_primaries || !transfer_characteristics) {
    return false;
  }
  const unsigned primaries = primaries_to_h273(info);
  const unsigned transfer = transfer_to_h273(info);
  if (primaries == 0u || transfer == 0u ||
      (primaries == 2u && transfer == 2u)) {
    return false;
  }
  *colour_primaries = primaries;
  *transfer_characteristics = transfer;
  return true;
}
