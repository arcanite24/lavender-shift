#include "native_renderer/forzatech_bridge/fh2_auth_lighting.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {

using namespace lavender_shift::native_renderer::forzatech_bridge;

int g_failures = 0;

void Check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

void CheckNear(float a, float b, float tol, const char* msg) {
  if (!std::isfinite(a) || !std::isfinite(b) || std::fabs(a - b) > tol) {
    std::fprintf(stderr, "FAIL: %s (got %.6f expected %.6f tol %.6f)\n", msg, a, b, tol);
    ++g_failures;
  }
}

void WriteBeF32(std::vector<uint8_t>& buf, uint32_t ofs, float v) {
  uint32_t u = 0u;
  std::memcpy(&u, &v, sizeof(u));
  buf[ofs + 0u] = uint8_t((u >> 24) & 0xFFu);
  buf[ofs + 1u] = uint8_t((u >> 16) & 0xFFu);
  buf[ofs + 2u] = uint8_t((u >> 8) & 0xFFu);
  buf[ofs + 3u] = uint8_t(u & 0xFFu);
}

void WriteBeF32x4(std::vector<uint8_t>& buf, uint32_t ofs, const float v[4]) {
  for (uint32_t i = 0u; i < 4u; ++i) WriteBeF32(buf, ofs + i * 4u, v[i]);
}

// Builds a verified FH2 TU2 CDrawContext buffer from live L0 Xenos ground truth
// (frame_1750 daytime 12:00 draw #1626).
std::vector<uint8_t> BuildDaytimeFrame1750DrawContext() {
  std::vector<uint8_t> buf(Fh2DrawContextLayout::kMinSize, 0u);
  const float c247[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  const float c248[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  const float c222[4] = {1.0f, 0.6f, 0.0f, 1.0f};
  const float c250[4] = {0.57461f, 0.80470f, 0.14926f, 0.0f};
  const float c221[4] = {0.05987f, 0.07419f, 0.08211f, 0.0f};
  const float c196[4] = {0.06626f, 0.09008f, 0.10988f, 0.0f};
  const float c197[4] = {0.04494f, 0.03712f, 0.01732f, 0.0f};
  const float c241[4] = {250.06740f, 0.0f, 0.0f, 0.00012f};
  const float c242[4] = {0.09001f, 0.13548f, 0.14352f, 5000.0f};
  const float c214[4] = {200.0f, 4000.0f, 0.9f, 5.0f};
  const float c215[4] = {0.28963f, 0.18480f, 0.15812f, 40000.0f};
  const float c223[4] = {-0.017f, 0.9f, -0.08f, 0.246f};
  const float c224[4] = {24.0f, 24.0f, 0.49f, 0.93f};
  const float c213[4] = {-1.0f, 0.0f, 1.0f, 3610.51587f};

  WriteBeF32x4(buf, Fh2DrawContextLayout::kV2LightmapCol1C247, c247);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kV2LightmapCol2C248, c248);
  WriteBeF32(buf, Fh2DrawContextLayout::kTimeGain0C249X, 10.48027f);
  WriteBeF32(buf, Fh2DrawContextLayout::kTimeGain1C249Y, 0.0f);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kC222Ofs, c222);
  WriteBeF32(buf, Fh2DrawContextLayout::kC216WOfs, 0.95762f);
  // SunIntensity = 2.0, unscaled RGB = c251 / 2.0 so product matches live c251 verbatim.
  WriteBeF32(buf, Fh2DrawContextLayout::kSunIntensityOfs, 2.0f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorRgbOfs + 0u, 0.56172f * 0.5f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorRgbOfs + 4u, 0.48667f * 0.5f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorRgbOfs + 8u, 0.31465f * 0.5f);
  WriteBeF32(buf, Fh2DrawContextLayout::kTimeGain2C249Z, 0.0f);
  WriteBeF32(buf, Fh2DrawContextLayout::kTimeGain3C249W, 8.0f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorWC251W, 20.0f);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kSunDirC250, c250);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kAmbColorC221, c221);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kSkyColorC196, c196);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kGroundColorC197, c197);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogConstsC241, c241);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogColorC242, c242);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogConsts2C214, c214);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogColor2C215, c215);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kC223Ofs, c223);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kRoadSpecParams2C224, c224);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kEmissiveSwitchC213, c213);
  return buf;
}

