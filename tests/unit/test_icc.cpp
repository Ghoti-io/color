/**
 * @file
 *
 * Phase 2: ICC parse, recovered descriptions, swap_rg transform gate.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"

#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/math.h>
#include <ghoti.io/color/transform.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::vector<unsigned char> load_file(const std::string & path) {
  FILE * f = std::fopen(path.c_str(), "rb");
  if (!f) {
    return {};
  }
  if (std::fseek(f, 0, SEEK_END) != 0) {
    std::fclose(f);
    return {};
  }
  long n = std::ftell(f);
  if (n < 0) {
    std::fclose(f);
    return {};
  }
  if (std::fseek(f, 0, SEEK_SET) != 0) {
    std::fclose(f);
    return {};
  }
  std::vector<unsigned char> buf(static_cast<size_t>(n));
  if (n > 0 && std::fread(buf.data(), 1, buf.size(), f) != buf.size()) {
    std::fclose(f);
    return {};
  }
  std::fclose(f);
  return buf;
}

std::string icc_path(const char * name) {
  return gcoltest::data_dir() + "/icc/" + name;
}

GCOL_ICC_Profile * parse_named(const char * name) {
  auto bytes = load_file(icc_path(name));
  EXPECT_FALSE(bytes.empty()) << name;
  GCOL_ICC_Profile * p = nullptr;
  EXPECT_EQ(gcol_icc_parse(nullptr, nullptr, bytes.data(), bytes.size(), &p),
      GCOL_OK)
      << name;
  return p;
}

} // namespace

TEST(IccParse, AllSixCorpusProfilesParse) {
  static const char * names[] = {"srgb_g22.icc", "adobergb_g22.icc",
      "displayp3_g22.icc", "srgb_sampled_trc.icc", "gray_g22.icc",
      "swap_rg.icc"};
  for (const char * name : names) {
    GCOL_ICC_Profile * p = parse_named(name);
    ASSERT_NE(p, nullptr) << name;
    EXPECT_TRUE(gcol_icc_is_matrix_trc(p)) << name;
    EXPECT_EQ(gcol_icc_version(p), 0x02100000u) << name;
    const char * desc = gcol_icc_description(p);
    ASSERT_NE(desc, nullptr) << name;
    EXPECT_TRUE(std::strstr(desc, "Ghoti test") != nullptr) << desc;
    gcol_icc_free(p);
  }
}

TEST(IccParse, TagCountLimitIsEnforced) {
  auto bytes = load_file(icc_path("srgb_g22.icc"));
  ASSERT_FALSE(bytes.empty());
  GCOL_Limits lim;
  gcol_limits_default(&lim);
  lim.tag_count = 1;
  GCOL_ICC_Profile * p = nullptr;
  EXPECT_EQ(gcol_icc_parse(nullptr, &lim, bytes.data(), bytes.size(), &p),
      GCOL_ERR_LIMIT);
  EXPECT_EQ(p, nullptr);
}

TEST(IccParse, ProfileBytesLimitIsEnforced) {
  auto bytes = load_file(icc_path("srgb_sampled_trc.icc"));
  ASSERT_FALSE(bytes.empty());
  GCOL_Limits lim;
  gcol_limits_default(&lim);
  lim.profile_bytes = 100;
  GCOL_ICC_Profile * p = nullptr;
  EXPECT_EQ(gcol_icc_parse(nullptr, &lim, bytes.data(), bytes.size(), &p),
      GCOL_ERR_LIMIT);
}

TEST(IccParse, CurveSamplesLimitIsEnforced) {
  auto bytes = load_file(icc_path("srgb_sampled_trc.icc"));
  ASSERT_FALSE(bytes.empty());
  GCOL_Limits lim;
  gcol_limits_default(&lim);
  lim.curve_samples = 16;
  GCOL_ICC_Profile * p = nullptr;
  EXPECT_EQ(gcol_icc_parse(nullptr, &lim, bytes.data(), bytes.size(), &p),
      GCOL_ERR_LIMIT);
}

TEST(IccToColorInfo, NamedGamutsRecover) {
  struct Case {
    const char * file;
    GCOL_Primaries primaries;
    GCOL_Transfer transfer;
    double gamma;
  };
  const Case cases[] = {
      {"srgb_g22.icc", GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA, 2.2},
      {"adobergb_g22.icc", GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_GAMMA, 2.2},
      {"displayp3_g22.icc", GCOL_PRIMARIES_DISPLAY_P3, GCOL_TRANSFER_GAMMA, 2.2},
      {"srgb_sampled_trc.icc", GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB, 0.0},
  };
  for (const Case & c : cases) {
    GCOL_ICC_Profile * p = parse_named(c.file);
    ASSERT_NE(p, nullptr) << c.file;
    GCOL_Color_Info info;
    ASSERT_EQ(gcol_icc_to_color_info(p, &info), GCOL_OK) << c.file;
    EXPECT_EQ(gcol_gamut_identify(&info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
        c.primaries)
        << c.file;
    EXPECT_EQ(info.transfer, c.transfer) << c.file;
    if (c.transfer == GCOL_TRANSFER_GAMMA) {
      EXPECT_NEAR(info.gamma_value, c.gamma, 1.0 / 256.0) << c.file;
    }
    gcol_icc_free(p);
  }
}

TEST(IccToColorInfo, GrayRecoversTransferOnly) {
  GCOL_ICC_Profile * p = parse_named("gray_g22.icc");
  ASSERT_NE(p, nullptr);
  GCOL_Color_Info info;
  ASSERT_EQ(gcol_icc_to_color_info(p, &info), GCOL_OK);
  EXPECT_FALSE(info.primaries_stated);
  EXPECT_EQ(info.transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(info.gamma_value, 2.2, 1.0 / 256.0);
  gcol_icc_free(p);
}

// ICC.1 F.2 with a Lab PCS: the kTRC gives L*/100, so the luminance is CIE's
// inverse of L*.  littleCMS agrees case by case in make check-lcms.
TEST(IccToColorInfo, GrayWithALabPcs) {
  const auto luminance = [](double t) {
    const double L = 100.0 * t;
    const double f = (L + 16.0) / 116.0;
    return L > 8.0 ? f * f * f : L * 27.0 / 24389.0;
  };
  struct Case {
    const char * file;
    GCOL_Transfer transfer;
    double tolerance;
  };
  const Case cases[] = {
      {"gray_lab.icc", GCOL_TRANSFER_PARAMETRIC, 1e-12},
      {"gray_lab_g18.icc", GCOL_TRANSFER_SAMPLED, 2e-5},
      {"gray_lab_table.icc", GCOL_TRANSFER_SAMPLED, 2e-5},
  };
  for (const Case & c : cases) {
    GCOL_ICC_Profile * p = parse_named(c.file);
    ASSERT_NE(p, nullptr) << c.file;
    EXPECT_TRUE(gcol_icc_is_matrix_trc(p)) << c.file;
    GCOL_Color_Info info;
    ASSERT_EQ(gcol_icc_to_color_info(p, &info), GCOL_OK) << c.file;
    EXPECT_FALSE(info.primaries_stated) << c.file;
    EXPECT_TRUE(info.white_stated) << c.file;
    ASSERT_EQ(info.transfer, c.transfer) << c.file;
    for (int i = 0; i <= 16; i++) {
      const double x = i / 16.0;
      double t = x; // gray_lab.icc's curve.
      if (std::strcmp(c.file, "gray_lab_g18.icc") == 0) {
        t = std::pow(x, 0x01CD / 256.0);
      }
      else if (std::strcmp(c.file, "gray_lab_table.icc") == 0) {
        // The generator's nodes, at which the table is exact.
        t = std::round(65535.0 * x * x * (3.0 - 2.0 * x)) / 65535.0;
      }
      EXPECT_NEAR(gcol_transfer_decode(&info, x), luminance(t), c.tolerance)
          << c.file << " " << i;
    }
    // And the way back, which a gray destination takes.
    EXPECT_NEAR(gcol_transfer_decode(&info, gcol_transfer_encode(&info, 0.18)),
        0.18, 5e-5)
        << c.file;
    gcol_icc_free(p);
  }
}

