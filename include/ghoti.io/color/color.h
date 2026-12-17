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
 * Colour description: gamut, transfer, reference, and sample scale.
 *
 * A description says what a file or a caller stated; transform.h converts
 * between descriptions.
 */

#ifndef GHOTI_IO_GCOL_COLOR_H
#define GHOTI_IO_GCOL_COLOR_H

#include <ghoti.io/color/core.h>
#include <ghoti.io/color/macros.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A CIE 1931 chromaticity.
 *
 * The (x, y) of a colour, which is what every format in reach states when it
 * states a gamut: PNG's cHRM, BMP's V4 endpoints, TIFF's WhitePoint and
 * PrimaryChromaticities.  Storing it is what lets a file whose space this
 * library has no name for still arrive intact.
 */
typedef struct {
  double x; ///< CIE 1931 x coordinate.
  double y; ///< CIE 1931 y coordinate.
} GCOL_Chromaticity;

/**
 * @brief A gamut stated exactly: a white point and three primaries.
 *
 * Either half may be absent, so read GCOL_Color_Info.primaries_stated and
 * .white_stated rather than comparing against zero.  A reader that needs a
 * point this struct does not hold must say where it got it; nothing here
 * invents D65.
 */
typedef struct {
  GCOL_Chromaticity white; ///< White point; see GCOL_Color_Info.white_stated.
  GCOL_Chromaticity red;   ///< Red primary.
  GCOL_Chromaticity green; ///< Green primary.
  GCOL_Chromaticity blue;  ///< Blue primary.
} GCOL_Gamut;

/**
 * @brief Names for gamuts this library can recognise.
 *
 * This is a *result*, not a storage format.  GCOL_Color_Info carries a
 * GCOL_Gamut; gcol_gamut_identify() turns one into a name when it matches a
 * known set of coordinates, and gcol_gamut_named() goes the other way.  A
 * space with no name here is not a space this library cannot carry - it is
 * one it cannot label, which is a much smaller thing.
 */
typedef enum {
  GCOL_PRIMARIES_UNKNOWN = 0,
  GCOL_PRIMARIES_SRGB,       ///< ITU-R BT.709 primaries, D65 white.
  GCOL_PRIMARIES_ADOBE_RGB,  ///< Adobe RGB (1998), D65 white.
  GCOL_PRIMARIES_DISPLAY_P3, ///< SMPTE RP 431-2 primaries, D65 white.
  GCOL_PRIMARIES_BT2020,     ///< ITU-R BT.2020 primaries, D65 white.
  GCOL_PRIMARIES_PROPHOTO,   ///< ROMM RGB, D50 white.
  GCOL_PRIMARIES_COUNT
} GCOL_Primaries;

/**
 * @brief Transfer function.
 *
 * Two families that are not the same kind of thing share this enum.  Most are
 * curves that can be written as parameters (GCOL_TRANSFER_PARAMETRIC holds
 * the general form, and SRGB, LINEAR and GAMMA are special cases of it kept
 * separate because they are what the formats actually name).  PQ and HLG are
 * not curves of that form at all; they are defined by their own standards and
 * can only be named.
 */
