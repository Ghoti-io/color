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
 * @file icc.h
 *
 * ICC profile parse, synthesise, and bridge to ::GCOL_Color_Info.
 *
 * Matrix/TRC RGB and grayscale profiles are recovered into a description,
 * with each channel's own curve.
 * LUT profiles (mft1, mft2, mAB , mBA ) parse and transform via
 * ::gcol_transform_create_icc; ::gcol_icc_to_color_info still returns
 * ::GCOL_ERR_UNSUPPORTED for them because a LUT is not a gamut+transfer pair.
 *
 * Perceptual and saturation intents have no independent specification. When a
 * profile carries A2B0/B2A0 or A2B2/B2A2, those tables are applied under the
 * matching intent; when they are absent, that intent returns
 * ::GCOL_ERR_UNSUPPORTED rather than inventing a vendor mapping. Absolute
 * colorimetric on the LUT path uses the colorimetric tables and scales by
 * media white / D50. Colorimetric intents are specification-defined.
 */

#ifndef GHOTI_IO_GCOL_ICC_H
#define GHOTI_IO_GCOL_ICC_H

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/allocator.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/core.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opaque parsed ICC profile.
 */
typedef struct GCOL_ICC_Profile GCOL_ICC_Profile;

/**
 * @brief Parse an ICC profile from @p bytes.
 *
 * Enforces ::GCOL_Limits.  Read: RGB matrix/TRC profiles (PCSXYZ), grayscale
 * grayTRC profiles (PCSXYZ or PCSLAB), and profiles with AToB or BToA tables
 * of type mft1, mft2, mAB or mBA.  A profile with none of these is
 * ::GCOL_ERR_UNSUPPORTED; a truncated or contradictory one is
 * ::GCOL_ERR_CORRUPT.
 *
 * @param alloc Allocator for the returned object, or NULL for the default.
 * @param limits Caps, or NULL for defaults.
 * @param bytes Profile bytes. Copied; the caller may free them afterwards.
 * @param size Byte length of @p bytes.
 * @param out Receives the profile. Free with ::gcol_icc_free.
 */
GCOL_API GCOL_Result gcol_icc_parse(const GCOL_Allocator * alloc,
    const GCOL_Limits * limits, const void * bytes, size_t size,
    GCOL_ICC_Profile ** out);

/**
 * @brief Free a profile from ::gcol_icc_parse.
 */
GCOL_API void gcol_icc_free(GCOL_ICC_Profile * profile);

/**
 * @brief Profile version packed as in the header (e.g. 0x02100000 for 2.1).
 */
GCOL_API uint32_t gcol_icc_version(const GCOL_ICC_Profile * profile);

/**
 * @brief Profile class four-character code (e.g. 'mntr').
 */
GCOL_API uint32_t gcol_icc_class(const GCOL_ICC_Profile * profile);

/**
 * @brief Colour space of data ('RGB ', 'GRAY', …).
 */
GCOL_API uint32_t gcol_icc_data_space(const GCOL_ICC_Profile * profile);

/**
 * @brief Profile connection space ('XYZ ' or 'Lab ').
 */
GCOL_API uint32_t gcol_icc_pcs(const GCOL_ICC_Profile * profile);

/**
 * @brief Header rendering intent.
 */
GCOL_API GCOL_Rendering_Intent gcol_icc_intent(
    const GCOL_ICC_Profile * profile);

/**
 * @brief The desc tag's text as UTF-8 (English where the profile has several
 * languages), or NULL if absent.
 */
GCOL_API const char * gcol_icc_description(const GCOL_ICC_Profile * profile);

/**
 * @brief True when the profile is matrix/TRC (not LUT-based).
 */
GCOL_API bool gcol_icc_is_matrix_trc(const GCOL_ICC_Profile * profile);

/**
 * @brief ICC profile ID (MD5 with flags, intent, and ID fields zeroed).
 *
 * Writes 16 bytes: the ID computed from the profile's bytes when it was
 * parsed, whatever its header's ID field holds.
 */
GCOL_API GCOL_Result gcol_icc_profile_id(
    const GCOL_ICC_Profile * profile, unsigned char out[16]);