TEST(IccToColorInfo, SwapRgDoesNotIdentifyAsSrgb) {
  GCOL_ICC_Profile * p = parse_named("swap_rg.icc");
  ASSERT_NE(p, nullptr);
  GCOL_Color_Info info;
  ASSERT_EQ(gcol_icc_to_color_info(p, &info), GCOL_OK);
  EXPECT_TRUE(info.primaries_stated);
  EXPECT_EQ(info.transfer, GCOL_TRANSFER_LINEAR);
  EXPECT_EQ(gcol_gamut_identify(&info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_UNKNOWN);
  gcol_icc_free(p);
}

TEST(Transform, SwapRgTurnsRedIntoGreen) {
  GCOL_ICC_Profile * swap = parse_named("swap_rg.icc");
  GCOL_ICC_Profile * srgb = parse_named("srgb_g22.icc");
  ASSERT_NE(swap, nullptr);
  ASSERT_NE(srgb, nullptr);

  GCOL_Color_Info src, dst;
  ASSERT_EQ(gcol_icc_to_color_info(swap, &src), GCOL_OK);
  ASSERT_EQ(gcol_icc_to_color_info(srgb, &dst), GCOL_OK);
  /* Destination transfer: use sRGB piecewise so 8-bit encoding matches. */
  dst.transfer = GCOL_TRANSFER_SRGB;
  (void)gcol_transfer_conventions(
      GCOL_TRANSFER_SRGB, &dst.reference, &dst.sample_scale, &dst.white_luminance);

  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &src, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);
  ASSERT_NE(x, nullptr);

  uint8_t in[3] = {255, 0, 0};
  uint8_t out[3] = {0, 0, 0};
  GCOL_Sample_Layout layout = {GCOL_SAMPLE_UINT8, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, out, 1), GCOL_OK);

  EXPECT_GT(out[1], 200) << "green channel";
  EXPECT_LT(out[0], 80) << "red channel";
  EXPECT_LT(out[2], 80) << "blue channel";

  gcol_transform_free(x);
  gcol_icc_free(swap);
  gcol_icc_free(srgb);
}

TEST(Transform, IdentityRoundTripUint8) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB));
  info.transfer = GCOL_TRANSFER_SRGB;
  (void)gcol_transfer_conventions(
      GCOL_TRANSFER_SRGB, &info.reference, &info.sample_scale, &info.white_luminance);

  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &info, &info,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);

  uint8_t in[3] = {64, 128, 192};
  uint8_t out[3] = {0, 0, 0};
  GCOL_Sample_Layout layout = {GCOL_SAMPLE_UINT8, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, out, 1), GCOL_OK);
  /* Truncation on encode can lose at most 1 LSB around the round trip. */
  EXPECT_NEAR(out[0], in[0], 1);
  EXPECT_NEAR(out[1], in[1], 1);
  EXPECT_NEAR(out[2], in[2], 1);

  gcol_transform_free(x);
}

TEST(Transform, FloatLayoutWorks) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB));
  info.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &info, &info,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);

  float in[4] = {0.25f, 0.5f, 0.75f, 0.9f};
  float out[4] = {0, 0, 0, 0};
  GCOL_Sample_Layout layout = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_RGB};
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, out, 1), GCOL_OK);
  EXPECT_NEAR(out[0], 0.25, 1e-6);
  EXPECT_NEAR(out[1], 0.5, 1e-6);
  EXPECT_NEAR(out[2], 0.75, 1e-6);
  EXPECT_NEAR(out[3], 0.9, 1e-6);

  gcol_transform_free(x);
}

