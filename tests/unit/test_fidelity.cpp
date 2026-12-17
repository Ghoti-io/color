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
 * That what is written, read and transformed is what was asked: ICC profiles
 * for every curve and gamut, per-channel and sampled curves, chromaticities
 * with a negative y, refused arguments, and samples below zero.
 */

#include <ghoti.io/color/cicp.h>
#include <ghoti.io/color/color.h>
#include <ghoti.io/color/icc.h>
#include <ghoti.io/color/math.h>
#include <ghoti.io/color/transform.h>

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

typedef std::vector<unsigned char> Bytes;

GCOL_Color_Info rgb(GCOL_Primaries p, GCOL_Transfer t) {
  GCOL_Color_Info i;
  gcol_color_info_default(&i);
  EXPECT_TRUE(gcol_color_info_set_gamut(&i, p));
  i.transfer = t;
  if (t == GCOL_TRANSFER_GAMMA) {
    i.gamma_value = 2.2;
  }
  return i;
}

/** BT.709's OETF inverted, as H.273 code 1 states it. */
GCOL_Color_Info bt709() {
  GCOL_Color_Info i;
  gcol_color_info_default(&i);
  EXPECT_TRUE(gcol_cicp_to_color_info(1u, 1u, &i));
  return i;
}

GCOL_Color_Info custom(double rx, double ry, double gx, double gy, double bx,
    double by, double wx, double wy) {
  GCOL_Color_Info i = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA);
  i.gamut.red = {rx, ry};
  i.gamut.green = {gx, gy};
  i.gamut.blue = {bx, by};
  i.gamut.white = {wx, wy};
  return i;
}

GCOL_Color_Info ap0() {
  return custom(0.7347, 0.2653, 0.0, 1.0, 0.0001, -0.0770, 0.32168, 0.33767);
}

Bytes write(const GCOL_Color_Info & info, uint32_t flags = 0) {
  void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(gcol_icc_write(nullptr, &info, flags, &p, &n), GCOL_OK);
  if (!p) {
    return Bytes();
  }
  Bytes out(static_cast<unsigned char *>(p),
      static_cast<unsigned char *>(p) + n);
  gcol_icc_bytes_free(nullptr, p);
  return out;
}

struct Profile {
  GCOL_ICC_Profile * p = nullptr;
  explicit Profile(const Bytes & b) {
    EXPECT_EQ(
        gcol_icc_parse(nullptr, nullptr, b.data(), b.size(), &p), GCOL_OK);
  }
  ~Profile() { gcol_icc_free(p); }
  GCOL_Color_Info info() const {
    GCOL_Color_Info i;
    gcol_color_info_default(&i);
    EXPECT_EQ(gcol_icc_to_color_info(p, &i), GCOL_OK);
    return i;
  }
};

uint32_t be32(const Bytes & b, size_t at) {
  return ((uint32_t)b[at] << 24) | ((uint32_t)b[at + 1] << 16) |
      ((uint32_t)b[at + 2] << 8) | b[at + 3];
}

void set32(Bytes & b, size_t at, uint32_t v) {
  b[at] = (unsigned char)(v >> 24);
  b[at + 1] = (unsigned char)(v >> 16);
  b[at + 2] = (unsigned char)(v >> 8);
  b[at + 3] = (unsigned char)v;
}

/** The tag-table entry of @p sig, or 0. */
size_t entry(const Bytes & b, const char * sig) {
  for (uint32_t i = 0; i < be32(b, 128); i++) {
    const size_t at = 132 + 12 * (size_t)i;
    if (std::memcmp(&b[at], sig, 4) == 0) {
      return at;
    }
  }
  return 0;
}

double s15(const Bytes & b, size_t at) {
  return (double)(int32_t)be32(b, at) / 65536.0;
}

void expect_gamut(const GCOL_Gamut & got, const GCOL_Gamut & want,
    double tol) {
  const GCOL_Chromaticity * g[4] = {
      &got.red, &got.green, &got.blue, &got.white};
  const GCOL_Chromaticity * w[4] = {
      &want.red, &want.green, &want.blue, &want.white};
  for (int i = 0; i < 4; i++) {
    EXPECT_NEAR(g[i]->x, w[i]->x, tol) << "point " << i;
    EXPECT_NEAR(g[i]->y, w[i]->y, tol) << "point " << i;
  }
}

