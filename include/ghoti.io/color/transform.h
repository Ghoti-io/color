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
 * @file transform.h
 *
 * Pixel transforms between two colour descriptions.
 *
 * A ::GCOL_Transform is immutable after ::gcol_transform_create returns and
 * may be shared across threads. Creation itself is not synchronised. A
 * caller-supplied allocator must be safe for concurrent use if creation races.
 *
 * Writing an 8-bit sample rounds to nearest, and 8-bit output is clipped to
 * the unit interval.  Float output is clipped only with
 * ::GCOL_TRANSFORM_CLIP.
 *
 * Which data answers an intent follows the precedence of ICC.1:2022 8.10.2.
 * A profile's table for the intent is used when it has one, and its A2B0/B2A0
 * table when it does not.  A matrix/TRC or gray description has one transform,
 * which answers every intent: perceptual and saturation read it as relative
 * colorimetric.  No gamut map is invented.  Absolute colorimetric on the
 * table path scales relative PCS XYZ by media_white / D50.
 */

#ifndef GHOTI_IO_GCOL_TRANSFORM_H
#define GHOTI_IO_GCOL_TRANSFORM_H

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/allocator.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/core.h>
#include <ghoti.io/color/icc.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Storage type of each colour sample in a buffer.
 */
typedef enum {
  GCOL_SAMPLE_UINT8 = 0, ///< Interleaved 0..255.
  GCOL_SAMPLE_FLOAT32,   ///< Interleaved unit-interval float.
  GCOL_SAMPLE_FLOAT64,   ///< Interleaved unit-interval double.
  GCOL_SAMPLE_TYPE_COUNT
} GCOL_Sample_Type;

/**
 * @brief Colour model of interleaved samples in a buffer.
 */
typedef enum {
  GCOL_PIXEL_RGB = 0, ///< 3 = RGB, 4 = RGBA (alpha copied through).
  GCOL_PIXEL_CMYK,    ///< 4 channels; polarity from the transform source.
  /** 1 = gray, 2 = gray and alpha (copied through).  Only for a transform
   *  built by ::gcol_transform_create_model with a gray endpoint. */
  GCOL_PIXEL_GRAY,
  /**
   * CIE 1976 L*a*b*, a source only: 3 = L*, a*, b*; 4 adds alpha.  Samples are
   * the values themselves (L* 0 to 100), not fractions, so the sample type
   * must be a floating one.
   */
  GCOL_PIXEL_LAB,
  /**
   * CIE 1931 XYZ, a source only: 3 = X, Y, Z; 4 adds alpha.  Y is 1 at the
   * stated white.  The sample type must be a floating one.
   */
  GCOL_PIXEL_XYZ,
  GCOL_PIXEL_COUNT
} GCOL_Pixel_Model;

/**
 * @brief How samples sit in memory for ::gcol_transform_apply.
 *
 * Interleaved only. Nothing here describes compression, subsampling, or
 * palettes - that stays in libs/image.  The model must match the transform's
 * side: RGB for an RGB endpoint, GRAY for a gray one, CMYK for a CMYK
 * profile, LAB or XYZ for such a source or for a profile whose data colour
 * space is Lab.
 */
typedef struct GCOL_Sample_Layout {
  GCOL_Sample_Type type;  ///< Storage type of one sample.
  unsigned channel_count; ///< RGB, LAB, XYZ: 3 or 4; CMYK: 4; GRAY: 1 or 2.
  GCOL_Pixel_Model model; ///< ::GCOL_PIXEL_RGB by default (zero-init).
} GCOL_Sample_Layout;

/**
 * @brief Opaque transform between two colour spaces.
 */
typedef struct GCOL_Transform GCOL_Transform;

/**
 * Clip float output to [0, 1] too.
 *
 * Eight-bit output is always clipped, because nothing else fits.  Float
 * output is not, without this flag: a value brighter than white or outside
 * the destination gamut comes out as the number it is, with the transfer
 * curves continued past both ends (sRGB's linear segment below zero, its
 * power segment above one).  That is littleCMS's convention for float
 * transforms (tests/data/transform/lcms.txt), and it keeps a transform a
 * change of coordinates: bringing light above white into range is a tone
 * map, and ::GCOL_TRANSFORM_TONE_MAP is the one that exists.
 */