TEST(IccWriteParse, RoundTripSrgbGamma) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB));
  info.transfer = GCOL_TRANSFER_GAMMA;
  info.gamma_value = 2.2;

  void * bytes = nullptr;
  size_t size = 0;
  ASSERT_EQ(gcol_icc_write(nullptr, &info, 0, &bytes, &size), GCOL_OK);
  ASSERT_NE(bytes, nullptr);
  ASSERT_GT(size, 128u);

  GCOL_ICC_Profile * p = nullptr;
  ASSERT_EQ(gcol_icc_parse(nullptr, nullptr, bytes, size, &p), GCOL_OK);
  GCOL_Color_Info back;
  ASSERT_EQ(gcol_icc_to_color_info(p, &back), GCOL_OK);
  EXPECT_EQ(gcol_gamut_identify(&back.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_SRGB);
  EXPECT_EQ(back.transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(back.gamma_value, 2.2, 1.0 / 256.0);

  gcol_icc_free(p);
  gcol_icc_bytes_free(nullptr, bytes);
}

TEST(IccLut, RgbMft1AndMabParse) {
  for (const char * name : {"rgb_mft1.icc", "rgb_mab.icc", "rgb_mab_para.icc"}) {
    GCOL_ICC_Profile * p = parse_named(name);
    ASSERT_NE(p, nullptr) << name;
    EXPECT_FALSE(gcol_icc_is_matrix_trc(p)) << name;
    EXPECT_EQ(gcol_icc_data_space(p), 0x52474220u) << name; /* 'RGB ' */
    GCOL_Color_Info info;
    EXPECT_EQ(gcol_icc_to_color_info(p, &info), GCOL_ERR_UNSUPPORTED) << name;
    gcol_icc_free(p);
  }
}

TEST(IccLut, LutGridLimitIsEnforced) {
  auto bytes = load_file(icc_path("cmyk_mft2.icc"));
  ASSERT_FALSE(bytes.empty());
  GCOL_Limits lim;
  gcol_limits_default(&lim);
  lim.lut_grid = 1; /* fixture uses grid=5 */
  GCOL_ICC_Profile * p = nullptr;
  EXPECT_EQ(gcol_icc_parse(nullptr, &lim, bytes.data(), bytes.size(), &p),
      GCOL_ERR_LIMIT);
  EXPECT_EQ(p, nullptr);
}

TEST(IccCmyk, TransformsWithPolarity) {
  GCOL_ICC_Profile * cmyk = parse_named("cmyk_mft2.icc");
  ASSERT_NE(cmyk, nullptr);
  EXPECT_FALSE(gcol_icc_is_matrix_trc(cmyk));
  EXPECT_EQ(gcol_icc_data_space(cmyk), 0x434D594Bu); /* 'CMYK' */

  GCOL_Color_Info dst;
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_SRGB));
  dst.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * ink = nullptr;
  GCOL_Transform * refl = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, GCOL_CMYK_POLARITY_INK,
                  &ink),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &refl),
      GCOL_OK);

  /* Storage: heavy cyan under INK polarity is low byte; under REFLECTION the
   * same bytes mean light cyan. Outputs must disagree. */
  uint8_t in[4] = {32, 255, 255, 255}; /* ink: mostly cyan; refl: little cyan */
  float out_ink[3] = {0, 0, 0};
  float out_refl[3] = {0, 0, 0};
  GCOL_Sample_Layout src_layout = {GCOL_SAMPLE_UINT8, 4, GCOL_PIXEL_CMYK};
  GCOL_Sample_Layout dst_layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(
      gcol_transform_apply(ink, &src_layout, in, &dst_layout, out_ink, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(refl, &src_layout, in, &dst_layout, out_refl, 1),
      GCOL_OK);

  const double d = std::fabs(out_ink[0] - out_refl[0]) +
      std::fabs(out_ink[1] - out_refl[1]) +
      std::fabs(out_ink[2] - out_refl[2]);
  EXPECT_GT(d, 0.05) << "polarity must change the transform";

  /* Arm the gate: inverted polarity expectation must fail. */
  EXPECT_GT(d, 0.0);

  gcol_transform_free(ink);
  gcol_transform_free(refl);
  gcol_icc_free(cmyk);
}

TEST(IccCmyk, PerceptualOnAMatrixIsColorimetric) {
  /* One matrix transform answers every intent (ICC.1 8.10.2). */
  GCOL_Color_Info src, dst;
  gcol_color_info_default(&src);
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&src, GCOL_PRIMARIES_SRGB));
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_ADOBE_RGB));
  src.transfer = GCOL_TRANSFER_SRGB;
  dst.transfer = GCOL_TRANSFER_SRGB;
  const double in[3] = {0.8, 0.3, 0.1};
  double want[3], got[3];
  const GCOL_Sample_Layout layout = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &src, &dst,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, want, 1), GCOL_OK);
  gcol_transform_free(x);
  ASSERT_EQ(
      gcol_transform_create(nullptr, &src, &dst, GCOL_INTENT_PERCEPTUAL, 0, &x), GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, got, 1), GCOL_OK);
  gcol_transform_free(x);
  for (int i = 0; i < 3; i++) {
    EXPECT_EQ(got[i], want[i]) << i;
  }
}

TEST(IccCmyk, PerceptualUsesA2B0Table) {
  GCOL_ICC_Profile * cmyk = parse_named("cmyk_mft2.icc");
  ASSERT_NE(cmyk, nullptr);
  GCOL_Color_Info dst;
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_SRGB));
  dst.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * rel = nullptr;
  GCOL_Transform * per = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &rel),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_PERCEPTUAL, 0, GCOL_CMYK_POLARITY_REFLECTION,
                  &per),
      GCOL_OK);

  /* Paper white under both intents; A2B0 is half the XYZ of A2B1, so the
   * perceptual result is darker. */
  float in[4] = {0.f, 0.f, 0.f, 0.f};
  float out_rel[3] = {0, 0, 0};
  float out_per[3] = {0, 0, 0};
  GCOL_Sample_Layout src_layout = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_CMYK};
  GCOL_Sample_Layout dst_layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(
      gcol_transform_apply(rel, &src_layout, in, &dst_layout, out_rel, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(per, &src_layout, in, &dst_layout, out_per, 1),
      GCOL_OK);
  EXPECT_NEAR(out_rel[1], 1.0, 0.05);
  EXPECT_LT(out_per[1], out_rel[1] - 0.2f);

  gcol_transform_free(rel);
  gcol_transform_free(per);
  gcol_icc_free(cmyk);
}

TEST(IccCmyk, DestinationCmykViaB2A) {
  GCOL_ICC_Profile * cmyk = parse_named("cmyk_mft2.icc");
  ASSERT_NE(cmyk, nullptr);

  GCOL_Color_Info src;
  gcol_color_info_default(&src);
  ASSERT_TRUE(gcol_color_info_set_gamut(&src, GCOL_PRIMARIES_SRGB));
  src.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * to_cmyk = nullptr;
  ASSERT_EQ(gcol_transform_create_to_icc(nullptr, &src, cmyk,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &to_cmyk),
      GCOL_OK);

  GCOL_Transform * to_rgb = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &src,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &to_rgb),
      GCOL_OK);

  GCOL_Sample_Layout rgb_layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  GCOL_Sample_Layout cmyk_layout = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_CMYK};

  /* Mid-grey is where denser (grid=5) CLUTs earn their keep. */
  float mid[3] = {0.5f, 0.5f, 0.5f};
  float mid_cmyk[4] = {0, 0, 0, 0};
  float mid_back[3] = {0, 0, 0};
  ASSERT_EQ(gcol_transform_apply(
                to_cmyk, &rgb_layout, mid, &cmyk_layout, mid_cmyk, 1),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(
                to_rgb, &cmyk_layout, mid_cmyk, &rgb_layout, mid_back, 1),
      GCOL_OK);
  EXPECT_NEAR(mid_back[0], 0.5, 0.05);
  EXPECT_NEAR(mid_back[1], 0.5, 0.05);
  EXPECT_NEAR(mid_back[2], 0.5, 0.05);

  /* Paper white: low ink; round-trip within the matrix/subtractive mismatch. */
  float white[3] = {1.f, 1.f, 1.f};
  float paper[4] = {1.f, 1.f, 1.f, 1.f};
  float white_back[3] = {0, 0, 0};
  ASSERT_EQ(gcol_transform_apply(
                to_cmyk, &rgb_layout, white, &cmyk_layout, paper, 1),
      GCOL_OK);
  EXPECT_LT(paper[0] + paper[1] + paper[2] + paper[3], 0.35f);
  ASSERT_EQ(gcol_transform_apply(
                to_rgb, &cmyk_layout, paper, &rgb_layout, white_back, 1),
      GCOL_OK);
  EXPECT_NEAR(white_back[0], 1.0, 0.18);
  EXPECT_NEAR(white_back[1], 1.0, 0.18);
  EXPECT_NEAR(white_back[2], 1.0, 0.18);

  gcol_transform_free(to_cmyk);
  gcol_transform_free(to_rgb);
  gcol_icc_free(cmyk);
}