void expect_same_curve(const GCOL_Color_Info & got,
    const GCOL_Color_Info & want, double tol) {
  for (int i = 0; i <= 64; i++) {
    const double x = i / 64.0;
    EXPECT_NEAR(gcol_transfer_decode(&got, x), gcol_transfer_decode(&want, x),
        tol)
        << "at " << x;
  }
}

/** One float RGB pixel through a transform. */
void convert(const GCOL_Color_Info & src, const GCOL_Color_Info & dst,
    uint32_t flags, const float in[3], float out[3]) {
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create(nullptr, &src, &dst,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, flags, &x),
      GCOL_OK);
  const GCOL_Sample_Layout l = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  EXPECT_EQ(gcol_transform_apply(x, &l, in, &l, out, 1), GCOL_OK);
  gcol_transform_free(x);
}

} // namespace

/* ---- writing ------------------------------------------------------------ */

TEST(IccWrite, ColorantsAreTheGamutAdaptedToD50) {
  /* sRGB's colorants as published for a D50 profile connection space. */
  const Bytes b = write(rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB));
  const double want[3][3] = {{0.43607, 0.22249, 0.01392},
      {0.38515, 0.71687, 0.09710}, {0.14307, 0.06061, 0.71410}};
  const char * sig[3] = {"rXYZ", "gXYZ", "bXYZ"};
  for (int c = 0; c < 3; c++) {
    const size_t e = entry(b, sig[c]);
    ASSERT_NE(e, 0u);
    for (int i = 0; i < 3; i++) {
      EXPECT_NEAR(s15(b, be32(b, e + 4) + 8 + 4 * i), want[c][i], 2e-4)
          << sig[c] << " " << i;
    }
  }
}

TEST(IccWrite, EveryGamutIsWritten) {
  std::vector<GCOL_Color_Info> gamuts;
  for (int p = 1; p < (int)GCOL_PRIMARIES_COUNT; p++) {
    gamuts.push_back(rgb((GCOL_Primaries)p, GCOL_TRANSFER_GAMMA));
  }
  /* No name: P3 primaries under a D60-like white, and ACES AP0. */
  gamuts.push_back(
      custom(0.68, 0.32, 0.265, 0.69, 0.15, 0.06, 0.32168, 0.33767));
  gamuts.push_back(ap0());
  for (const GCOL_Color_Info & want : gamuts) {
    const Bytes b = write(want);
    ASSERT_GT(b.size(), 128u);
    const Profile p(b);
    const GCOL_Color_Info got = p.info();
    EXPECT_TRUE(got.primaries_stated);
    expect_gamut(got.gamut, want.gamut, 1e-4);
  }
}

TEST(IccWrite, EveryTransferReadsBackAsAsked) {
  struct Case {
    GCOL_Color_Info want;
    GCOL_Transfer reads;
  };
  GCOL_Color_Info g24 = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA);
  g24.gamma_value = 2.4;
  GCOL_Color_Info lifted = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_BT1886);
  lifted.white_luminance = 100.0;
  lifted.black_luminance = 0.1;
  const std::vector<Case> cases = {
      {rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB), GCOL_TRANSFER_SRGB},
      {rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR), GCOL_TRANSFER_LINEAR},
      {rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA), GCOL_TRANSFER_GAMMA},
      {g24, GCOL_TRANSFER_GAMMA},
      {bt709(), GCOL_TRANSFER_PARAMETRIC},
      /* With no black BT.1886 is the 2.4 power, and reads as one. */
      {rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_BT1886), GCOL_TRANSFER_GAMMA},
      {lifted, GCOL_TRANSFER_PARAMETRIC},
      {rgb(GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_PQ), GCOL_TRANSFER_PQ},
      {rgb(GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_HLG), GCOL_TRANSFER_HLG},
  };
  for (const Case & c : cases) {
    const Profile p(write(c.want));
    const GCOL_Color_Info got = p.info();
    EXPECT_EQ(got.transfer, c.reads) << "asked " << (int)c.want.transfer;
    expect_same_curve(got, c.want, 2e-4);

    /* Version 2 has no name for some of these, and states them anyway. */
    const Bytes v2 = write(c.want, GCOL_ICC_WRITE_V2);
    EXPECT_EQ(be32(v2, 8), 0x02100000u);
    const Profile p2(v2);
    const GCOL_Color_Info got2 = p2.info();
    expect_same_curve(got2, c.want, 2e-3);
  }
}

