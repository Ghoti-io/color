/**
 * @file
 *
 * libFuzzer harness for gcol_icc_parse.
 *
 * Build with: make fuzz-icc_parse
 * Run:        make fuzz-run-icc_parse FUZZ_TIME=60
 *
 * Seed corpus: tests/fuzz/corpus/icc_parse/ (the six ICC fixtures).
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <math.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/transform.h>

/* Parsing accepts a table; running it is what walks its stages. */
static void apply_tables(const GCOL_ICC_Profile * profile) {
  GCOL_Color_Info srgb;
  gcol_color_info_default(&srgb);
  (void)gcol_color_info_set_gamut(&srgb, GCOL_PRIMARIES_SRGB);
  srgb.transfer = GCOL_TRANSFER_SRGB;
  /* Samples in range, and samples no caller should send. */
  static const double in[2][4] = {
      {0.0, 1.0, 0.37, 0.81}, {NAN, HUGE_VAL, -HUGE_VAL, -1.5}};
  double out[4];
  for (int intent = 0; intent < GCOL_INTENT_COUNT; intent++) {
    for (int to = 0; to < 2; to++) {
      GCOL_Transform * x = nullptr;
      const GCOL_Rendering_Intent i = (GCOL_Rendering_Intent)intent;
      const GCOL_Result r = to
          ? gcol_transform_create_to_icc(nullptr, &srgb, profile, i, 0,
                GCOL_CMYK_POLARITY_INK, &x)
          : gcol_transform_create_icc(nullptr, profile, &srgb, i, 0,
                GCOL_CMYK_POLARITY_INK, &x);
      if (r != GCOL_OK) {
        continue;
      }
      /* Every layout: the transform refuses those that are not its own. */
      for (int model = 0; model < GCOL_PIXEL_COUNT; model++) {
        for (unsigned channels = 1; channels <= 4; channels++) {
          GCOL_Sample_Layout other = {
              GCOL_SAMPLE_FLOAT64, channels, (GCOL_Pixel_Model)model};
          GCOL_Sample_Layout rgb = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};
          for (const double * pixel : in) {
            (void)gcol_transform_apply(
                x, to ? &rgb : &other, pixel, to ? &other : &rgb, out, 1);
          }
          /* And to bytes, which is where a NaN is converted. */
          GCOL_Sample_Layout from = to ? rgb : other;
          GCOL_Sample_Layout bytes = to ? other : rgb;
          bytes.type = GCOL_SAMPLE_UINT8;
          unsigned char code[4];
          (void)gcol_transform_apply(x, &from, in[1], &bytes, code, 1);
        }
      }
      gcol_transform_free(x);
    }
  }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (data == nullptr) {
    return 0;
  }

  GCOL_Limits lim;
  gcol_limits_default(&lim);
  /* Keep fuzz allocations bounded. */
  if (size > 0) {
    lim.tag_count = 32u + (size_t)(data[0] % 64);
    lim.curve_samples = 64u + (size_t)((data[0] % 16) * 64u);
    lim.profile_bytes = size + 1u;
  }

  GCOL_ICC_Profile * profile = nullptr;
  GCOL_Result r = gcol_icc_parse(nullptr, &lim, data, size, &profile);
  if (r == GCOL_OK && profile != nullptr) {
    GCOL_Color_Info info;
    (void)gcol_icc_to_color_info(profile, &info);
    unsigned char id[16];
    (void)gcol_icc_profile_id(profile, id);
    (void)gcol_icc_description(profile);
    (void)gcol_icc_is_matrix_trc(profile);
    apply_tables(profile);
    gcol_icc_free(profile);
  }
  return 0;
}