TEST(IccCmyk, SaturationOnAMatrixIsColorimetric) {
  /* One matrix transform answers every intent (ICC.1 8.10.2). */
  GCOL_Color_Info src, dst;
  gcol_color_info_default(&src);
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&src, GCOL_PRIMARIES_SRGB));
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_ADOBE_RGB));
  src.transfer = GCOL_TRANSFER_SRGB;
  dst.transfer = GCOL_TRANSFER_SRGB;
  const double in[3] = {0.8, 0.3, 0.1};
  double want[3], got[3];
  const GCOL_Sample_Layout layout = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &src, &dst,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, want, 1), GCOL_OK);
  gcol_transform_free(x);
  ASSERT_EQ(
      gcol_transform_create(nullptr, &src, &dst, GCOL_INTENT_SATURATION, 0, &x), GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &layout, got, 1), GCOL_OK);
  gcol_transform_free(x);
  for (int i = 0; i < 3; i++) {
    EXPECT_EQ(got[i], want[i]) << i;
  }
}

TEST(IccCmyk, SaturationUsesA2B2Table) {
  GCOL_ICC_Profile * cmyk = parse_named("cmyk_mft2.icc");
  ASSERT_NE(cmyk, nullptr);
  GCOL_Color_Info dst;
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_SRGB));
  dst.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * rel = nullptr;
  GCOL_Transform * sat = nullptr;
  GCOL_Transform * per = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &rel),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_SATURATION, 0, GCOL_CMYK_POLARITY_REFLECTION,
                  &sat),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_PERCEPTUAL, 0, GCOL_CMYK_POLARITY_REFLECTION,
                  &per),
      GCOL_OK);

  float in[4] = {0.f, 0.f, 0.f, 0.f};
  float out_rel[3] = {0, 0, 0};
  float out_sat[3] = {0, 0, 0};
  float out_per[3] = {0, 0, 0};
  GCOL_Sample_Layout src_layout = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_CMYK};
  GCOL_Sample_Layout dst_layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(
      gcol_transform_apply(rel, &src_layout, in, &dst_layout, out_rel, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(sat, &src_layout, in, &dst_layout, out_sat, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(per, &src_layout, in, &dst_layout, out_per, 1),
      GCOL_OK);
  /* A2B2 is 0.75× relative; A2B0 is 0.5× — saturation sits between. */
  EXPECT_LT(out_sat[1], out_rel[1] - 0.1f);
  EXPECT_GT(out_sat[1], out_per[1] + 0.1f);

  gcol_transform_free(rel);
  gcol_transform_free(sat);
  gcol_transform_free(per);
  gcol_icc_free(cmyk);
}

TEST(IccLut, AbsoluteScalesByMediaWhite) {
  GCOL_ICC_Profile * cmyk = parse_named("cmyk_abs.icc");
  ASSERT_NE(cmyk, nullptr);
  GCOL_Color_Info dst;
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_SRGB));
  dst.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * rel = nullptr;
  GCOL_Transform * abs = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &rel),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_ABSOLUTE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &abs),
      GCOL_OK);

  float in[4] = {0.f, 0.f, 0.f, 0.f};
  float out_rel[3] = {0, 0, 0};
  float out_abs[3] = {0, 0, 0};
  GCOL_Sample_Layout src_layout = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_CMYK};
  GCOL_Sample_Layout dst_layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(
      gcol_transform_apply(rel, &src_layout, in, &dst_layout, out_rel, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(abs, &src_layout, in, &dst_layout, out_abs, 1),
      GCOL_OK);
  /* Media Y=0.9 vs D50 Y=1 → absolute paper is dimmer than relative. */
  EXPECT_NEAR(out_rel[1], 1.0, 0.05);
  EXPECT_LT(out_abs[1], out_rel[1] - 0.05f);

  gcol_transform_free(rel);
  gcol_transform_free(abs);
  gcol_icc_free(cmyk);
}

TEST(IccLut, BpcUsesBkpt) {
  GCOL_ICC_Profile * cmyk = parse_named("cmyk_abs.icc");
  ASSERT_NE(cmyk, nullptr);
  GCOL_Color_Info dst;
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_SRGB));
  dst.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * plain = nullptr;
  GCOL_Transform * bpc = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_REFLECTION, &plain),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, cmyk, &dst,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC,
                  GCOL_TRANSFORM_CLIP | GCOL_TRANSFORM_BPC,
                  GCOL_CMYK_POLARITY_REFLECTION, &bpc),
      GCOL_OK);

  /* Near-black ink: BPC stretches media black toward destination black (0). */
  float in[4] = {0.95f, 0.95f, 0.95f, 0.95f};
  float out_plain[3] = {0, 0, 0};
  float out_bpc[3] = {0, 0, 0};
  GCOL_Sample_Layout src_layout = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_CMYK};
  GCOL_Sample_Layout dst_layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(
      gcol_transform_apply(plain, &src_layout, in, &dst_layout, out_plain, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(bpc, &src_layout, in, &dst_layout, out_bpc, 1),
      GCOL_OK);
  EXPECT_NE(out_plain[1], out_bpc[1]);

  gcol_transform_free(plain);
  gcol_transform_free(bpc);
  gcol_icc_free(cmyk);
}