// The curves only cicp names are tables, and are read back as themselves.
TEST(IccWrite, CicpNamesTheTabulatedCurves) {
  const struct {
    unsigned code;
    GCOL_Transfer transfer;
  } cases[] = {{9u, GCOL_TRANSFER_LOG100}, {10u, GCOL_TRANSFER_LOG316},
      {12u, GCOL_TRANSFER_BT1361}};
  for (const auto & c : cases) {
    GCOL_Color_Info want;
    gcol_color_info_default(&want);
    ASSERT_TRUE(gcol_cicp_to_color_info(5u, c.code, &want));
    const Bytes b = write(want);
    const Profile p(b);
    uint8_t cicp[4] = {0, 0, 0, 0};
    ASSERT_EQ(gcol_icc_cicp(p.p, cicp), GCOL_OK) << c.code;
    EXPECT_EQ(cicp[0], 5);
    EXPECT_EQ(cicp[1], c.code);
    EXPECT_EQ(p.info().transfer, c.transfer) << c.code;
    /* A gray profile has no cicp, and keeps the table. */
    const Bytes gray = write(want, GCOL_ICC_WRITE_GRAY);
    EXPECT_EQ(be32(gray, 8), 0x02100000u) << c.code;
    EXPECT_EQ(Profile(gray).info().transfer, GCOL_TRANSFER_SAMPLED) << c.code;
  }
  /* A gamut no code point names is "unspecified" beside a named curve. */
  GCOL_Color_Info adobe = rgb(GCOL_PRIMARIES_ADOBE_RGB, GCOL_TRANSFER_PQ);
  const Profile p(write(adobe));
  uint8_t cicp[4] = {0, 0, 0, 0};
  ASSERT_EQ(gcol_icc_cicp(p.p, cicp), GCOL_OK);
  EXPECT_EQ(cicp[0], 2);
  EXPECT_EQ(cicp[1], 16);
}

TEST(IccWrite, CicpNamesHdrAndBt709) {
  const Profile pq(write(rgb(GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_PQ)));
  uint8_t cicp[4] = {0, 0, 0, 0};
  ASSERT_EQ(gcol_icc_cicp(pq.p, cicp), GCOL_OK);
  EXPECT_EQ(cicp[0], 9);
  EXPECT_EQ(cicp[1], 16);
  EXPECT_EQ(cicp[2], 0);
  EXPECT_EQ(cicp[3], 1);
  EXPECT_EQ(pq.info().sample_scale, GCOL_SAMPLE_SCALE_ABSOLUTE);
  EXPECT_NEAR(pq.info().white_luminance, 10000.0, 0.01);
  EXPECT_EQ(gcol_icc_version(pq.p), 0x04400000u);

  const Profile video(write(bt709()));
  ASSERT_EQ(gcol_icc_cicp(video.p, cicp), GCOL_OK);
  EXPECT_EQ(cicp[0], 1);
  EXPECT_EQ(cicp[1], 1);

  const Profile plain(write(rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB)));
  EXPECT_EQ(gcol_icc_cicp(plain.p, cicp), GCOL_ERR_UNSUPPORTED);
}

TEST(IccRead, CurvesThatAreNotWhatCicpNamesWin) {
  Bytes b = write(rgb(GCOL_PRIMARIES_BT2020, GCOL_TRANSFER_PQ));
  const size_t e = entry(b, "cicp");
  ASSERT_NE(e, 0u);
  b[be32(b, e + 4) + 9] = 18; /* Claim HLG over a PQ table. */
  const Profile p(b);
  EXPECT_EQ(p.info().transfer, GCOL_TRANSFER_SAMPLED);
  uint8_t cicp[4] = {0, 0, 0, 0};
  ASSERT_EQ(gcol_icc_cicp(p.p, cicp), GCOL_OK);
  EXPECT_EQ(cicp[1], 18);
}

TEST(IccWrite, HeaderAndDescription) {
  const GCOL_Color_Info info = bt709();
  const Bytes plain = write(info);
  const Bytes embedded = write(info, GCOL_ICC_WRITE_EMBEDDED);
  EXPECT_EQ(be32(plain, 44), 0u);
  EXPECT_EQ(be32(embedded, 44), 1u);
  /* The profile ID leaves the flags out, so it is the same for both. */
  EXPECT_EQ(std::memcmp(&plain[84], &embedded[84], 16), 0);
  const Profile p(plain);
  unsigned char id[16];
  ASSERT_EQ(gcol_icc_profile_id(p.p, id), GCOL_OK);
  EXPECT_EQ(std::memcmp(id, &plain[84], 16), 0);
  ASSERT_NE(gcol_icc_description(p.p), nullptr);
  EXPECT_STREQ(gcol_icc_description(p.p), "sRGB, parametric curve");
}