typedef enum {
  GCOL_TRANSFER_UNKNOWN = 0,
  GCOL_TRANSFER_LINEAR,
  GCOL_TRANSFER_SRGB,  ///< IEC 61966-2.1; a parametric type 3 curve.
  GCOL_TRANSFER_GAMMA, ///< Plain exponent; uses gamma_value.
  /**
   * ICC parametricCurveType, held in GCOL_Color_Info.transfer_params as the
   * general (type 4) form: Y = (aX + b)^g + e for X >= d, and cX + f below
   * it, with the terms in the order {g, a, b, c, d, e, f}.  Types 0 to 3 are
   * special cases stored the same way with the unused terms zeroed, so that
   * one evaluator serves all five.
   */
  GCOL_TRANSFER_PARAMETRIC,
  GCOL_TRANSFER_BT1886, ///< ITU-R BT.1886, the reference CRT curve.
  GCOL_TRANSFER_PQ,     ///< SMPTE ST 2084 (perceptual quantizer).
  GCOL_TRANSFER_HLG,    ///< ITU-R BT.2100 hybrid log-gamma.
  /**
   * A table: two or more 16-bit entries spread evenly over encoded [0, 1],
   * each the linear value in units of 1/65535, read with linear
   * interpolation (ICC.1 curveType; a TIFF TransferFunction is the same
   * shape).  See GCOL_Color_Info.transfer_samples.
   */
  GCOL_TRANSFER_SAMPLED,
  /**
   * Red, green and blue have different curves, held in
   * GCOL_Color_Info.channel_curves.  Code that reads one curve for all three
   * channels cannot act on this value, which is why it is a value of
   * GCOL_Color_Info.transfer and not a flag beside it: use
   * gcol_color_info_curve() or gcol_transfer_decode_channel().
   */
  GCOL_TRANSFER_PER_CHANNEL,
  /** H.273 TransferCharacteristics 9, logarithmic over 100:1:
   * V = 1 + log10(L) / 2 for L >= 0.01, else 0. */
  GCOL_TRANSFER_LOG100,
  /** H.273 TransferCharacteristics 10, logarithmic over 100 sqrt(10):1:
   * V = 1 + log10(L) / 2.5 for L >= sqrt(10) / 1000, else 0. */
  GCOL_TRANSFER_LOG316,
  /** ITU-R BT.1361's extended colour gamut curve (H.273
   * TransferCharacteristics 12): BT.709's from 0 up to 1.33, and a segment of
   * its own down to -0.25. */
  GCOL_TRANSFER_BT1361,
  GCOL_TRANSFER_COUNT
} GCOL_Transfer;

/**
 * @brief Which light a sample describes.
 *
 * Display-referred samples describe light a display emits, already rendered
 * for it.  Scene-referred samples describe light as it was in front of the
 * camera, with no rendering applied.
 *
 * This is **not** the same question as whether the sample is an absolute
 * measurement - see GCOL_Sample_Scale.  The two are independent and the four
 * combinations all occur: sRGB is display-referred and relative, PQ is
 * display-referred and absolute, HLG is scene-referred and relative, and
 * LogLuv is scene-referred and absolute.  They were one enum when this was
 * first written, which could not have described PQ.
 */
typedef enum {
  GCOL_REFERENCE_UNKNOWN = 0,
  GCOL_REFERENCE_DISPLAY, ///< Light a display emits.
  GCOL_REFERENCE_SCENE,   ///< Light as it was in the scene.
  GCOL_REFERENCE_COUNT
} GCOL_Reference;

/**
 * @brief Whether a sample is a measurement or a fraction.
 *
 * A relative sample is a fraction of a diffuse white the file does not
 * quantify; doubling every sample means "brighter" and nothing more.  An
 * absolute sample is a measurement, and GCOL_Color_Info.white_luminance says
 * of what.
 *
 * GCOL_TRANSFER_LINEAR alone cannot tell these apart, and the difference is
 * not academic: a linear sRGB raster and a LogLuv raster are both "linear"
 * and mean entirely different things.
 */
typedef enum {
  GCOL_SAMPLE_SCALE_UNKNOWN = 0,
  GCOL_SAMPLE_SCALE_RELATIVE, ///< A fraction of an unstated white.
  GCOL_SAMPLE_SCALE_ABSOLUTE, ///< A measurement; see white_luminance.
  GCOL_SAMPLE_SCALE_COUNT
} GCOL_Sample_Scale;

/**
 * @brief Rendering intent (when ICC present).
 */