TEST(IccLut, LabPcsRoundTrip) {
  GCOL_ICC_Profile * lab = parse_named("rgb_lab_mft2.icc");
  ASSERT_NE(lab, nullptr);
  EXPECT_EQ(gcol_icc_pcs(lab), 0x4C616220u); /* 'Lab ' */

  GCOL_Color_Info rgb;
  gcol_color_info_default(&rgb);
  ASSERT_TRUE(gcol_color_info_set_gamut(&rgb, GCOL_PRIMARIES_SRGB));
  rgb.transfer = GCOL_TRANSFER_LINEAR;

  GCOL_Transform * to_rgb = nullptr;
  GCOL_Transform * to_dev = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, lab, &rgb,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_UNKNOWN, &to_rgb),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_create_to_icc(nullptr, &rgb, lab,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                  GCOL_CMYK_POLARITY_UNKNOWN, &to_dev),
      GCOL_OK);

  float white[3] = {1.f, 1.f, 1.f};
  float device[3] = {0, 0, 0};
  float back[3] = {0, 0, 0};
  GCOL_Sample_Layout layout = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(
      gcol_transform_apply(to_dev, &layout, white, &layout, device, 1),
      GCOL_OK);
  ASSERT_EQ(
      gcol_transform_apply(to_rgb, &layout, device, &layout, back, 1),
      GCOL_OK);
  EXPECT_NEAR(back[0], 1.0, 0.35);
  EXPECT_NEAR(back[1], 1.0, 0.35);
  EXPECT_NEAR(back[2], 1.0, 0.35);

  gcol_transform_free(to_rgb);
  gcol_transform_free(to_dev);
  gcol_icc_free(lab);
}

/* Gray's white reaches the PCS as ICC.1's XYZ; the destination has to be
 * adapted to that white and not to a rounding of it. */
TEST(PcsWhite, GrayWhiteIsDestinationWhite) {
  GCOL_Color_Info src, dst;
  gcol_color_info_default(&src);
  gcol_color_info_default(&dst);
  ASSERT_TRUE(gcol_color_info_set_gamut(&dst, GCOL_PRIMARIES_SRGB));
  dst.transfer = GCOL_TRANSFER_LINEAR;
  src.white_stated = true;
  src.gamut.white = dst.gamut.white;
  src.transfer = GCOL_TRANSFER_LINEAR;
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_model(nullptr, &src, GCOL_PIXEL_GRAY, &dst,
                GCOL_PIXEL_RGB, GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);
  const double in = 1.0;
  double out[3] = {0, 0, 0};
  const GCOL_Sample_Layout a = {GCOL_SAMPLE_FLOAT64, 1, GCOL_PIXEL_GRAY};
  const GCOL_Sample_Layout b = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};
  ASSERT_EQ(gcol_transform_apply(x, &a, &in, &b, out, 1), GCOL_OK);
  for (int i = 0; i < 3; i++) {
    EXPECT_NEAR(out[i], 1.0, 1e-9) << i;
  }
  gcol_transform_free(x);
}

namespace {

GCOL_Color_Info white_at(double x, double y) {
  GCOL_Color_Info i;
  gcol_color_info_default(&i);
  i.white_stated = true;
  i.gamut.white = {x, y};
  return i;
}

GCOL_Color_Info d50_white() {
  /* ICC.1's PCS white, (0.9642, 1.0, 0.8249), as a chromaticity. */
  return white_at(0.9642 / 2.7891, 1.0 / 2.7891);
}

GCOL_Color_Info linear_srgb_info() {
  GCOL_Color_Info i;
  gcol_color_info_default(&i);
  EXPECT_TRUE(gcol_color_info_set_gamut(&i, GCOL_PRIMARIES_SRGB));
  i.transfer = GCOL_TRANSFER_LINEAR;
  return i;
}

const GCOL_Sample_Layout kLab = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_LAB};
const GCOL_Sample_Layout kXyz = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_XYZ};
const GCOL_Sample_Layout kRgb = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};

/** One pixel from @p model under @p src into linear sRGB. */
void to_linear_srgb(const GCOL_Color_Info & src, GCOL_Pixel_Model model,
    GCOL_Rendering_Intent intent, const double in[3], double out[3]) {
  const GCOL_Color_Info dst = linear_srgb_info();
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_model(nullptr, &src, model, &dst,
                GCOL_PIXEL_RGB, intent, 0, &x),
      GCOL_OK);
  const GCOL_Sample_Layout layout = {GCOL_SAMPLE_FLOAT64, 3, model};
  ASSERT_EQ(gcol_transform_apply(x, &layout, in, &kRgb, out, 1), GCOL_OK);
  gcol_transform_free(x);
}

} // namespace

/* The sRGB primaries as CSS Color 4 and Lindbloom publish them in L*a*b* D50,
 * to two decimals. */
TEST(CieSources, PublishedLabValuesOfTheSrgbPrimaries) {
  const double lab[4][3] = {{54.29, 80.81, 69.89}, {87.82, -79.27, 80.99},
      {29.57, 68.30, -112.03}, {100, 0, 0}};
  const double rgb[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}};
  for (int n = 0; n < 4; n++) {
    double out[3];
    to_linear_srgb(d50_white(), GCOL_PIXEL_LAB,
        GCOL_INTENT_RELATIVE_COLORIMETRIC, lab[n], out);
    for (int i = 0; i < 3; i++) {
      EXPECT_NEAR(out[i], rgb[n][i], 3e-4) << n << " ch " << i;
    }
  }
}

/* Below L* = 8 the curve is its linear segment: Y = L* / (24389 / 27). */
TEST(CieSources, DarkLabIsOnTheLinearSegment) {
  const double in[3] = {4, 0, 0};
  double out[3];
  to_linear_srgb(d50_white(), GCOL_PIXEL_LAB,
      GCOL_INTENT_RELATIVE_COLORIMETRIC, in, out);
  for (int i = 0; i < 3; i++) {
    EXPECT_NEAR(out[i], 4.0 * 27.0 / 24389.0, 1e-9) << i;
  }
}

/* Relative adapts the source's white to the destination's, so its neutrals
 * come out neutral; absolute keeps its color. */
TEST(CieSources, RelativeAdaptsTheWhiteAndAbsoluteKeepsIt) {
  const double in[3] = {100, 0, 0};
  double rel[3], abs[3];
  const GCOL_Color_Info a = white_at(0.44757, 0.40745); /* Illuminant A. */
  to_linear_srgb(
      a, GCOL_PIXEL_LAB, GCOL_INTENT_RELATIVE_COLORIMETRIC, in, rel);
  to_linear_srgb(
      a, GCOL_PIXEL_LAB, GCOL_INTENT_ABSOLUTE_COLORIMETRIC, in, abs);
  for (int i = 0; i < 3; i++) {
    EXPECT_NEAR(rel[i], 1.0, 1e-9) << i;
  }
  EXPECT_GT(abs[0], 1.3); /* Orange: more than the destination's red. */
  EXPECT_LT(abs[2], 0.4);
}

/* An XYZ source is what a matrix description is underneath: converting the
 * matrix outside and handing over XYZ gives the same answer. */