TEST(IccWrite, Gray) {
  GCOL_Color_Info info = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA);
  info.primaries_stated = false;
  const Profile p(write(info, GCOL_ICC_WRITE_GRAY));
  EXPECT_EQ(gcol_icc_data_space(p.p), 0x47524159u); /* 'GRAY' */
  const GCOL_Color_Info got = p.info();
  EXPECT_EQ(got.transfer, GCOL_TRANSFER_GAMMA);
  EXPECT_NEAR(got.gamut.white.x, info.gamut.white.x, 1e-4);
  EXPECT_NEAR(got.gamut.white.y, info.gamut.white.y, 1e-4);
}

TEST(IccWrite, WhatCannotBeStatedIsAnError) {
  GCOL_Color_Info info = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_UNKNOWN);
  void * p = &info;
  size_t n = 7;
  EXPECT_EQ(gcol_icc_write(nullptr, &info, 0, &p, &n), GCOL_ERR_INVALID);
  EXPECT_EQ(p, nullptr);
  EXPECT_EQ(n, 0u);
  info.transfer = GCOL_TRANSFER_SRGB;
  EXPECT_EQ(gcol_icc_write(nullptr, &info, 128, &p, &n), GCOL_ERR_INVALID);
  EXPECT_EQ(gcol_icc_write(nullptr, nullptr, 0, &p, &n), GCOL_ERR_INVALID);
  info.primaries_stated = false;
  EXPECT_EQ(gcol_icc_write(nullptr, &info, 0, &p, &n), GCOL_ERR_INVALID);
  info = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA);
  info.gamma_value = 0.0;
  EXPECT_EQ(gcol_icc_write(nullptr, &info, 0, &p, &n), GCOL_ERR_INVALID);
  info.gamma_value = 300.0; /* u8Fixed8 stops short of 256. */
  EXPECT_EQ(gcol_icc_write(nullptr, &info, GCOL_ICC_WRITE_V2, &p, &n),
      GCOL_ERR_UNSUPPORTED);
}

/* ---- reading ------------------------------------------------------------ */

TEST(IccRead, VersionTwoWhiteIsAdaptedBack) {
  /* A version 2 display profile without chad, holding its own white in wtpt,
   * as many do. */
  const GCOL_Color_Info want =
      custom(0.68, 0.32, 0.265, 0.69, 0.15, 0.06, 0.3127, 0.3290);
  Bytes b = write(want, GCOL_ICC_WRITE_V2);
  const size_t chad = entry(b, "chad");
  const size_t wtpt = entry(b, "wtpt");
  ASSERT_NE(chad, 0u);
  ASSERT_NE(wtpt, 0u);
  std::memcpy(&b[chad], "xxxx", 4);
  const size_t at = be32(b, wtpt + 4) + 8;
  set32(b, at, (uint32_t)(0.95045 * 65536 + 0.5));
  set32(b, at + 4, 65536u);
  set32(b, at + 8, (uint32_t)(1.08905 * 65536 + 0.5));
  const Profile p(b);
  expect_gamut(p.info().gamut, want.gamut, 2e-4);
}

TEST(IccRead, ATagOutsideTheFileIsCorrupt) {
  const Bytes good = write(rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB));
  for (const char * sig : {"rXYZ", "rTRC", "wtpt", "chad", "desc"}) {
    Bytes b = good;
    const size_t e = entry(b, sig);
    ASSERT_NE(e, 0u) << sig;
    set32(b, e + 4, 0xFFFFFFF0u); /* Offset plus size wraps 32 bits. */
    GCOL_ICC_Profile * p = nullptr;
    EXPECT_EQ(gcol_icc_parse(nullptr, nullptr, b.data(), b.size(), &p),
        GCOL_ERR_CORRUPT)
        << sig;
    gcol_icc_free(p);
  }
}

/* ---- per-channel and sampled curves ------------------------------------- */

