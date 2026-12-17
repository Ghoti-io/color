/**
 * @file
 *
 * H.273 coding-independent code points → GCOL_Color_Info.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"

#include <ghoti.io/color/cicp.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/math.h>

#include <cmath>

TEST(Cicp, SrgbPair) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(1u, 13u, &info));
  EXPECT_EQ(gcol_gamut_identify(&info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_SRGB);
  EXPECT_EQ(info.transfer, GCOL_TRANSFER_SRGB);
  EXPECT_EQ(info.reference, GCOL_REFERENCE_DISPLAY);
  EXPECT_EQ(info.sample_scale, GCOL_SAMPLE_SCALE_RELATIVE);
}

TEST(Cicp, Bt2020Pq) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(9u, 16u, &info));
  EXPECT_EQ(gcol_gamut_identify(&info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_BT2020);
  EXPECT_EQ(info.transfer, GCOL_TRANSFER_PQ);
  EXPECT_EQ(info.reference, GCOL_REFERENCE_DISPLAY);
  EXPECT_EQ(info.sample_scale, GCOL_SAMPLE_SCALE_ABSOLUTE);
  EXPECT_NEAR(info.white_luminance, 10000.0, 1e-9);
}

TEST(Cicp, DisplayP3AndLinear) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(12u, 8u, &info));
  EXPECT_EQ(gcol_gamut_identify(&info.gamut, GCOL_GAMUT_TOLERANCE_DEFAULT),
      GCOL_PRIMARIES_DISPLAY_P3);
  EXPECT_EQ(info.transfer, GCOL_TRANSFER_LINEAR);
}

TEST(Cicp, Bt709ParametricTerms) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(1u, 1u, &info));
  EXPECT_EQ(info.transfer, GCOL_TRANSFER_PARAMETRIC);
  EXPECT_NEAR(info.transfer_params[0], 1.0 / 0.45, 1e-12);
  // H.273 8.2: alpha = 1.099296826809442..., beta = 0.018053968510807...
  EXPECT_NEAR(info.transfer_params[1], 1.0 / 1.099296826809442, 1e-12);
  EXPECT_NEAR(info.transfer_params[4], 4.5 * 0.018053968510807, 1e-12);
}

// H.273 Table 2, typed here a second time from the table: green, blue, red,
// white, as it prints them.
TEST(Cicp, EveryColourPrimaries) {
  struct Row {
    unsigned code;
    double gx, gy, bx, by, rx, ry, wx, wy;
  };
  const Row rows[] = {
      {1u, .300, .600, .150, .060, .640, .330, .3127, .3290},
      {4u, .21, .71, .14, .08, .67, .33, .310, .316},
      {5u, .29, .60, .15, .06, .64, .33, .3127, .3290},
      {6u, .310, .595, .155, .070, .630, .340, .3127, .3290},
      {7u, .310, .595, .155, .070, .630, .340, .3127, .3290},
      {8u, .243, .692, .145, .049, .681, .319, .310, .316},
      {9u, .170, .797, .131, .046, .708, .292, .3127, .3290},
      {10u, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 1.0 / 3.0, 1.0 / 3.0},
      {11u, .265, .690, .150, .060, .680, .320, .314, .351},
      {12u, .265, .690, .150, .060, .680, .320, .3127, .3290},
      {22u, .295, .605, .155, .077, .630, .340, .3127, .3290},
  };
  unsigned seen = 0u;
  for (unsigned code = 0u; code < 256u; code++) {
    GCOL_Color_Info info;
    gcol_color_info_default(&info);
    const bool said = gcol_cicp_to_color_info(code, 2u, &info);
    const Row * row = nullptr;
    for (const Row & r : rows) {
      if (r.code == code) {
        row = &r;
      }
    }
    ASSERT_EQ(said, row != nullptr) << code;
    ASSERT_EQ(info.primaries_stated, row != nullptr) << code;
    ASSERT_EQ(info.white_stated, row != nullptr) << code;
    if (!row) {
      continue;
    }
    seen++;
    EXPECT_DOUBLE_EQ(info.gamut.green.x, row->gx) << code;
    EXPECT_DOUBLE_EQ(info.gamut.green.y, row->gy) << code;
    EXPECT_DOUBLE_EQ(info.gamut.blue.x, row->bx) << code;
    EXPECT_DOUBLE_EQ(info.gamut.blue.y, row->by) << code;
    EXPECT_DOUBLE_EQ(info.gamut.red.x, row->rx) << code;
    EXPECT_DOUBLE_EQ(info.gamut.red.y, row->ry) << code;
    EXPECT_DOUBLE_EQ(info.gamut.white.x, row->wx) << code;
    EXPECT_DOUBLE_EQ(info.gamut.white.y, row->wy) << code;

    // And back: 7 is 6's numbers, so 6 is the answer for both.
    unsigned p = 0u, t = 0u;
    ASSERT_TRUE(gcol_color_info_to_cicp(&info, &p, &t)) << code;
    EXPECT_EQ(p, code == 7u ? 6u : code);
    EXPECT_EQ(t, 2u);
    double m[9];
    EXPECT_EQ(gcol_gamut_to_xyz(&info.gamut, m), GCOL_OK) << code;
  }
  EXPECT_EQ(seen, 11u);
}

// Primaries 10 are CIE XYZ under the equal-energy white, so their matrix is
// the identity.
TEST(Cicp, XyzPrimariesAreTheIdentity) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(10u, 8u, &info));
  double m[9];
  ASSERT_EQ(gcol_gamut_to_xyz(&info.gamut, m), GCOL_OK);
  for (int i = 0; i < 9; i++) {
    EXPECT_NEAR(m[i], i % 4 == 0 ? 1.0 : 0.0, 1e-12) << i;
  }
}

TEST(Cicp, EveryTransferCharacteristics) {
  for (unsigned code = 0u; code < 256u; code++) {
    GCOL_Color_Info info;
    gcol_color_info_default(&info);
    const bool assigned = code == 1u || (code >= 4u && code <= 18u);
    ASSERT_EQ(gcol_cicp_to_color_info(2u, code, &info), assigned) << code;
    ASSERT_EQ(info.transfer != GCOL_TRANSFER_UNKNOWN, assigned) << code;
    if (!assigned) {
      continue;
    }
    unsigned p = 0u, t = 0u;
    ASSERT_TRUE(gcol_color_info_to_cicp(&info, &p, &t)) << code;
    EXPECT_EQ(p, 2u);
    const bool bt709 = code == 6u || code == 11u || code == 14u || code == 15u;
    EXPECT_EQ(t, bt709 ? 1u : code);
  }
}

// Each curve against H.273 Table 3's own direction: encode a linear value by
// the formula there, and the library's curve must give it back.
TEST(Cicp, CurvesAreTheTables) {
  const auto oetf = [](double alpha, double beta, double slope, double L) {
    return L >= beta ? alpha * std::pow(L, 0.45) - (alpha - 1.0) : slope * L;
  };
  const double a = 1.099296826809442, b = 0.018053968510807;
  const double a7 = 1.111572195921731, b7 = 0.022821585529445;
  struct Case {
    unsigned code;
    double L, V;
  };
  const Case cases[] = {
      {1u, 0.5, oetf(a, b, 4.5, 0.5)}, {1u, 0.01, 0.045},
      {7u, 0.5, oetf(a7, b7, 4.0, 0.5)}, {7u, 0.01, 0.04},
      {9u, 0.01, 0.0}, {9u, 0.1, 0.5}, {9u, 1.0, 1.0},
      {10u, 0.1, 0.6}, {10u, 1.0, 1.0},
      {12u, 0.5, oetf(a, b, 4.5, 0.5)}, {12u, -0.001, -0.0045},
      {12u, -0.2, -(a * std::pow(0.8, 0.45) - (a - 1.0)) / 4.0},
      {12u, 1.3, oetf(a, b, 4.5, 1.3)},
      {17u, 0.5, std::pow(48.0 * 0.5 / 52.37, 1.0 / 2.6)},
  };
  for (const Case & c : cases) {
    GCOL_Color_Info info;
    gcol_color_info_default(&info);
    ASSERT_TRUE(gcol_cicp_to_color_info(2u, c.code, &info));
    // 17's linear value is Lo, on a scale where full scale is 52.37/48.
    const double linear = c.code == 17u ? c.L * 48.0 / 52.37 : c.L;
    EXPECT_NEAR(gcol_transfer_encode(&info, linear), c.V, 1e-9)
        << c.code << " " << c.L;
    if (c.code != 9u || c.V > 0.0) {
      EXPECT_NEAR(gcol_transfer_decode(&info, c.V), linear, 1e-9)
          << c.code << " " << c.L;
    }
  }
  // The two segments meet: no step at beta or at -beta/4.
  GCOL_Color_Info ext;
  gcol_color_info_default(&ext);
  ASSERT_TRUE(gcol_cicp_to_color_info(2u, 12u, &ext));
  for (double L : {b, -b / 4.0}) {
    EXPECT_NEAR(gcol_transfer_encode(&ext, L - 1e-12),
        gcol_transfer_encode(&ext, L + 1e-12), 1e-9);
  }
}

TEST(Cicp, St428IsAbsolute) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(10u, 17u, &info));
  EXPECT_EQ(info.sample_scale, GCOL_SAMPLE_SCALE_ABSOLUTE);
  EXPECT_NEAR(info.white_luminance, 52.37, 1e-12);
  unsigned p = 0u, t = 0u;
  info.sample_scale = GCOL_SAMPLE_SCALE_RELATIVE;
  // A relative 2.6 power has no code point; 4 and 5 are 2.2 and 2.8.
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t));
}

TEST(Cicp, InverseTakesTheRoundedConstantsToo) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  info.transfer = GCOL_TRANSFER_PARAMETRIC;
  const double terms[GCOL_TRANSFER_PARAM_COUNT] = {
      1.0 / 0.45, 1.0 / 1.099, 0.099 / 1.099, 1.0 / 4.5, 0.081, 0.0, 0.0};
  for (int i = 0; i < GCOL_TRANSFER_PARAM_COUNT; i++) {
    info.transfer_params[i] = terms[i];
  }
  unsigned p = 0u, t = 0u;
  ASSERT_TRUE(gcol_color_info_to_cicp(&info, &p, &t));
  EXPECT_EQ(t, 1u);
  info.transfer_params[1] = 1.0 / 1.1115;
  info.transfer_params[2] = 0.1115 / 1.1115;
  info.transfer_params[3] = 0.25;
  info.transfer_params[4] = 4.0 * 0.0228;
  ASSERT_TRUE(gcol_color_info_to_cicp(&info, &p, &t));
  EXPECT_EQ(t, 7u);
  info.transfer_params[0] = 2.0;
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t));
}

TEST(Cicp, InverseRefusesWhatNoCodeStates) {
  GCOL_Color_Info info;
  unsigned p = 99u, t = 99u;
  gcol_color_info_default(&info);
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t)); // Nothing stated.
  ASSERT_TRUE(gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_ADOBE_RGB));
  info.transfer = GCOL_TRANSFER_SRGB;
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t)); // No such gamut.
  ASSERT_TRUE(gcol_color_info_set_gamut(&info, GCOL_PRIMARIES_SRGB));
  info.primaries_stated = false;
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t)); // A white alone.
  info.primaries_stated = true;
  info.transfer = GCOL_TRANSFER_BT1886;
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t));
  info.transfer = GCOL_TRANSFER_PER_CHANNEL;
  for (int c = 0; c < 3; c++) {
    info.channel_curves[c].transfer = GCOL_TRANSFER_SRGB;
  }
  info.channel_curves[2].transfer = GCOL_TRANSFER_LINEAR;
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t));
  EXPECT_EQ(p, 99u);
  EXPECT_EQ(t, 99u);
  info.channel_curves[2].transfer = GCOL_TRANSFER_SRGB;
  ASSERT_TRUE(gcol_color_info_to_cicp(&info, &p, &t)); // Three of one curve.
  EXPECT_EQ(p, 1u);
  EXPECT_EQ(t, 13u);
  EXPECT_FALSE(gcol_color_info_to_cicp(nullptr, &p, &t));
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, nullptr, &t));
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, nullptr));
}

// Primaries with no white are a named space's, under its white; P3's name is
// Display P3's, so they are 12 and not 11.
TEST(Cicp, InverseOfPrimariesWithNoWhite) {
  GCOL_Color_Info info;
  gcol_color_info_default(&info);
  ASSERT_TRUE(gcol_cicp_to_color_info(11u, 2u, &info));
  info.white_stated = false;
  unsigned p = 0u, t = 0u;
  ASSERT_TRUE(gcol_color_info_to_cicp(&info, &p, &t));
  EXPECT_EQ(p, 12u);
  ASSERT_TRUE(gcol_cicp_to_color_info(5u, 2u, &info));
  info.white_stated = false;
  EXPECT_FALSE(gcol_color_info_to_cicp(&info, &p, &t)); // Names no space.
}

TEST(Cicp, NullOutRefused) {
  EXPECT_FALSE(gcol_cicp_to_color_info(1u, 13u, nullptr));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