// Builds a verified FH2 TU2 CDrawContext buffer from live L0 Xenos ground truth
// (frame_2650 nighttime 23:00 draw #1440).
std::vector<uint8_t> BuildNighttimeFrame2650DrawContext() {
  auto buf = BuildDaytimeFrame1750DrawContext();
  const float c250[4] = {0.83835f, 0.38480f, -0.38615f, 0.0f};
  const float c221[4] = {0.00538f, 0.00796f, 0.00910f, 0.0f};
  const float c196[4] = {0.00766f, 0.01130f, 0.01182f, 0.0f};
  const float c197[4] = {0.00008f, 0.00016f, 0.00275f, 0.0f};
  const float c241[4] = {499.98447f, 0.0f, 0.0f, 0.00032f};
  const float c242[4] = {0.00073f, 0.00107f, 0.00142f, 5000.0f};
  const float c215[4] = {0.00243f, 0.00368f, 0.00605f, 40000.0f};
  const float c213[4] = {1.0f, 1.0f, 1.0f, 3625.52466f};

  WriteBeF32(buf, Fh2DrawContextLayout::kTimeGain0C249X, 25.40738f);
  WriteBeF32(buf, Fh2DrawContextLayout::kC216WOfs, 1.21386f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunIntensityOfs, 1.0f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorRgbOfs + 0u, 0.01902f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorRgbOfs + 4u, 0.02684f);
  WriteBeF32(buf, Fh2DrawContextLayout::kSunColorRgbOfs + 8u, 0.05172f);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kSunDirC250, c250);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kAmbColorC221, c221);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kSkyColorC196, c196);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kGroundColorC197, c197);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogConstsC241, c241);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogColorC242, c242);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kFogColor2C215, c215);
  WriteBeF32x4(buf, Fh2DrawContextLayout::kEmissiveSwitchC213, c213);
  return buf;
}

void TestDaytimeAndNighttimeExtraction() {
  const auto day_buf = BuildDaytimeFrame1750DrawContext();
  Fh2ObservedAuthLighting day{};
  Check(ExtractFh2AuthLightingFromDrawContext(day_buf.data(), day_buf.size(), day),
        "daytime frame_1750 CDrawContext extracts cleanly");
  Check(day.state.valid == 1u, "daytime valid == 1");
  CheckNear(day.state.sun_color[0], 0.56172f, 1e-5f, "daytime c251.r = rgb*SunIntensity");
  CheckNear(day.state.sun_color[1], 0.48667f, 1e-5f, "daytime c251.g = rgb*SunIntensity");
  CheckNear(day.state.sun_color[2], 0.31465f, 1e-5f, "daytime c251.b = rgb*SunIntensity");
  CheckNear(day.state.sun_color[3], 20.0f, 1e-5f, "daytime c251.w road_spec_power");
  CheckNear(day.state.amb_color[0], 0.05987f, 1e-5f, "daytime c221.r");
  CheckNear(day.state.amb_color[1], 0.07419f, 1e-5f, "daytime c221.g");
  CheckNear(day.state.amb_color[2], 0.08211f, 1e-5f, "daytime c221.b");
  CheckNear(day.state.sky_color[2], 0.10988f, 1e-5f, "daytime c196.b");
  CheckNear(day.state.ground_color[0], 0.04494f, 1e-5f, "daytime c197.r");
  CheckNear(day.state.emissive_switch[0], -1.0f, 1e-5f, "daytime c213.x == -1 at shifted +1360");
  CheckNear(day.state.emissive_switch[3], 3610.51587f, 1e-3f, "daytime c213.w");
  CheckNear(day.state.time_gain[0], 10.48027f, 1e-4f, "daytime c249.x");
  CheckNear(day.state.time_gain[3], 8.0f, 1e-5f, "daytime c249.w road_spec_gain");
  CheckNear(day.c216[3], 0.95762f, 1e-5f, "daytime c216.w");
  CheckNear(day.c222[1], 0.6f, 1e-5f, "daytime c222.y");
  CheckNear(day.c223[3], 0.246f, 1e-5f, "daytime c223.w");
  CheckNear(day.c247[3], 1.0f, 1e-5f, "daytime c247.w");

  const auto night_buf = BuildNighttimeFrame2650DrawContext();
  Fh2ObservedAuthLighting night{};
  Check(ExtractFh2AuthLightingFromDrawContext(night_buf.data(), night_buf.size(), night),
        "nighttime frame_2650 CDrawContext extracts cleanly");
  CheckNear(night.state.emissive_switch[0], 1.0f, 1e-5f, "nighttime c213.x == 1.0");
  CheckNear(night.state.emissive_switch[1], 1.0f, 1e-5f, "nighttime c213.y == 1.0");
  CheckNear(night.state.sun_color[2], 0.05172f, 1e-5f, "nighttime moonlight c251.b");
  CheckNear(night.state.fog_consts[0], 499.98447f, 1e-4f, "nighttime fog start c241.x");
}