TEST(Curves, EachChannelKeepsItsOwn) {
  GCOL_Color_Info want =
      rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_PER_CHANNEL);
  const double g[3] = {1.8, 2.2, 2.6};
  for (int c = 0; c < 3; c++) {
    want.channel_curves[c].transfer = GCOL_TRANSFER_GAMMA;
    want.channel_curves[c].gamma_value = g[c];
  }
  const Profile p(write(want));
  const GCOL_Color_Info got = p.info();
  ASSERT_EQ(got.transfer, GCOL_TRANSFER_PER_CHANNEL);
  for (unsigned c = 0; c < 3; c++) {
    EXPECT_NEAR(gcol_transfer_decode_channel(&got, c, 0.5),
        std::pow(0.5, g[c]), 1e-3);
  }
  EXPECT_TRUE(std::isnan(gcol_transfer_decode(&got, 0.5)));

  const GCOL_Color_Info linear =
      rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR);
  const float in[3] = {0.5f, 0.5f, 0.5f};
  float out[3];
  convert(got, linear, 0, in, out);
  for (int c = 0; c < 3; c++) {
    EXPECT_NEAR(out[c], std::pow(0.5, g[c]), 2e-3) << c;
  }
  const float light[3] = {0.25f, 0.25f, 0.25f};
  convert(linear, got, 0, light, out);
  for (int c = 0; c < 3; c++) {
    EXPECT_NEAR(out[c], std::pow(0.25, 1.0 / g[c]), 2e-3) << c;
  }
}

TEST(Curves, ASampledTableIsKeptAndUsed) {
  const uint16_t table[3] = {0, 10000, 65535};
  GCOL_Color_Info want = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SAMPLED);
  want.transfer_samples = table;
  want.transfer_sample_count = 3;
  GCOL_Transform * x = nullptr;
  const GCOL_Color_Info linear =
      rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR);
  {
    const Profile p(write(want));
    const GCOL_Color_Info got = p.info();
    ASSERT_EQ(got.transfer, GCOL_TRANSFER_SAMPLED);
    ASSERT_EQ(got.transfer_sample_count, 3u);
    EXPECT_EQ(got.transfer_samples[1], 10000);
    ASSERT_EQ(gcol_transform_create(nullptr, &got, &linear,
                  GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, &x),
        GCOL_OK);
  }
  /* The profile is gone; the transform has its own copy. */
  const GCOL_Sample_Layout l = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  const float in[3] = {0.25f, 0.5f, 0.75f};
  float out[3];
  EXPECT_EQ(gcol_transform_apply(x, &l, in, &l, out, 1), GCOL_OK);
  EXPECT_NEAR(out[0], 5000.0 / 65535.0, 1e-4);
  EXPECT_NEAR(out[1], 10000.0 / 65535.0, 1e-4);
  EXPECT_NEAR(out[2], (10000.0 + 65535.0) / 2.0 / 65535.0, 1e-4);
  gcol_transform_free(x);
}

TEST(Curves, ATableThatOnlyEndsLikeSrgbIsNotSrgb) {
  const uint16_t ramp[2] = {0, 65535};
  GCOL_Color_Info want = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SAMPLED);
  want.transfer_samples = ramp;
  want.transfer_sample_count = 2;
  const Profile p(write(want));
  const GCOL_Color_Info got = p.info();
  EXPECT_EQ(got.transfer, GCOL_TRANSFER_SAMPLED);
  EXPECT_NEAR(gcol_transfer_decode(&got, 0.5), 0.5, 1e-9);
}

TEST(Curves, FlatSegmentsInvertAsIccAnnexFSays) {
  const uint16_t rising[5] = {0, 0, 32768, 65535, 65535};
  const uint16_t falling[5] = {65535, 65535, 32768, 0, 0};
  GCOL_Curve c = {};
  c.transfer = GCOL_TRANSFER_SAMPLED;
  c.samples = rising;
  c.sample_count = 5;
  EXPECT_NEAR(gcol_curve_encode(&c, 0.0), 0.25, 1e-9);
  EXPECT_NEAR(gcol_curve_encode(&c, 1.0), 0.75, 1e-9);
  EXPECT_NEAR(gcol_curve_encode(&c, 32768.0 / 65535.0), 0.5, 1e-9);
  c.samples = falling;
  EXPECT_NEAR(gcol_curve_encode(&c, 1.0), 0.25, 1e-9);
  EXPECT_NEAR(gcol_curve_encode(&c, 0.0), 0.75, 1e-9);

  /* A transform inverts the same way. */
  GCOL_Color_Info dst = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SAMPLED);
  dst.transfer_samples = rising;
  dst.transfer_sample_count = 5;
  const float in[3] = {0.0f, 1.0f, 0.25f};
  float out[3];
  convert(rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR), dst, 0, in, out);
  EXPECT_NEAR(out[0], 0.25, 1e-4);
  EXPECT_NEAR(out[1], 0.75, 1e-4);
  EXPECT_NEAR(out[2], 0.375, 1e-4);
}

