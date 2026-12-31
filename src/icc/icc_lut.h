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

#ifndef GHOTI_IO_GCOL_ICC_LUT_H
#define GHOTI_IO_GCOL_ICC_LUT_H

#include <ghoti.io/color/macros.h>

#include "icc_internal.h"

/**
 * Multi-dimensional LUT recovered from mft1 / mft2 / mAB / mBA.
 *
 * The stages a sample passes, each absent when the tag has none:
 *   mft        matrix (PCSXYZ input only), input tables, CLUT, output tables
 *   mAB        A curves, CLUT, M curves, matrix, B curves
 *   mBA        B curves, matrix, M curves, CLUT, A curves
 */
struct gcol_icc_lut_s {
  uint8_t input_chan;  ///< 1..4.
  uint8_t output_chan; ///< 1..4 (PCS XYZ/Lab, or device for B2A).
  uint8_t grid[4];     ///< CLUT points per input; 0 when no CLUT.
  bool has_matrix;
  bool b_to_a;         ///< mBA's order of stages.
  bool mft;            ///< mft1 or mft2's order of stages.
  bool xyz8;           ///< PCSXYZ samples are 8-bit (code/128): mft1.
  bool lab_legacy;     ///< PCSLAB samples use mft2's 16-bit encoding.
  bool pcs_lab;        ///< The PCS is Lab rather than XYZ.
  bool pcs_to_device;  ///< True for B2A (PCS in → device out).
  double e[12];        ///< Row-major 3x3, then the three offsets.
  gcol_icc_curve_t * in_curves;  ///< length input_chan.
  gcol_icc_curve_t * m_curves;   ///< length 3; NULL for mft.
  gcol_icc_curve_t * out_curves; ///< length output_chan.
  /** CLUT samples as codes of 65535, the first input varying slowest.  An
   * 8-bit sample v is held as 257 v, which is the same fraction. */
  uint16_t * clut;
  size_t clut_count;
};

void gcol_icc_lut_clear(gcol_icc_lut_t * lut, const GCOL_Allocator * alloc);

/**
 * Parse one mft1/mft2/mAB /mBA  tag into @p out.
 * Enforces @p lim->lut_grid on the CLUT grid size.
 */
GCOL_Result gcol_icc_lut_parse(const GCOL_Allocator * alloc,
    const GCOL_Limits * lim, const unsigned char * tag, size_t tag_size,
    bool pcs_lab, gcol_icc_lut_t * out);

/**
 * Apply device values in [0,1] through the LUT to PCS (XYZ or Lab→XYZ).
 * @p device length is lut->input_chan; @p xyz receives three XYZ values.
 * @p tetrahedral selects the CLUT interpolation.
 */
GCOL_Result gcol_icc_lut_apply(const gcol_icc_lut_t * lut,
    const double * device, bool tetrahedral, double xyz[3]);

/**
 * L*a*b* as @p lut encodes it on [0, 1], clipped to that range: the input of
 * a table whose data colour space is Lab.
 */
void gcol_icc_lut_encode_lab(
    const gcol_icc_lut_t * lut, const double lab[3], double enc[3]);

/**
 * Apply PCS XYZ through a BToA LUT to device values in [0,1].
 * @p device length is lut->output_chan.
 */
GCOL_Result gcol_icc_lut_apply_b2a(const gcol_icc_lut_t * lut,
    const double xyz[3], bool tetrahedral, double * device);

#endif /* GHOTI_IO_GCOL_ICC_LUT_H */