#define GCOL_TRANSFORM_CLIP 1u

/**
 * Black-point compensation. Opt-in: there is no defensible default.
 * Matrix path uses @c black_luminance / @c white_luminance; LUT path uses
 * ICC `bkpt` when present (else no-op), scaled by D50 / `wtpt` into the
 * tables' media-relative PCS.  The LUT path ignores this flag under absolute
 * colorimetric.
 */
#define GCOL_TRANSFORM_BPC 2u

/**
 * BT.2390 PQ EETF when mapping absolute PQ into a lower peak (or relative
 * destination). Opt-in; without it absolute PQ still uses a hard luminance
 * scale through @c white_luminance.
 */
#define GCOL_TRANSFORM_TONE_MAP 4u

/**
 * Evaluate the curves below zero as littleCMS does: sRGB and parametric
 * curves continue their linear segment and a pure power gives 0.
 *
 * Without this flag they are extended by point symmetry about the value at
 * zero, which for sRGB and a power curve is the sign-mirrored extension of
 * IEC 61966-2-1 (sYCC), IEC 61966-2-4 and CSS Color 4; see
 * ::gcol_transfer_decode.
 */
#define GCOL_TRANSFORM_NEGATIVE_UNMIRRORED 8u

/**
 * Interpolate a profile's CLUT over tetrahedra, as littleCMS does, instead of
 * multilinearly over the whole cell.  ICC.1 specifies neither.  As in
 * littleCMS, a table whose input is PCSLAB stays multilinear.  It has no
 * effect on a transform without a CLUT.
 */
#define GCOL_TRANSFORM_TETRAHEDRAL 16u

/**
 * @brief Build a transform from @p src into @p dst.
 *
 * Sampled tables are copied, so the descriptions and any profile they came
 * from may be freed afterwards.  When both sides are absolute the luminance is
 * kept: a sample of N cd/m^2 is written as N cd/m^2 on the destination's
 * scale (unless ::GCOL_TRANSFORM_TONE_MAP maps the peaks).
 * Takes matrix/TRC RGB descriptions (PCS XYZ).  Relative colorimetric adapts
 * through D50 (Bradford); absolute skips chromatic adaptation so illuminant
 * differences remain.  Perceptual and saturation are the relative
 * colorimetric transform (ICC.1:2022 8.10.2).
 * Absolute PQ sources are mapped into a relative destination by scaling
 * through white_luminance unless ::GCOL_TRANSFORM_TONE_MAP is set, which
 * applies the BT.2390 PQ EETF.
 *
 * @param alloc Allocator, or NULL for the default.
 * @param src Source description. Must state primaries, white, and transfer.
 * @param dst Destination description; same requirements.
 * @param intent Rendering intent.
 * @param flags Bitwise-or of GCOL_TRANSFORM_* flags, or 0.
 * @param out Receives the transform. Free with ::gcol_transform_free.
 * @return ::GCOL_ERR_INVALID for an intent, flag bit or description field
 *   outside its range, or a curve whose terms do not describe one;
 *   ::GCOL_ERR_UNSUPPORTED for an unstated transfer, a destination curve with
 *   no inverse (constant, or a falling parametric), or a profile with no
 *   table that answers the intent.  The same checks of intent, flags and CMYK polarity apply
 *   to the other create functions.
 */
GCOL_API GCOL_Result gcol_transform_create(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * src, const GCOL_Color_Info * dst,
    GCOL_Rendering_Intent intent, uint32_t flags, GCOL_Transform ** out);

/**
 * @brief ::gcol_transform_create with a gray endpoint, or a Lab or XYZ source.
 *
 * @p dst_model is ::GCOL_PIXEL_RGB or ::GCOL_PIXEL_GRAY.  @p src_model is one
 * of those, ::GCOL_PIXEL_LAB or ::GCOL_PIXEL_XYZ.
 *
 * A Lab or XYZ source is colorimetry, so its description states a white point
 * and nothing else is needed: primaries and transfer are not read.  L*a*b* is
 * relative to that white, and XYZ has Y = 1 at it.  Relative, perceptual and
 * saturation adapt it to the destination's white; absolute keeps it.  The
 * conversion is CIE 15's, with a linear segment below (6/29)^3, and no input
 * is clipped.
 * A gray endpoint needs a white point and a transfer and no primaries - what
 * ::gcol_icc_to_color_info gives for a gray profile.  Gray maps to the PCS
 * as its white scaled by the linear sample (ICC.1 F.2), so under relative
 * intent it is the neutral of the other side, and a gray destination takes
 * the PCS luminance, Y.  The buffers passed to ::gcol_transform_apply then
 * use ::GCOL_PIXEL_GRAY on the gray side.  CMYK goes through the ICC
 * functions below, not this one.
 *
 * @return ::GCOL_ERR_INVALID for a model this does not take or an endpoint
 *   that does not state what its model needs; otherwise as
 *   ::gcol_transform_create.
 */