/* ---- chromaticities ----------------------------------------------------- */

TEST(Gamut, ANegativeYIsAChromaticity) {
  const GCOL_Color_Info i = ap0();
  double m[9];
  ASSERT_EQ(gcol_gamut_to_xyz(&i.gamut, m), GCOL_OK);
  /* SMPTE ST 2065-1's AP0 to XYZ. */
  const double want[9] = {0.9525523959, 0.0, 0.0000936786, 0.3439664498,
      0.7281660966, -0.0721325464, 0.0, 0.0, 1.0088251844};
  for (int k = 0; k < 9; k++) {
    EXPECT_NEAR(m[k], want[k], 1e-8) << k;
  }
  const float in[3] = {0.25f, 0.5f, 0.75f};
  float out[3];
  GCOL_Color_Info linear = ap0();
  linear.transfer = GCOL_TRANSFER_LINEAR;
  convert(linear, linear, 0, in, out);
  for (int c = 0; c < 3; c++) {
    EXPECT_NEAR(out[c], in[c], 1e-5);
  }
}

TEST(Gamut, SingularOnesAreRefused) {
  double m[9];
  const GCOL_Color_Info line =
      custom(0.2, 0.2, 0.3, 0.3, 0.4, 0.4, 0.3127, 0.3290);
  EXPECT_EQ(gcol_gamut_to_xyz(&line.gamut, m), GCOL_ERR_UNSUPPORTED);
  const GCOL_Color_Info edge =
      custom(0.6, 0.3, 0.2, 0.3, 0.15, 0.06, 0.4, 0.3);
  EXPECT_EQ(gcol_gamut_to_xyz(&edge.gamut, m), GCOL_ERR_UNSUPPORTED);
  const GCOL_Color_Info zero =
      custom(0.64, 0.33, 0.3, 0.6, 0.15, 0.06, 0.3127, 0.0);
  EXPECT_EQ(gcol_gamut_to_xyz(&zero.gamut, m), GCOL_ERR_INVALID);
}

/* ---- LUT profiles ------------------------------------------------------- */

namespace {

Bytes fixture(const char * name) {
  std::ifstream f(
      std::string(GCOL_TEST_DATA "/icc/") + name, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)),
      std::istreambuf_iterator<char>());
}

/** The D50 XYZ a profile's table gives @p device, read back out of a linear
 * sRGB destination. */
void lut_xyz(const char * name, const float device[3], uint32_t flags,
    double xyz[3]) {
  const Profile p(fixture(name));
  const GCOL_Color_Info lin =
      rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR);
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_icc(nullptr, p.p, &lin,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, flags,
                GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_OK);
  const GCOL_Sample_Layout l = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  float out[3];
  EXPECT_EQ(gcol_transform_apply(x, &l, device, &l, out, 1), GCOL_OK);
  gcol_transform_free(x);
  double m[9], a[9];
  const GCOL_Chromaticity d50 = {0.9642 / 2.7891, 1.0 / 2.7891};
  ASSERT_EQ(gcol_gamut_to_xyz(&lin.gamut, m), GCOL_OK);
  ASSERT_EQ(gcol_chromatic_adapt(lin.gamut.white, d50, GCOL_CAT_BRADFORD, a),
      GCOL_OK);
  double native[3];
  for (int i = 0; i < 3; i++) {
    native[i] = m[3 * i] * out[0] + m[3 * i + 1] * out[1] +
        m[3 * i + 2] * out[2];
  }
  for (int i = 0; i < 3; i++) {
    xyz[i] = a[3 * i] * native[0] + a[3 * i + 1] * native[1] +
        a[3 * i + 2] * native[2];
  }
}

} // namespace

/* The expected numbers are littleCMS 2.16's (make check-lcms). */
TEST(Lut, EveryStageOfMabInOrder) {
  const float device[3] = {0.9f, 0.45f, 0.2f};
  double xyz[3];
  lut_xyz("rgb_full.icc", device, GCOL_TRANSFORM_TETRAHEDRAL, xyz);
  EXPECT_NEAR(xyz[0], 0.352746, 1e-4);
  EXPECT_NEAR(xyz[1], 0.131120, 1e-4);
  EXPECT_NEAR(xyz[2], 0.151416, 1e-4);
  lut_xyz("rgb_full.icc", device, 0, xyz);
  EXPECT_NEAR(xyz[0], 0.351738, 1e-4); /* Multilinear. */
}

