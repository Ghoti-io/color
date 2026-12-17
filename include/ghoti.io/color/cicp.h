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
 * @file cicp.h
 *
 * ITU-T H.273 coding-independent code points to and from ::GCOL_Color_Info.
 *
 * Containers (PNG `cICP`, AVIF, HEIF, MP4) carry these integers. Parsing the
 * container stays in that codec; knowing what the integers *mean* is colour.
 */

#ifndef GHOTI_IO_GCOL_CICP_H
#define GHOTI_IO_GCOL_CICP_H

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/color.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Fill @p out from H.273 ColourPrimaries and TransferCharacteristics.
 *
 * The numbers are those of Rec. ITU-T H.273 (07/2024), Tables 2 and 3.  Every
 * assigned code point is read: ColourPrimaries 1, 4 to 12 and 22 give the
 * primaries and white, both stated; TransferCharacteristics 1 and 4 to 18
 * give the transfer.  2 (unspecified) and reserved values leave that half
 * unset.
 *
 * - 1, 6, 11, 14 and 15 are one curve, ::GCOL_TRANSFER_PARAMETRIC with the
 *   alpha and beta of H.273 8.2.  11 (IEC 61966-2-4) continues it below zero
 *   by point symmetry, which is what this library does with a parametric
 *   curve unless ::GCOL_TRANSFORM_NEGATIVE_UNMIRRORED is asked for.
 * - 7 is SMPTE ST 240's curve, also ::GCOL_TRANSFER_PARAMETRIC.
 * - 17 (SMPTE ST 428-1) is a 2.6 power that is absolute: white_luminance is
 *   52.37 cd/m^2.
 *
 * Matrix coefficients and video full-range flag are **not** interpreted here:
 * a container that constrains them (PNG Third Edition requires matrix 0 and
 * full range for RGB) validates those itself before calling.
 *
 * Does not call ::gcol_color_info_default; the caller owns that. Recognised
 * transfers also apply ::gcol_transfer_conventions (so PQ states absolute
 * 10000 cd/m² once).
 *
 * @param colour_primaries H.273 ColourPrimaries code point.
 * @param transfer_characteristics H.273 TransferCharacteristics code point.
 * @param out Description to fill. Must not be NULL.
 * @return true when at least one of the two codes was recognised and written.
 */
GCOL_API bool gcol_cicp_to_color_info(unsigned colour_primaries,
    unsigned transfer_characteristics, GCOL_Color_Info * out);

/**
 * @brief The inverse of ::gcol_cicp_to_color_info: the code points that state
 * what @p info states about its gamut and transfer.
 *
 * A half @p info does not state is 2 (unspecified).  Where several code points
 * say the same thing the lowest is given (1 for BT.709's curve, 6 for SMPTE
 * ST 170's primaries).
 *
 * - The gamut is compared to Table 2 within ::GCOL_GAMUT_TOLERANCE_DEFAULT
 *   per coordinate.  Primaries stated without a white are taken only when
 *   ::gcol_gamut_identify names them, and then with that space's white.
 * - The three channels must share one curve.  A parametric curve matches 1 or
 *   7 with either H.273's constants or the rounded ones BT.709-6 and SMPTE ST
 *   240 print, within 1/65536 per term.  A 2.6 power is 17 only when it is
 *   absolute with a white of 52.37 cd/m^2.
 * - The reference, scale, luminances and intent are otherwise not compared:
 *   code points do not state them.
 *
 * @param info The description.
 * @param colour_primaries Receives the ColourPrimaries code point.
 * @param transfer_characteristics Receives the TransferCharacteristics one.
 * @return true when everything @p info states of the two has a code point and
 *   it states at least one; false otherwise, and then neither output is
 *   written.
 */
GCOL_API bool gcol_color_info_to_cicp(const GCOL_Color_Info * info,
    unsigned * colour_primaries, unsigned * transfer_characteristics);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GCOL_CICP_H */
