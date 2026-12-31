# Design

This page says what this library is for, what it refuses to be, and why it
does not wrap the reference implementation.

## What it is

Three things, in dependency order:

1. **A description of colour.** A gamut as four CIE chromaticities, a transfer
   function, whether samples are display- or scene-referred, and whether they
   are a measurement or a fraction. ITU-T H.273's code points convert to it and
   back (`gcol_cicp_to_color_info`, `gcol_color_info_to_cicp`).
2. **An ICC reader and writer.** Profiles arrive from PNG `iCCP`, JPEG `APP2`,
   TIFF tag 34675 and BMP V5. Matrix/TRC and gray profiles are read into a
   description and written from one; LUT profiles are read and applied.
3. **A transform.** Given two descriptions, or a LUT profile and a description,
   and a rendering intent, convert samples.

## What it is not

Not a colour management system. No display profiling, no device calibration,
no measurement hardware, no monitor LUT loading, no per-user display state.

The line: this library answers *what does this number mean, and what is it in
that space*. It does not answer *what is this particular monitor doing today*.
A caller who needs the second supplies a profile; this library will not go
looking for one, and in particular it never opens a file to find one - see
`libs/image`'s `icc_resolver`, which exists for exactly that reason.

## Why not littleCMS

littleCMS (lcms2, MIT) is the reference CMM. Pillow, GIMP, Firefox, Krita,
Ghostscript and Android all use it. It is not being wrapped, for three
reasons in descending order of weight.

**It is already the oracle.** This library pins littleCMS 2.16 in
`tools/oracle/containers/lcms2/` (`make check-lcms`) and ArgyllCMS 3.3.0
beside it (`make check-argyll`). A version of this library that *was* lcms2 would make
the littleCMS gate compare lcms2 against lcms2, and it would then agree by
construction — the gate would stop being able to fail. A shared dependency
makes two readings into one measurement. Argyll is the independent second
CMM for matrix and v2 LUT; littleCMS is what can judge ICC v4.

**It would be a third-party dependency.** This library's dependencies are
other libraries of the suite, resolved through pkg-config, as the suite's are
generally: its compression library implements deflate rather than linking
zlib.

**The tail is what wrapping buys, and the tail is not what is needed.**
ICC v4 LUT pipelines, spot colour and the perceptual reference medium gamut
are real work that lcms2 has done. None of it is needed to make the existing
corpus discriminate between a correct transform and one that does nothing.

### What that costs

Two things, stated rather than glossed.

The v4 tail above is genuine work, and `multiProcessElementsType`, spot colour
and the reference-medium gamut are not implemented.

**Which data answers a rendering intent is specified; the gamut map is not.**
ICC.1:2022 8.10.2 gives the order: a profile's table for the intent, else its
A2B0/B2A0 table, else the matrix and curves. So a matrix/TRC or gray
description answers every intent with its one colorimetric transform, and
saturation on a profile with only A2B0 reads A2B0. littleCMS does the same.
What no specification gives is a way to invent a perceptual or saturation
mapping from colorimetry, and this library does not. One
case is narrower than 8.10.2: in a profile that carries tables, the matrix and
curves are not read, so an intent no table answers is
`GCOL_ERR_UNSUPPORTED`. Absolute colorimetric on
the table path uses relative colorimetric's table and scales by media white /
D50.

## Sources that are colorimetry

A transform also takes CIE L\*a\*b\* or XYZ under a stated white. PDF's Lab,
CalGray and CalRGB spaces are defined that way (ISO 32000-1 8.6.5), and
CalRGB's matrix need not be one that a white point and three primaries can
state. Such a source has no curve and no primaries, so its samples are the
values themselves and not fractions.

A profile whose data color space is Lab takes the same L\*a\*b\* values, encoded
as its table expects them.

Black-point compensation on the table paths moves black alone: the
colorimetric tables' PCS is relative to the media white, so `bkpt`, a measured
XYZ, is scaled by D50 / `wtpt` and white stays D50. Absolute colorimetric
takes none, as in littleCMS. The data color space a table transform takes is
RGB, gray, CMYK or Lab, the ones a pixel layout can state.

## Why it is not part of the image library

Because code with no raster needs colour too: font palettes, vector paints,
material colours and a swapchain's transfer function. Reaching through an
image codec library to ask what sRGB means would be the wrong dependency
graph.

The image library describes colour as its files state it and converts between
spaces only when a caller asks it to, through this library. Gaining the
dependency does not make it open a file.

## The seam

> `image` reads bytes and fills fields. `color` interprets standards and
> computes.

Parsing a PNG `cHRM` chunk is PNG's business. Knowing that H.273 transfer
characteristic 16 is PQ, that PQ is display-referred and absolute, and what
its EOTF is, is not: those code points appear in AVIF, HEIF and MP4 as well,
and the library that knows them should not be a PNG reader.

## Result vocabulary

The suite's fixed result vocabulary, with nothing added. A colour conversion that
cannot be performed is not a new kind of failure: a profile this library
cannot yet interpret is `GCOL_ERR_UNSUPPORTED`, and a profile whose bytes
contradict its own tag table is `GCOL_ERR_CORRUPT`.

## Limits

A profile's tag count, curve sample count and LUT grid size are all stated by
its bytes, so `gcol_icc_parse` takes a `GCOL_Limits` that caps them and the
profile's size. NULL, and any field of 0, mean the `GCOL_LIMITS_DEFAULT_*`
values in `core.h`. A cap that is passed is `GCOL_ERR_LIMIT`, never a shorter
reading. LogLuv, the description and the transform take no untrusted sizes and
no limits.

The caps bound each tag, and the tag table can name the same bytes many times.
ICC.1:2022 7.3.1 allows tags to name one element, with the same offset and
size, and forbids elements that overlap in part. The table tags are held to
that: those that name one element share one decoded table, and a partial
overlap is `GCOL_ERR_CORRUPT`. What a profile decodes to is then in proportion
to its size. CLUT samples are held as 16-bit codes, twice the bytes of an
8-bit table.