TEST(Lut, MbaRunsBackwardsThroughItsStages) {
  /* Linear sRGB (1, 1, 1) is the D50 white in the PCS; littleCMS takes XYZ
   * (0.9, 1.0, 0.8) to (0.015998, 0.007626, 0.011573), checked here through
   * the same source space. */
  const Profile p(fixture("rgb_full.icc"));
  GCOL_Color_Info lin = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR);
  double m[9], a[9], inv[9], want[3] = {0.9, 1.0, 0.8};
  const GCOL_Chromaticity d50 = {0.9642 / 2.7891, 1.0 / 2.7891};
  ASSERT_EQ(gcol_gamut_to_xyz(&lin.gamut, m), GCOL_OK);
  ASSERT_EQ(gcol_chromatic_adapt(lin.gamut.white, d50, GCOL_CAT_BRADFORD, a),
      GCOL_OK);
  double am[9];
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      am[3 * r + c] = a[3 * r] * m[c] + a[3 * r + 1] * m[3 + c] +
          a[3 * r + 2] * m[6 + c];
    }
  }
  const double det = am[0] * (am[4] * am[8] - am[5] * am[7]) -
      am[1] * (am[3] * am[8] - am[5] * am[6]) +
      am[2] * (am[3] * am[7] - am[4] * am[6]);
  inv[0] = (am[4] * am[8] - am[5] * am[7]) / det;
  inv[1] = (am[2] * am[7] - am[1] * am[8]) / det;
  inv[2] = (am[1] * am[5] - am[2] * am[4]) / det;
  inv[3] = (am[5] * am[6] - am[3] * am[8]) / det;
  inv[4] = (am[0] * am[8] - am[2] * am[6]) / det;
  inv[5] = (am[2] * am[3] - am[0] * am[5]) / det;
  inv[6] = (am[3] * am[7] - am[4] * am[6]) / det;
  inv[7] = (am[1] * am[6] - am[0] * am[7]) / det;
  inv[8] = (am[0] * am[4] - am[1] * am[3]) / det;
  float in[3];
  for (int i = 0; i < 3; i++) {
    in[i] = (float)(inv[3 * i] * want[0] + inv[3 * i + 1] * want[1] +
        inv[3 * i + 2] * want[2]);
  }
  GCOL_Transform * x = nullptr;
  ASSERT_EQ(gcol_transform_create_to_icc(nullptr, &lin, p.p,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, GCOL_TRANSFORM_TETRAHEDRAL,
                GCOL_CMYK_POLARITY_UNKNOWN, &x),
      GCOL_OK);
  const GCOL_Sample_Layout l = {GCOL_SAMPLE_FLOAT32, 3, GCOL_PIXEL_RGB};
  float out[3];
  EXPECT_EQ(gcol_transform_apply(x, &l, in, &l, out, 1), GCOL_OK);
  gcol_transform_free(x);
  EXPECT_NEAR(out[0], 0.015998, 3e-5);
  EXPECT_NEAR(out[1], 0.007626, 3e-5);
  EXPECT_NEAR(out[2], 0.011573, 3e-5);
}

/* ---- arguments ---------------------------------------------------------- */

TEST(Arguments, OutOfRangeValuesAreRefused) {
  const GCOL_Color_Info ok =
      rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
  GCOL_Transform * x = nullptr;
  auto create = [&](const GCOL_Color_Info & s, const GCOL_Color_Info & d,
                    int intent, uint32_t flags) {
    const GCOL_Result r = gcol_transform_create(
        nullptr, &s, &d, (GCOL_Rendering_Intent)intent, flags, &x);
    gcol_transform_free(x);
    x = nullptr;
    return r;
  };
  EXPECT_EQ(create(ok, ok, 1, 0x80000000u), GCOL_ERR_INVALID);
  EXPECT_EQ(create(ok, ok, 1, 32u), GCOL_ERR_INVALID);
  EXPECT_EQ(create(ok, ok, (int)GCOL_INTENT_COUNT, 0), GCOL_ERR_INVALID);
  GCOL_Color_Info bad = ok;
  bad.transfer = GCOL_TRANSFER_COUNT;
  EXPECT_EQ(create(bad, ok, 1, 0), GCOL_ERR_INVALID);
  EXPECT_EQ(create(ok, bad, 1, 0), GCOL_ERR_INVALID);
  bad = ok;
  bad.transfer = GCOL_TRANSFER_GAMMA;
  bad.gamma_value = 0.0;
  EXPECT_EQ(create(bad, ok, 1, 0), GCOL_ERR_INVALID);
  bad = ok;
  bad.transfer = GCOL_TRANSFER_SAMPLED;
  EXPECT_EQ(create(bad, ok, 1, 0), GCOL_ERR_INVALID);
  bad.transfer = GCOL_TRANSFER_PER_CHANNEL; /* Three unknown curves. */
  EXPECT_EQ(create(bad, ok, 1, 0), GCOL_ERR_UNSUPPORTED);

  const Bytes b = write(ok);
  const Profile p(b);
  EXPECT_EQ(gcol_transform_create_icc(nullptr, p.p, &ok,
                GCOL_INTENT_RELATIVE_COLORIMETRIC, 0, (GCOL_CMYK_Polarity)99,
                &x),
      GCOL_ERR_INVALID);
  EXPECT_EQ(x, nullptr);
}