void TestPassFilterAndGuards() {
  Check(IsMainViewPass9(9u, 0u), "pass 9 sub_pass 0 accepted");
  Check(!IsMainViewPass9(0u, 0u), "shadow cascade 0 rejected");
  Check(!IsMainViewPass9(8u, 0u), "light pass 8 rejected");
  Check(!IsMainViewPass9(10u, 0u), "reflection/mirror pass 10 rejected");
  Check(!IsMainViewPass9(9u, 1u), "pass 9 sub_pass 1 rejected");

  CheckNear(CircularTodDiffSec(86350.0f, 50.0f), 100.0f, 1e-3f, "circular midnight wrap 100s");
  CheckNear(CircularTodDiffSec(43200.0f, 82800.0f), 39600.0f, 1e-3f, "12h->23h diff 39600s");

  const auto day_buf = BuildDaytimeFrame1750DrawContext();
  Fh2ObservedAuthLighting obs{};
  Check(ExtractFh2AuthLightingFromDrawContext(day_buf.data(), day_buf.size(), obs), "extract obs");
  obs.track_id = 100u;
  obs.tod_sec = 43200.0f;

  Fh2AuthLightingStore store;
  store.Publish(obs);

  Fh2ObservedAuthLighting snap{};
  Check(store.SnapshotForFrame(100u, 43320.0f, false, snap), "matching track & 120s ToD accepted");
  Check(!store.SnapshotForFrame(100u, 43320.0f, true, snap), "showroom frame rejected");
  Check(!store.SnapshotForFrame(200u, 43320.0f, false, snap),
        "NC-stale-track: mismatched track_id rejected loudly");
  Check(!store.SnapshotForFrame(100u, 43501.0f, false, snap),
        "NC-tod-jump: >300s ToD delta (301s) rejected loudly");
  Check(!store.SnapshotForFrame(100u, 82800.0f, false, snap),
        "NC-tod-cheat-jump: 12:00->23:00 ToD cheat jump rejected loudly");

  // Midnight wrap within 300s must pass.
  obs.tod_sec = 86350.0f;
  store.Publish(obs);
  Check(store.SnapshotForFrame(100u, 50.0f, false, snap), "midnight wrap 100s accepted");
}

void TestNegativeControls() {
  // NC1: Corrupt c251 (NaN SunIntensity & out-of-range RGB) must fail loudly.
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    WriteBeF32(buf, Fh2DrawContextLayout::kSunIntensityOfs, std::numeric_limits<float>::quiet_NaN());
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c251-nan: NaN SunIntensity rejected loudly");
  }
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    WriteBeF32(buf, Fh2DrawContextLayout::kSunIntensityOfs, 500.0f);
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c251-huge: out-of-range c251 > 100 rejected loudly");
  }
  // NC2: Corrupt c221 (negative / NaN amb_color) must fail loudly.
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    WriteBeF32(buf, Fh2DrawContextLayout::kAmbColorC221, -0.5f);
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c221-neg: negative amb_color rejected loudly");
  }
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    WriteBeF32(buf, Fh2DrawContextLayout::kAmbColorC221 + 4u, std::numeric_limits<float>::infinity());
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c221-inf: infinite amb_color rejected loudly");
  }
  // NC3: Degenerate sun_dir (c250 length 0 or 2.0) must fail loudly.
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    const float zero_dir[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    WriteBeF32x4(buf, Fh2DrawContextLayout::kSunDirC250, zero_dir);
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c250-zero: zero sun_dir rejected loudly");
  }
  // NC4: Invalid fog_consts2 / fog_color2 bounds must fail loudly.
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    const float bad_c214[4] = {4000.0f, 200.0f, 0.9f, 5.0f};
    WriteBeF32x4(buf, Fh2DrawContextLayout::kFogConsts2C214, bad_c214);
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c214-inverted: fog_consts2 end <= start rejected loudly");
  }
  // NC5: Writing c213 at FH1's old +1344 offset instead of FH2's shifted +1360 must be caught.
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    const float bad_at_1360[4] = {99.0f, 0.0f, 1.0f, 0.0f};
    const float ok_at_1344[4] = {-1.0f, 0.0f, 1.0f, 3610.0f};
    WriteBeF32x4(buf, 1344u, ok_at_1344);
    WriteBeF32x4(buf, Fh2DrawContextLayout::kEmissiveSwitchC213, bad_at_1360);
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), buf.size(), out),
          "NC-c213-offset: FH2 reads shifted +1360 (not FH1 +1344) and rejects bad c213.x");
  }
  // NC6: Truncated buffer (FH1's 1360 B < FH2's 1376 B) must fail loudly.
  {
    auto buf = BuildDaytimeFrame1750DrawContext();
    Fh2ObservedAuthLighting out{};
    Check(!ExtractFh2AuthLightingFromDrawContext(buf.data(), 1360u, out),
          "NC-truncated-1360: buffer smaller than FH2 1376 B rejected loudly");
  }
}

}  // namespace

int main() {
  TestDaytimeAndNighttimeExtraction();
  TestPassFilterAndGuards();
  TestNegativeControls();
  if (g_failures != 0) {
    std::fprintf(stderr, "fh2_auth_lighting_tests: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("fh2_auth_lighting_tests: PASS\n");
  return 0;
}