TEST(CieSources, XyzMatchesTheMatrixItCameFrom) {
  GCOL_Color_Info p3;
  gcol_color_info_default(&p3);
  ASSERT_TRUE(gcol_color_info_set_gamut(&p3, GCOL_PRIMARIES_DISPLAY_P3));
  p3.transfer = GCOL_TRANSFER_LINEAR;
  double m[9];
  ASSERT_EQ(gcol_gamut_to_xyz(&p3.gamut, m), GCOL_OK);
  const double in[3] = {0.7, 0.2, 0.9};
  double xyz[3];
  for (int i = 0; i < 3; i++) {
    xyz[i] = m[3 * i] * in[0] + m[3 * i + 1] * in[1] + m[3 * i + 2] * in[2];
  }
  double want[3], got[3];
  to_linear_srgb(
      p3, GCOL_PIXEL_RGB, GCOL_INTENT_RELATIVE_COLORIMETRIC, in, want);
  GCOL_Color_Info cie = white_at(p3.gamut.white.x, p3.gamut.white.y);
  to_linear_srgb(
      cie, GCOL_PIXEL_XYZ, GCOL_INTENT_RELATIVE_COLORIMETRIC, xyz, got);
  for (int i = 0; i < 3; i++) {
    EXPECT_NEAR(got[i], want[i], 1e-12) << i;
  }
}

/* A transfer curve on a colorimetric source is not about its samples, and an
 * alpha channel is copied. */
TEST(CieSources, TransferIsIgnoredAndAlphaCopied) {
  GCOL_Color_Info src = d50_white();
  src.transfer = GCOL_TRANSFER_PQ;
  const GCOL_Color_Info dst = linear_srgb_info();
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_model(nullptr, &src, GCOL_PIXEL_LAB, &dst,
                GCOL_PIXEL_RGB, GCOL_INTENT_PERCEPTUAL,
                GCOL_TRANSFORM_TONE_MAP, &x),
      GCOL_OK);
  const float in[4] = {100.f, 0.f, 0.f, 0.25f};
  float out[4] = {0, 0, 0, 0};
  const GCOL_Sample_Layout a = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_LAB};
  const GCOL_Sample_Layout b = {GCOL_SAMPLE_FLOAT32, 4, GCOL_PIXEL_RGB};
  ASSERT_EQ(gcol_transform_apply(x, &a, in, &b, out, 1), GCOL_OK);
  EXPECT_NEAR(out[0], 1.0f, 1e-6f);
  EXPECT_EQ(out[3], 0.25f);
  gcol_transform_free(x);
}

/* A gray destination takes the PCS luminance. */
TEST(CieSources, LabToGrayIsLuminance) {
  const GCOL_Color_Info src = d50_white();
  GCOL_Color_Info dst = d50_white();
  dst.transfer = GCOL_TRANSFER_LINEAR;
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_model(nullptr, &src, GCOL_PIXEL_LAB, &dst,
                GCOL_PIXEL_GRAY, GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);
  const double in[3] = {50, 40, -20};
  double out = 0;
  const GCOL_Sample_Layout gray = {GCOL_SAMPLE_FLOAT64, 1, GCOL_PIXEL_GRAY};
  ASSERT_EQ(gcol_transform_apply(x, &kLab, in, &gray, &out, 1), GCOL_OK);
  EXPECT_NEAR(out, std::pow(66.0 / 116.0, 3.0), 1e-12);
  gcol_transform_free(x);
}

TEST(CieSources, Refusals) {
  GCOL_Color_Info src = d50_white();
  const GCOL_Color_Info dst = linear_srgb_info();
  GCOL_Transform * x = nullptr;
  auto create = [&](GCOL_Pixel_Model a, GCOL_Pixel_Model b) {
    return gcol_transform_create_model(nullptr, &src, a, &dst, b,
        GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x);
  };
  /* Lab and XYZ are sources only. */
  EXPECT_EQ(create(GCOL_PIXEL_RGB, GCOL_PIXEL_LAB), GCOL_ERR_INVALID);
  EXPECT_EQ(create(GCOL_PIXEL_LAB, GCOL_PIXEL_XYZ), GCOL_ERR_INVALID);
  src.gamut.white.y = 0;
  EXPECT_EQ(create(GCOL_PIXEL_LAB, GCOL_PIXEL_RGB), GCOL_ERR_INVALID);
  EXPECT_EQ(create(GCOL_PIXEL_XYZ, GCOL_PIXEL_RGB), GCOL_ERR_INVALID);
  src = d50_white();
  src.white_stated = false;
  EXPECT_EQ(create(GCOL_PIXEL_LAB, GCOL_PIXEL_RGB), GCOL_ERR_INVALID);
  src = d50_white();
  ASSERT_EQ(create(GCOL_PIXEL_LAB, GCOL_PIXEL_RGB), GCOL_OK);
  const double in[4] = {50, 0, 0, 0};
  double out[4];
  EXPECT_EQ(gcol_transform_apply(x, &kRgb, in, &kRgb, out, 1),
      GCOL_ERR_INVALID);
  EXPECT_EQ(gcol_transform_apply(x, &kXyz, in, &kRgb, out, 1),
      GCOL_ERR_INVALID);
  const GCOL_Sample_Layout bytes = {GCOL_SAMPLE_UINT8, 3, GCOL_PIXEL_LAB};
  EXPECT_EQ(gcol_transform_apply(x, &bytes, in, &kRgb, out, 1),
      GCOL_ERR_INVALID);
  gcol_transform_free(x);
  /* An RGB transform does not take a Lab layout. */
  src = linear_srgb_info();
  ASSERT_EQ(create(GCOL_PIXEL_RGB, GCOL_PIXEL_RGB), GCOL_OK);
  EXPECT_EQ(gcol_transform_apply(x, &kLab, in, &kRgb, out, 1),
      GCOL_ERR_INVALID);
  gcol_transform_free(x);
}