/* ---- values past the unit interval, luminance --------------------------- */

TEST(Negative, CurvesMirrorUnlessAskedNotTo) {
  const GCOL_Color_Info s = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_SRGB);
  const GCOL_Color_Info g = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_GAMMA);
  const GCOL_Color_Info lin = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR);
  EXPECT_NEAR(
      gcol_transfer_decode(&s, -0.5), -gcol_transfer_decode(&s, 0.5), 1e-12);
  EXPECT_NEAR(
      gcol_transfer_encode(&s, -0.1), -gcol_transfer_encode(&s, 0.1), 1e-12);
  EXPECT_NEAR(gcol_transfer_decode(&g, -0.5), -std::pow(0.5, 2.2), 1e-12);

  const float in[3] = {-0.5f, -0.5f, -0.5f};
  float out[3];
  convert(s, lin, 0, in, out);
  EXPECT_NEAR(out[0], -0.214041, 1e-5);
  convert(s, lin, GCOL_TRANSFORM_NEGATIVE_UNMIRRORED, in, out);
  EXPECT_NEAR(out[0], -0.5 / 12.92, 1e-5);
  convert(g, lin, 0, in, out);
  EXPECT_NEAR(out[0], -std::pow(0.5, 2.2), 1e-5);
  convert(g, lin, GCOL_TRANSFORM_NEGATIVE_UNMIRRORED, in, out);
  EXPECT_NEAR(out[0], 0.0, 1e-6);
}

TEST(Luminance, AbsoluteToAbsoluteKeepsNits) {
  GCOL_Color_Info pq = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_PQ);
  pq.sample_scale = GCOL_SAMPLE_SCALE_ABSOLUTE;
  pq.white_luminance = 10000.0;
  GCOL_Color_Info lin = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_LINEAR);
  lin.sample_scale = GCOL_SAMPLE_SCALE_ABSOLUTE;
  lin.white_luminance = 100.0;
  const float fifty = (float)gcol_transfer_encode(&pq, 50.0 / 10000.0);
  const float in[3] = {fifty, fifty, fifty};
  float out[3];
  convert(pq, lin, 0, in, out);
  EXPECT_NEAR(out[0], 0.5, 1e-3);
  const float half[3] = {0.5f, 0.5f, 0.5f};
  convert(lin, pq, 0, half, out);
  EXPECT_NEAR(out[0], fifty, 1e-4);
}

TEST(Luminance, Bt1886UsesItsBlack) {
  GCOL_Color_Info i = rgb(GCOL_PRIMARIES_SRGB, GCOL_TRANSFER_BT1886);
  i.white_luminance = 100.0;
  i.black_luminance = 1.0;
  EXPECT_NEAR(gcol_transfer_decode(&i, 0.0), 0.01, 1e-12);
  EXPECT_NEAR(gcol_transfer_decode(&i, 1.0), 1.0, 1e-12);
  EXPECT_NEAR(gcol_transfer_encode(&i, 0.01), 0.0, 1e-9);
}

TEST(Luminance, ToneMapStopsAtTheTargetPeak) {
  const double peak = gcol_tone_map_pq_eetf(1000.0, 1000.0, 100.0, 0.0);
  EXPECT_NEAR(gcol_tone_map_pq_eetf(4000.0, 1000.0, 100.0, 0.0), peak, 1e-9);
  EXPECT_NEAR(gcol_tone_map_pq_eetf(10000.0, 1000.0, 100.0, 0.0), peak, 1e-9);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