GCOL_API GCOL_Result gcol_transform_create_model(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * src, GCOL_Pixel_Model src_model,
    const GCOL_Color_Info * dst, GCOL_Pixel_Model dst_model,
    GCOL_Rendering_Intent intent, uint32_t flags, GCOL_Transform ** out);

/**
 * @brief Build a transform from a parsed ICC profile into @p dst.
 *
 * Used for LUT and CMYK profiles. @p cmyk_polarity selects how CMYK bytes are
 * read: ::GCOL_CMYK_POLARITY_INK inverts (Adobe/JPEG), ::GCOL_CMYK_POLARITY_REFLECTION
 * passes device values through (0 = no ink). Unknown polarity is refused for
 * CMYK sources.
 *
 * Perceptual uses A2B0, relative colorimetric A2B1 and saturation A2B2, and
 * A2B0 answers for either of the last two when its own table is missing
 * (ICC.1:2022 8.10.2).  Absolute uses relative colorimetric's table, then
 * scales PCS XYZ by media_white / D50.  A profile with tables but none that
 * answers the intent is ::GCOL_ERR_UNSUPPORTED.
 *
 * A profile whose data colour space is Lab is applied to a ::GCOL_PIXEL_LAB
 * layout; a value outside the encoding's range is clipped to it.  The data
 * colour space is RGB, gray, CMYK or Lab; any other is
 * ::GCOL_ERR_UNSUPPORTED, here and in ::gcol_transform_create_to_icc.
 *
 * @p src is borrowed, not copied: the transform reads its tables on every
 * ::gcol_transform_apply. Keep the profile until the transform is freed. @p dst
 * is copied.
 */
GCOL_API GCOL_Result gcol_transform_create_icc(const GCOL_Allocator * alloc,
    const GCOL_ICC_Profile * src, const GCOL_Color_Info * dst,
    GCOL_Rendering_Intent intent, uint32_t flags,
    GCOL_CMYK_Polarity cmyk_polarity, GCOL_Transform ** out);

/**
 * @brief Build a transform from @p src into a parsed ICC profile (BToA).
 *
 * Destination CMYK/LUT path. Intent selection matches
 * ::gcol_transform_create_icc, over B2A0, B2A1 and B2A2.  Lab PCS B2A is
 * supported; a destination whose data colour space is Lab is
 * ::GCOL_ERR_UNSUPPORTED.
 *
 * @p dst is borrowed, not copied: keep the profile until the transform is
 * freed. @p src is copied.
 */
GCOL_API GCOL_Result gcol_transform_create_to_icc(const GCOL_Allocator * alloc,
    const GCOL_Color_Info * src, const GCOL_ICC_Profile * dst,
    GCOL_Rendering_Intent intent, uint32_t flags,
    GCOL_CMYK_Polarity cmyk_polarity, GCOL_Transform ** out);

/**
 * @brief Free a transform from any of the create functions above.
 *
 * A profile the transform was built from is not freed.
 */
GCOL_API void gcol_transform_free(GCOL_Transform * xform);

/**
 * @brief Convert @p pixel_count pixels from @p src into @p dst.
 *
 * Buffers are interleaved per ::GCOL_Sample_Layout. Source and destination
 * layouts may differ in type and in whether alpha is present.
 */
GCOL_API GCOL_Result gcol_transform_apply(const GCOL_Transform * xform,
    const GCOL_Sample_Layout * src_layout, const void * src,
    const GCOL_Sample_Layout * dst_layout, void * dst, size_t pixel_count);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GCOL_TRANSFORM_H */