/* An identity table from Lab to the Lab PCS says what no profile says. */
TEST(CieSources, LabDataSpaceProfile) {
  GCOL_ICC_Profile * p = parse_named("lab_mft2.icc");
  ASSERT_NE(p, nullptr);
  const GCOL_Color_Info dst = linear_srgb_info();
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, p, &dst,
                GCOL_INTENT_SATURATION, 0, GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_OK)
      << "A2B0 stands in for A2B2";
  const double in[3] = {60, 20, -30};
  double got[3], want[3];
  ASSERT_EQ(gcol_transform_apply(x, &kLab, in, &kRgb, got, 1), GCOL_OK);
  EXPECT_EQ(gcol_transform_apply(x, &kRgb, in, &kRgb, got + 0, 1),
      GCOL_ERR_INVALID)
      << "its samples are not device RGB";
  to_linear_srgb(d50_white(), GCOL_PIXEL_LAB,
      GCOL_INTENT_RELATIVE_COLORIMETRIC, in, want);
  for (int i = 0; i < 3; i++) {
    /* The tables' PCS white is ICC.1's rounded XYZ, not quite the D50
     * chromaticity the destination is adapted to. */
    EXPECT_NEAR(got[i], want[i], 3e-4) << i;
  }
  gcol_transform_free(x);
  /* Outside the encoding is clipped to it. */
  ASSERT_EQ(gcol_transform_create_icc(nullptr, p, &dst,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_OK);
  const double over[3] = {150, 0, 0}, top[3] = {100.3, 0, 0};
  double a[3], b[3];
  ASSERT_EQ(gcol_transform_apply(x, &kLab, over, &kRgb, a, 1), GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(x, &kLab, top, &kRgb, b, 1), GCOL_OK);
  EXPECT_NEAR(a[1], std::pow((100.0 * 65535.0 / 65280.0 + 16.0) / 116.0, 3.0),
      1e-4);
  EXPECT_LT(b[1], a[1]);
  gcol_transform_free(x);
  EXPECT_EQ(gcol_transform_create_to_icc(nullptr, &dst, p,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_ERR_UNSUPPORTED);
  gcol_icc_free(p);
}

namespace {

void put32(std::vector<unsigned char> & b, size_t at, uint32_t v) {
  b[at] = (unsigned char)(v >> 24);
  b[at + 1] = (unsigned char)(v >> 16);
  b[at + 2] = (unsigned char)(v >> 8);
  b[at + 3] = (unsigned char)v;
}

uint32_t get32(const std::vector<unsigned char> & b, size_t at) {
  return ((uint32_t)b[at] << 24) | ((uint32_t)b[at + 1] << 16) |
      ((uint32_t)b[at + 2] << 8) | (uint32_t)b[at + 3];
}

/** Offset of the tag @p sig's element, or 0. */
size_t tag_at(const std::vector<unsigned char> & b, const char * sig) {
  for (uint32_t i = 0; i < get32(b, 128); i++) {
    const size_t e = 132 + 12 * (size_t)i;
    if (std::memcmp(&b[e], sig, 4) == 0) {
      return get32(b, e + 4);
    }
  }
  return 0;
}

struct Tag {
  const char * sig;
  uint32_t offset;
  uint32_t size;
};

/** An RGB profile over PCSXYZ holding @p tags and @p body at byte 256. */
std::vector<unsigned char> profile_of(
    const std::vector<Tag> & tags, const std::vector<unsigned char> & body) {
  std::vector<unsigned char> b(256 + body.size(), 0);
  put32(b, 0, (uint32_t)b.size());
  put32(b, 8, 0x04400000u);
  std::memcpy(&b[12], "prtr", 4);
  std::memcpy(&b[16], "RGB ", 4);
  std::memcpy(&b[20], "XYZ ", 4);
  std::memcpy(&b[36], "acsp", 4);
  put32(b, 128, (uint32_t)tags.size());
  for (size_t i = 0; i < tags.size(); i++) {
    std::memcpy(&b[132 + 12 * i], tags[i].sig, 4);
    put32(b, 136 + 12 * i, tags[i].offset);
    put32(b, 140 + 12 * i, tags[i].size);
  }
  std::copy(body.begin(), body.end(), b.begin() + 256);
  return b;
}

/** A 3 to 3 mft1 element with @p grid points an axis. */
std::vector<unsigned char> mft1(unsigned grid) {
  std::vector<unsigned char> t(48 + 768 + 3 * (size_t)grid * grid * grid + 768);
  std::memcpy(t.data(), "mft1", 4);
  t[8] = 3;
  t[9] = 3;
  t[10] = (unsigned char)grid;
  put32(t, 12, 65536u);
  put32(t, 28, 65536u);
  put32(t, 44, 65536u);
  return t;
}

void * counting_calloc(void * ctx, size_t n, size_t size) {
  *static_cast<size_t *>(ctx) += n * size;
  return std::calloc(n, size);
}

void counting_free(void *, void * p) {
  std::free(p);
}

const GCOL_Sample_Layout kFloat3 = {GCOL_SAMPLE_FLOAT64, 3, GCOL_PIXEL_RGB};
const GCOL_Sample_Layout kByte3 = {GCOL_SAMPLE_UINT8, 3, GCOL_PIXEL_RGB};

} // namespace

TEST(IccHostile, TagsNamingOneElementShareOneTable) {
  const std::vector<unsigned char> element = mft1(33);
  const uint32_t n = (uint32_t)element.size();
  const std::vector<unsigned char> bytes = profile_of(
      {{"A2B0", 256, n}, {"A2B1", 256, n}, {"A2B2", 256, n},
          {"B2A0", 256, n}, {"B2A1", 256, n}, {"B2A2", 256, n}},
      element);
  size_t taken = 0;
  GCOL_Allocator counting = *gcol_allocator_default();
  counting.ctx = &taken;
  counting.calloc_fn = counting_calloc;
  counting.free_fn = counting_free;
  GCOL_ICC_Profile * p = nullptr;
  ASSERT_EQ(gcol_icc_parse(
                &counting, nullptr, bytes.data(), bytes.size(), &p),
      GCOL_OK);
  /* One table to each direction, of two bytes a sample, and small change. */
  EXPECT_LT(taken, 6u * n);
  gcol_icc_free(p);
}

TEST(IccHostile, ElementsOverlappingInPartAreCorrupt) {
  const std::vector<unsigned char> element = mft1(2);
  const uint32_t n = (uint32_t)element.size();
  const std::vector<Tag> cases[] = {
      {{"A2B1", 256, n}, {"A2B0", 260, n - 4}},
      {{"A2B1", 256, n}, {"A2B0", 256, n - 4}},
  };
  for (const std::vector<Tag> & tags : cases) {
    const std::vector<unsigned char> bytes = profile_of(tags, element);
    GCOL_ICC_Profile * p = nullptr;
    EXPECT_EQ(
        gcol_icc_parse(nullptr, nullptr, bytes.data(), bytes.size(), &p),
        GCOL_ERR_CORRUPT);
    EXPECT_EQ(p, nullptr);
  }
}

/* A parametric curve whose base is negative, to a fractional power. */
TEST(IccHostile, NegativeCurveBaseIsNotNan) {
  std::vector<unsigned char> t(400, 0);
  std::memcpy(t.data(), "mAB ", 4);
  t[8] = 3;
  t[9] = 3;
  put32(t, 12, 32);  /* B curves: three identities. */
  put32(t, 24, 108); /* CLUT. */
  put32(t, 28, 300); /* A curves. */
  for (int i = 0; i < 3; i++) {
    std::memcpy(&t[32 + 12 * i], "curv", 4);
    t[108 + i] = 2;
    unsigned char * a = &t[300 + 32 * i];
    std::memcpy(a, "para", 4);
    a[9] = 3;                        /* (aX+b)^g for X >= d, else cX. */
    put32(t, 312 + 32 * i, 0x18000); /* g = 1.5 */
    put32(t, 316 + 32 * i, 0xFFFF0000u); /* a = -1; b, c and d are 0. */
  }
  t[124] = 1; /* One byte a sample. */
  for (int i = 0; i < 24; i++) {
    t[128 + i] = (unsigned char)(i * 10);
  }
  const std::vector<unsigned char> bytes =
      profile_of({{"A2B0", 256, (uint32_t)t.size()}}, t);
  GCOL_ICC_Profile * p = nullptr;
  ASSERT_EQ(gcol_icc_parse(nullptr, nullptr, bytes.data(), bytes.size(), &p),
      GCOL_OK);
  const GCOL_Color_Info dst = linear_srgb_info();
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, p, &dst,
                GCOL_INTENT_PERCEPTUAL, 0, GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_OK);
  const unsigned char in[3] = {128, 128, 128};
  double out[3];
  ASSERT_EQ(gcol_transform_apply(x, &kByte3, in, &kFloat3, out, 1), GCOL_OK);
  for (int i = 0; i < 3; i++) {
    EXPECT_TRUE(std::isfinite(out[i])) << i;
  }
  gcol_transform_free(x);
  gcol_icc_free(p);
}