typedef enum {
  GCOL_INTENT_PERCEPTUAL = 0,
  GCOL_INTENT_RELATIVE_COLORIMETRIC,
  GCOL_INTENT_SATURATION,
  GCOL_INTENT_ABSOLUTE_COLORIMETRIC,
  GCOL_INTENT_COUNT
} GCOL_Rendering_Intent;

/**
 * @brief What a stored CMYK value means.
 *
 * It applies to every raster of ink channels at any depth (8, 12 or 16 bits),
 * and to ink rasters whose channels have no stated meaning (TIFF InkSet 2),
 * not to 8-bit CMYK alone; "full scale" is the largest value of the sample
 * type.  Raster samples are stored as the file or API gave them.
 */
typedef enum {
  /** Nothing was stated.  A transform with a CMYK side refuses it. */
  GCOL_CMYK_POLARITY_UNKNOWN = 0,
  /** 0 is full ink and full scale is no ink (the Adobe JPEG convention). */
  GCOL_CMYK_POLARITY_INK,
  /** 0 is no ink and full scale is full ink: coverage, as in a TIFF
   * separated image. */
  GCOL_CMYK_POLARITY_REFLECTION,
  GCOL_CMYK_POLARITY_COUNT
} GCOL_CMYK_Polarity;

/** @brief Number of terms in GCOL_Color_Info.transfer_params. */
#define GCOL_TRANSFER_PARAM_COUNT 7

/**
 * @brief One channel's transfer curve.
 *
 * The same terms GCOL_Color_Info holds for all channels, as a value that can
 * be held per channel and evaluated with gcol_curve_decode() and
 * gcol_curve_encode().
 */
typedef struct {
  GCOL_Transfer transfer; ///< Not UNKNOWN and not PER_CHANNEL.
  double gamma_value;     ///< For GCOL_TRANSFER_GAMMA.
  /** For GCOL_TRANSFER_PARAMETRIC: {g, a, b, c, d, e, f}. */
  double transfer_params[GCOL_TRANSFER_PARAM_COUNT];
  /** For GCOL_TRANSFER_SAMPLED; borrowed, never freed by this library. */
  const uint16_t * samples;
  size_t sample_count; ///< Entries in @a samples; at least 2 when SAMPLED.
  /**
   * For GCOL_TRANSFER_BT1886: black luminance as a fraction of white, the
   * Lb/Lw of BT.1886's equation.  0 gives the pure 2.4 power.
   */
  double black_level;
} GCOL_Curve;

/**
 * @brief A colour description.
 *
 * This structure *describes* colour and never converts it.  A field left at
 * its default means the file said nothing, which is different from the file
 * saying something this library cannot act on - in that case the field is
 * filled in and it is the caller's business what to do with it.
 */
