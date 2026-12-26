# Ghoti.io Color

Convert colors from one color space to another, and read and write the ICC
profiles that images carry. Color knows sRGB, Display P3, Adobe RGB, BT.2020,
the HDR curves PQ and HLG, and any other RGB space you can describe with
numbers. It also converts CMYK through a profile.

It works on samples in memory and never opens a file. To load and save
pictures, use [Ghoti.io Image](https://github.com/Ghoti-io/image), which is
built on this library.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

**Contents:** [A first look](#a-first-look) · [Get it](#get-it) · [What's in the box](#whats-in-the-box) · [More examples](#more-examples) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on Color](#working-on-color)

## A first look

The same three numbers are a different color in a different space. This program,
`convert.c`, takes an orange from Display P3, which many phone cameras use, and
finds the numbers for it in sRGB:

```c
#include <ghoti.io/color/transform.h>
#include <stdio.h>

int main(void) {
  // Describe the two spaces. Both use the sRGB curve.
  GCOL_Color_Info p3;
  gcol_color_info_default(&p3);
  gcol_color_info_set_gamut(&p3, GCOL_PRIMARIES_DISPLAY_P3);
  p3.transfer = GCOL_TRANSFER_SRGB;

  GCOL_Color_Info srgb;
  gcol_color_info_default(&srgb);
  gcol_color_info_set_gamut(&srgb, GCOL_PRIMARIES_SRGB);
  srgb.transfer = GCOL_TRANSFER_SRGB;

  GCOL_Transform * convert = NULL;
  GCOL_Result result = gcol_transform_create(NULL, &p3, &srgb,
      GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &convert);
  if (result != GCOL_OK) {
    fprintf(stderr, "%s\n", gcol_result_string(result));
    return 1;
  }

  // 8-bit RGB in, 8-bit RGB out, one pixel.
  GCOL_Sample_Layout rgb8 = {GCOL_SAMPLE_UINT8, 3, GCOL_PIXEL_RGB};
  unsigned char in[3] = {200, 120, 60};
  unsigned char out[3];
  result = gcol_transform_apply(convert, &rgb8, in, &rgb8, out, 1);
  if (result == GCOL_OK) {
    printf("%d %d %d\n", out[0], out[1], out[2]);
  }

  gcol_transform_free(convert);
  return result == GCOL_OK ? 0 : 1;
}
```

It prints `213 115 42`.

## Get it

Color comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o convert convert.c $(pkg-config --cflags --libs ghoti.io-color-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## What's in the box

| I want to... | Header | Start with |
| --- | --- | --- |
| Describe a color space | [`color.h`](include/ghoti.io/color/color.h) | `gcol_color_info_default()`, `gcol_color_info_set_gamut()` |
| Find the name of a space from its coordinates | [`color.h`](include/ghoti.io/color/color.h) | `gcol_gamut_identify()` |
| Convert pixels between two spaces | [`transform.h`](include/ghoti.io/color/transform.h) | `gcol_transform_create()`, `gcol_transform_apply()` |
| Convert between gray and RGB | [`transform.h`](include/ghoti.io/color/transform.h) | `gcol_transform_create_model()` |
| Convert CMYK, or use a profile built from lookup tables | [`transform.h`](include/ghoti.io/color/transform.h) | `gcol_transform_create_icc()`, `gcol_transform_create_to_icc()` |
| Read an ICC profile | [`icc.h`](include/ghoti.io/color/icc.h) | `gcol_icc_parse()`, `gcol_icc_to_color_info()` |
| Write an ICC profile for a space | [`icc.h`](include/ghoti.io/color/icc.h) | `gcol_icc_write()` |
| Understand the color codes in PNG, AVIF, HEIF or MP4 (CICP, from ITU-T H.273) | [`cicp.h`](include/ghoti.io/color/cicp.h) | `gcol_cicp_to_color_info()`, `gcol_color_info_to_cicp()` |
| Do the math on one value: decode a curve, build a matrix, tone-map a luminance | [`math.h`](include/ghoti.io/color/math.h) | `gcol_transfer_decode()`, `gcol_gamut_to_xyz()`, `gcol_tone_map_pq_eetf()` |
| Read or write the LogLuv pixels of HDR TIFF files | [`math.h`](include/ghoti.io/color/math.h) | `gcol_logluv32_to_xyz()`, `gcol_xyz_to_logluv32()` |

## More examples

### Write a profile, then read it back

`gcol_icc_parse()` takes bytes from anywhere: a file, or the profile embedded in
a picture. Here they come from `gcol_icc_write()`.

```c
#include <ghoti.io/color/icc.h>
#include <stdio.h>

int main(void) {
  GCOL_Color_Info p3;
  gcol_color_info_default(&p3);
  gcol_color_info_set_gamut(&p3, GCOL_PRIMARIES_DISPLAY_P3);
  p3.transfer = GCOL_TRANSFER_SRGB;

  void * bytes = NULL;
  size_t size = 0;
  GCOL_Result result = gcol_icc_write(NULL, &p3, 0, &bytes, &size);
  if (result != GCOL_OK) {
    fprintf(stderr, "could not write: %s\n", gcol_result_string(result));
    return 1;
  }

  GCOL_ICC_Profile * profile = NULL;
  result = gcol_icc_parse(NULL, NULL, bytes, size, &profile);
  gcol_icc_bytes_free(NULL, bytes);  // The profile keeps its own copy.
  if (result != GCOL_OK) {
    fprintf(stderr, "could not read: %s\n", gcol_result_string(result));
    return 1;
  }

  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  if (gcol_icc_to_color_info(profile, &info) == GCOL_OK
      && gcol_gamut_identify(&info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT)
          == GCOL_PRIMARIES_DISPLAY_P3) {
    printf("this profile is Display P3\n");
  }

  gcol_icc_free(profile);
  return 0;
}
```

## Good to know

- **Start every description with `gcol_color_info_default()`.** Then say both
  halves: the gamut (which red, green and blue) and the transfer (the curve
  between stored numbers and light). A transform refuses a description that
  leaves either out rather than guessing sRGB.
- **Samples are 8-bit, `float` or `double`.** There is no 16-bit layout, so
  convert 16-bit samples to `float` first. Pixels are interleaved, and alpha is
  copied through unchanged.
- **Float output can leave 0 to 1.** A color the destination cannot show comes
  out as a number below 0 or above 1. Pass `GCOL_TRANSFORM_CLIP` to cut it off.
  8-bit output is always cut off.
- **Two kinds of ICC profile, two ways in.** For a profile made of a matrix and
  curves, `gcol_icc_to_color_info()` gives you a description to pass to
  `gcol_transform_create()`. A profile made of lookup tables, as every CMYK one
  is, goes to `gcol_transform_create_icc()` instead. `gcol_icc_is_matrix_trc()`
  tells you which you have.
- **Keep the profile while you use it.** A transform made straight from a
  profile reads that profile's tables, so free the transform first. The curve
  tables in a description you got from a profile belong to the profile too.
- **Say which way your CMYK runs.** In some files 0 means no ink and in others it
  means full ink. You have to pass a `GCOL_CMYK_Polarity`.
- **Lab and XYZ can be converted from.** Pass `GCOL_PIXEL_LAB` or
  `GCOL_PIXEL_XYZ` to `gcol_transform_create_model()` with a description that
  states only the white point. The samples are the L\*a\*b\* or XYZ values as
  `float` or `double`, not fractions.
- **Every intent works where the data answers it.** A profile's own table for
  the intent is used when it has one. A matrix profile or plain description
  answers all four with its colorimetric transform.
- **A finished transform can be shared between threads.** Nothing changes it
  after it is created.

## Learn more

[Design](documentation/design.md) says what this library covers and what it
leaves out. For the full reference, run `make docs` and open
`docs/html/index.html`.

## Platforms and status

Color has not had its first release, so its API can still change.

It is not a color management system: it does not profile displays, calibrate
devices or look up which monitor you have. Named spot colors and the
`multiProcessElementsType` part of ICC version 4 are not implemented.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change |
| Windows | Built with MinGW and tested under Wine, not on Windows itself |
| macOS | Has build support, but no confirmed test results |

## Working on Color

Color needs [CUtil](https://github.com/Ghoti-io/cutil) (memory allocation),
[Security](https://github.com/Ghoti-io/security) (the MD5 that identifies an ICC
profile) and [Math](https://github.com/Ghoti-io/math) (functions that give the
same bits on every machine). The suite installs them for you. The tests also
need [GoogleTest](https://github.com/google/googletest), and the fuzzer needs
Clang.

From the directory that holds `suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
make -C libs/color test PREFIX="$PWD/.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make check-argyll` | Compares results with ArgyllCMS |
| `make check-lcms` | Compares results with littleCMS |
| `make fuzz` | Builds and runs the fuzzer |
| `make help` | Lists everything else |

The two comparisons run the other programs in containers. Run
`make oracle-build` once first.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