/* NaN reaches the integer conversions: the sanitizer build is what judges. */
TEST(IccHostile, NanSamplesGiveBlackBytes) {
  const GCOL_Color_Info info = linear_srgb_info();
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &info, &info,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
      GCOL_OK);
  const double in[3] = {NAN, NAN, NAN};
  unsigned char out[3] = {9, 9, 9};
  ASSERT_EQ(gcol_transform_apply(x, &kFloat3, in, &kByte3, out, 1), GCOL_OK);
  EXPECT_EQ(out[0] + out[1] + out[2], 0);
  gcol_transform_free(x);

  GCOL_ICC_Profile * p = parse_named("rgb_mab.icc");
  ASSERT_NE(p, nullptr);
  ASSERT_EQ(gcol_transform_create_icc(nullptr, p, &info,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, GCOL_TRANSFORM_TETRAHEDRAL,
                GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_OK);
  ASSERT_EQ(gcol_transform_apply(x, &kFloat3, in, &kByte3, out, 1), GCOL_OK);
  gcol_transform_free(x);
  gcol_icc_free(p);
}

TEST(IccHostile, DataSpacesNoLayoutStatesAreRefused) {
  const GCOL_Color_Info info = linear_srgb_info();
  for (const char * space : {"YCbr", "HSV ", "XYZ ", "3CLR", "4CLR"}) {
    for (const char * file : {"rgb_lab_mft2.icc", "cmyk_abs.icc"}) {
      std::vector<unsigned char> bytes = load_file(icc_path(file));
      ASSERT_FALSE(bytes.empty());
      /* The channel counts have to stay those of the file's tables. */
      std::memcpy(&bytes[16], space, 4);
      GCOL_ICC_Profile * p = nullptr;
      ASSERT_EQ(
          gcol_icc_parse(nullptr, nullptr, bytes.data(), bytes.size(), &p),
          GCOL_OK)
          << file << " " << space;
      GCOL_Transform * x = nullptr;
      EXPECT_EQ(gcol_transform_create_icc(nullptr, p, &info,
                    GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                    GCOL_CMYK_POLARITY_INK, &x),
          GCOL_ERR_UNSUPPORTED)
          << file << " " << space;
      EXPECT_EQ(gcol_transform_create_to_icc(nullptr, &info, p,
                    GCOL_INTENT_RELATIVE_COLORIMETRIC, 0,
                    GCOL_CMYK_POLARITY_INK, &x),
          GCOL_ERR_UNSUPPORTED)
          << file << " " << space;
      gcol_icc_free(p);
    }
  }
}

TEST(IccLut, BpcKeepsWhiteWhenTheMediaWhiteIsNotD50) {
  std::vector<unsigned char> bytes = load_file(icc_path("cmyk_abs.icc"));
  ASSERT_FALSE(bytes.empty());
  const size_t wtpt = tag_at(bytes, "wtpt");
  ASSERT_NE(wtpt, 0u);
  put32(bytes, wtpt + 8, (uint32_t)(0.70 * 65536));
  put32(bytes, wtpt + 12, (uint32_t)(0.73 * 65536));
  put32(bytes, wtpt + 16, (uint32_t)(0.60 * 65536));
  GCOL_ICC_Profile * p = nullptr;
  ASSERT_EQ(gcol_icc_parse(nullptr, nullptr, bytes.data(), bytes.size(), &p),
      GCOL_OK);
  const GCOL_Color_Info dst = linear_srgb_info();
  const GCOL_Sample_Layout cmyk = {GCOL_SAMPLE_FLOAT64, 4, GCOL_PIXEL_CMYK};
  const double paper[4] = {0, 0, 0, 0};
  const GCOL_Rendering_Intent intents[] = {
      GCOL_INTENT_RELATIVE_COLORIMETRIC, GCOL_INTENT_ABSOLUTE_COLORIMETRIC};
  for (const GCOL_Rendering_Intent intent : intents) {
    double out[2][3];
    for (int bpc = 0; bpc < 2; bpc++) {
      GCOL_Transform * x = nullptr;
      ASSERT_EQ(gcol_transform_create_icc(nullptr, p, &dst, intent,
                    bpc ? GCOL_TRANSFORM_BPC : 0u,
                    GCOL_CMYK_POLARITY_REFLECTION, &x),
          GCOL_OK);
      ASSERT_EQ(gcol_transform_apply(x, &cmyk, paper, &kFloat3, out[bpc], 1),
          GCOL_OK);
      gcol_transform_free(x);
    }
    for (int i = 0; i < 3; i++) {
      EXPECT_NEAR(out[1][i], out[0][i], 2e-3) << intent << " " << i;
    }
  }
  gcol_icc_free(p);
}

TEST(IccParse, DescriptionIsUtf8) {
  std::vector<unsigned char> bytes = load_file(icc_path("srgb_g22.icc"));
  ASSERT_FALSE(bytes.empty());
  const size_t desc = tag_at(bytes, "desc");
  ASSERT_NE(desc, 0u);
  bytes[desc + 12] = 0xA9; /* A Latin-1 copyright sign for the 'G'. */
  GCOL_ICC_Profile * p = nullptr;
  ASSERT_EQ(gcol_icc_parse(nullptr, nullptr, bytes.data(), bytes.size(), &p),
      GCOL_OK);
  const char * text = gcol_icc_description(p);
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(std::string(text).substr(0, 7), "\xEF\xBF\xBDhoti");
  gcol_icc_free(p);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