typedef struct {
  /**
   * The gamut, stated exactly.  Which halves are valid is said by the two
   * flags below, because the formats state them separately and one flag for
   * both produced a real bug: a TIFF carrying WhitePoint (318) with no
   * PrimaryChromaticities (319) was written out as a PNG whose cHRM named
   * three primaries at (0, 0), which is not a gamut in any sense.
   *
   * Use gcol_gamut_identify() to ask which named space this is, rather than
   * storing a name beside it: a name and coordinates that disagree is a state
   * this struct deliberately cannot reach.
   */
  GCOL_Gamut gamut;
  /** True when @a gamut.red, .green and .blue are what the file said.
   *
   * This is the flag meaning "there is a gamut here", because three
   * primaries are what make one.  A writer that needs a gamut tests this. */
  bool primaries_stated;
  /** True when @a gamut.white is what the file said.
   *
   * Independent of @a primaries_stated in both directions: a BMP V4 header
   * carries three endpoints and nowhere to put a white point, and a TIFF may
   * carry WhitePoint without PrimaryChromaticities. */
  bool white_stated;
  GCOL_Transfer transfer; ///< The transfer function the file stated.
  /** parametricCurveType terms; see GCOL_TRANSFER_PARAMETRIC. */
  double transfer_params[GCOL_TRANSFER_PARAM_COUNT];
  double gamma_value; ///< Used when transfer == GCOL_TRANSFER_GAMMA.
  GCOL_Reference reference;         ///< What the stored values are relative to.
  GCOL_Sample_Scale sample_scale;   ///< Whether samples are relative or absolute.
  /**
   * Luminance in cd/m^2 of a full-scale sample, or 0 when unstated.
   *
   * Meaningful when @a sample_scale is GCOL_SAMPLE_SCALE_ABSOLUTE, where it
   * is what turns a stored value into a measurement.  Zero is unambiguous as
   * "unstated": a file does not describe a display of no luminance.
   */
  double white_luminance;
  /**
   * Luminance in cd/m^2 of encoded black, or 0 when unstated / true black.
   *
   * Used by ::GCOL_TRANSFORM_BPC on the matrix path (as a fraction of
   * @a white_luminance when both are set). ICC `bkpt` feeds the LUT path.
   */
  double black_luminance;
  GCOL_Rendering_Intent intent; ///< The rendering intent the file stated.
  const void * icc_bytes; ///< Opaque; library does not take ownership.
  size_t icc_size;        ///< ICC profile size in bytes.
  /** Path of a profile the file named rather than carried, or NULL.
   *
   * BMP's PROFILE_LINKED states a file path instead of a profile.  The path is
   * reported and never opened: following a path an image file names is acting
   * on data, and is the shape of a directory traversal.  Reading it is for the
   * caller, who knows where the image came from and what it is willing to
   * open.
   *
   * These are bytes as the file stored them, NUL-terminated, in whatever
   * encoding the writer used - bmpsuite's own case is a Windows path holding a
   * byte that is not ASCII and names no stated codepage - so treat this as a
   * path to show a user or hand to a resolver, not as UTF-8.
   *
   * Set only when the profile was not supplied; with one, icc_bytes carries it
   * and this stays NULL. */
  const char * icc_linked_path;
  /** What stored ink values mean; see GCOL_CMYK_Polarity. */
  GCOL_CMYK_Polarity cmyk_polarity;
  /**
   * The table when @a transfer is GCOL_TRANSFER_SAMPLED.
   *
   * Borrowed, like @a icc_bytes: this struct never owns it.  A description
   * filled by gcol_icc_to_color_info() points into the profile and is valid
   * until gcol_icc_free(); copy the table to keep it longer.  A transform
   * copies what it needs, so it does not depend on the table afterwards.
   */
  const uint16_t * transfer_samples;
  size_t transfer_sample_count; ///< Entries in @a transfer_samples.
  /** Red, green, blue when @a transfer is GCOL_TRANSFER_PER_CHANNEL.  Their
   * tables are borrowed on the same terms as @a transfer_samples. */
  GCOL_Curve channel_curves[3];
  uint8_t _reserved[4]; ///< Reserved; zero.
} GCOL_Color_Info;

/**
 * @brief The tolerance gcol_gamut_identify() uses when none is given.
 *
 * One thousandth, which is finer than any of the published tables is quoted
 * to and coarser than the rounding of writing one into a file.  It is the
 * figure the PNG, BMP and ICC paths each chose separately before they shared
 * a table.
 */
#define GCOL_GAMUT_TOLERANCE_DEFAULT 0.001

/**
 * @brief Name the gamut @p gamut describes.
 *
 * Compares the three primaries, and the white point too when @p gamut states
 * one.  A gamut whose white point is {0, 0} - a BMP V4 header, which has
 * nowhere to put one - is matched on its primaries alone.  A gamut with no
 * primaries matches nothing, so a lone white point never names a space.
 *
 * That is unambiguous for the spaces named here, because no two of them share
 * primaries.  It would stop being unambiguous the moment a space is added
 * that differs from another only in its white point: theatrical DCI-P3 and
 * Display P3 are exactly that pair, so adding the first means this function
 * must start refusing to name a white-point-less P3 rather than guessing.
 *
 * @param gamut The coordinates to identify.  NULL returns UNKNOWN.
 * @param tolerance Absolute tolerance per coordinate; pass
 *   GCOL_GAMUT_TOLERANCE_DEFAULT unless there is a reason not to.  A
 *   non-positive value is treated as the default.
 * @return The name, or GCOL_PRIMARIES_UNKNOWN when nothing matches.
 */