/**
 * @brief Recover a colour description from a matrix/TRC profile.
 *
 * RGB matrix/TRC profiles fill gamut (primaries and white) and transfer;
 * grayscale ones fill the white and transfer.  LUT profiles and other classes
 * return ::GCOL_ERR_UNSUPPORTED.
 *
 * - A gray profile's PCS may be XYZ or Lab.  With Lab its kTRC gives L*
 *   (ICC.1 F.2), and the transfer reported is the device-to-luminance curve
 *   that follows: a parametric one for a straight kTRC, else a table of at
 *   least 4096 entries.
 * - Each channel keeps its own curve: three equal curves give the common
 *   transfer, anything else ::GCOL_TRANSFER_PER_CHANNEL.
 * - A table or parametric curve that is sRGB to within its own rounding is
 *   reported as ::GCOL_TRANSFER_SRGB, a pure power as
 *   ::GCOL_TRANSFER_GAMMA.
 * - Primaries and white are the profile's own before adaptation: chad is
 *   undone when present; otherwise a published space is recognised from its
 *   adapted colorants, and a version 2 display profile's wtpt is taken as the
 *   native white, adapted with Bradford.
 * - lumi gives white_luminance.
 * - cicp supplies the transfer (PQ, HLG, BT.709, ...) when the profile's
 *   curves are that function.  Where they are not, the curves are what this
 *   reports; ::gcol_icc_cicp gives the tag itself.
 *
 * Tables are borrowed from @p profile: the description's sample pointers are
 * valid until ::gcol_icc_free.
 */
GCOL_API GCOL_Result gcol_icc_to_color_info(
    const GCOL_ICC_Profile * profile, GCOL_Color_Info * out);

/**
 * @brief The profile's cicp tag: ColourPrimaries, TransferCharacteristics,
 * MatrixCoefficients and VideoFullRangeFlag of ITU-T H.273, in that order.
 *
 * @return ::GCOL_OK, ::GCOL_ERR_UNSUPPORTED when the profile has no cicp tag,
 *   or ::GCOL_ERR_INVALID.
 */
GCOL_API GCOL_Result gcol_icc_cicp(
    const GCOL_ICC_Profile * profile, uint8_t out[4]);

/** Set the header's embedded flag (ICC.1 7.2.11): say this when the profile
 * is going into a file. */
#define GCOL_ICC_WRITE_EMBEDDED 1u

/**
 * Write version 2.1 even where version 4.4 would state the curve more
 * exactly, for readers that know only version 2.  Parametric and BT.1886
 * curves and odd gammas are then tabulated or rounded, and no cicp tag names
 * PQ or HLG.
 */
#define GCOL_ICC_WRITE_V2 2u

/**
 * Write a grayscale profile: the white point and one tone curve.  The
 * primaries in @p info are not used.
 */
#define GCOL_ICC_WRITE_GRAY 4u

/**
 * @brief Write an ICC profile that says what @p info says.
 *
 * Manufactured, not repeated: use only when the caller stated a colour model
 * and the file has nowhere else to put it, never in place of a carried
 * profile.
 *
 * The profile is a matrix/TRC display profile (or grayTRC with
 * ::GCOL_ICC_WRITE_GRAY) stating @p info's primaries, white point, transfer
 * curve or curves, rendering intent and white_luminance.  Primaries and white
 * must be stated, except that primaries which gcol_gamut_identify() names
 * carry their space's white.  Colorants are adapted to the PCS white with
 * Bradford, and the adaptation is recorded in the chad tag.
 *
 * The version is 2.1 where that states the curve exactly (linear, a gamma
 * that is a multiple of 1/256, sRGB, a sampled table) and 4.4 otherwise
 * (parametric, BT.1886, other gammas, PQ, HLG, logarithmic, BT.1361).  The
 * last five are written as a 4096-entry table over [0, 1] with a cicp tag
 * naming the function (an RGB profile only); the PQ table is a fraction of
 * 10000 cd/m^2.
 *
 * @param alloc Allocator for the returned buffer, or NULL for the default.
 * @param info The colour model to state.
 * @param flags Bitwise-or of GCOL_ICC_WRITE_* flags, or 0.
 * @param out_bytes Receives the profile; free with gcol_icc_bytes_free().
 *   NULL on any error.
 * @param out_size Receives the profile size, or 0.
 * @return ::GCOL_OK with a profile, never without one;
 *   ::GCOL_ERR_INVALID when @p info does not state enough or states something
 *   that is no description (unstated primaries, white or transfer, a bad
 *   curve term, an unknown flag);
 *   ::GCOL_ERR_UNSUPPORTED when what it states cannot be encoded in a
 *   profile (a value outside s15Fixed16Number's range, a gamma version 2
 *   cannot hold, collinear primaries);
 *   ::GCOL_ERR_LIMIT for a table of more than 2^24 entries; or
 *   ::GCOL_ERR_OOM.
 */
GCOL_API GCOL_Result gcol_icc_write(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * info, uint32_t flags, void ** out_bytes,
    size_t * out_size);

/**
 * @brief Free a buffer returned by gcol_icc_write().
 */
GCOL_API void gcol_icc_bytes_free(const GCOL_Allocator * alloc, void * bytes);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GCOL_ICC_H */
