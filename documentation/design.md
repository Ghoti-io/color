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

**Perceptual and saturation intents have no specification of their own.** A
profile may still carry A2B0/B2A0 or A2B2/B2A2 tables; applying those bytes
under the matching intent is honouring the profile, not inventing a mapping.
Without those tables, the intent returns `GCOL_ERR_UNSUPPORTED`. Inventing a
silent default gamut map would be the wrong kind of helpful. Colorimetric
intents do not have this problem: they are defined, and a disagreement there
is a bug in one of the two implementations. Absolute colorimetric on the LUT
path uses the colorimetric tables and scales by media white / D50.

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