GCOL_API GCOL_Primaries gcol_gamut_identify(
    const GCOL_Gamut * gamut, double tolerance);

/**
 * @brief The coordinates of a named gamut.
 *
 * @param named The space to look up.
 * @param out_gamut Receives the coordinates; untouched when false is returned.
 * @return true when @p named is a space with coordinates here, false for
 *   GCOL_PRIMARIES_UNKNOWN, GCOL_PRIMARIES_COUNT and anything out of range.
 */
GCOL_API bool gcol_gamut_named(GCOL_Primaries named, GCOL_Gamut * out_gamut);

/**
 * @brief Set @p info's gamut from a named space.
 *
 * The convenience that keeps a codec from having to hold a coordinate table
 * of its own just to say "this file said sRGB".  Sets both flags, a named
 * space stating all four points; clears both when @p named has no
 * coordinates here.
 *
 * @param info The colour info to modify.  NULL is ignored.
 * @param named The space to store.
 * @return true when the gamut was set.
 */
GCOL_API bool gcol_color_info_set_gamut(
    GCOL_Color_Info * info, GCOL_Primaries named);

/**
 * @brief The reference, scale and peak luminance a named transfer implies.
 *
 * PQ is defined against absolute luminance and HLG against scene light, so
 * for those the transfer function settles all three; sRGB and its kin are
 * display-referred and relative by convention.  Keeping that in one place
 * stops each codec deciding it again, which is how the gamut tables drifted.
 *
 * LINEAR, GAMMA and PARAMETRIC are **not** answered here: a linear raster can
 * be scene- or display-referred and the curve does not say which, so a codec
 * that knows must set the fields itself.
 *
 * @param transfer The transfer function.
 * @param out_reference Receives the reference, or UNKNOWN. May be NULL.
 * @param out_scale Receives the scale, or UNKNOWN. May be NULL.
 * @param out_white_luminance Receives cd/m^2 at full scale, or 0 when the
 *   transfer does not fix one. May be NULL.
 * @return true when @p transfer settles the question, false otherwise (in
 *   which case the outputs are set to unknown and 0).
 */
GCOL_API bool gcol_transfer_conventions(GCOL_Transfer transfer,
    GCOL_Reference * out_reference, GCOL_Sample_Scale * out_scale,
    double * out_white_luminance);

/**
 * @brief The curve @p info states for one channel.
 *
 * For GCOL_TRANSFER_PER_CHANNEL this is channel_curves[@p channel]; for any
 * other transfer it is the one curve, whichever channel is asked.  For BT.1886
 * the black level is black_luminance / white_luminance when both are stated.
 *
 * @param info The description.  Must not be NULL.
 * @param channel 0 red (or gray), 1 green, 2 blue.
 * @param out Receives the curve; untouched on failure.
 * @return ::GCOL_OK; ::GCOL_ERR_UNSUPPORTED when no transfer is stated; or
 *   ::GCOL_ERR_INVALID for a bad argument or a curve whose terms do not
 *   describe one (a non-positive or non-finite gamma, a table of fewer than
 *   two entries, a value outside the enum).
 */
GCOL_API GCOL_Result gcol_color_info_curve(
    const GCOL_Color_Info * info, unsigned channel, GCOL_Curve * out);

/**
 * @brief Initialize color info to unknown/default.
 */
GCOL_API void gcol_color_info_default(GCOL_Color_Info * info);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCOL_COLOR_H
