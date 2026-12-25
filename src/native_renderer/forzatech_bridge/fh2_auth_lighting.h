#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

#include <shift/forzatech_render_hud_types.h>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Verified Xbox 360 Forza Horizon 2 TU2 (4D530AA4) main-view CDrawContext layout
// from sub_82449A58 (pass-9 submit, self + 59792) -> sub_82423C78 (c196..c251 uploader).
// Note: Xbox 360 FH2 TU2 sub_82688030 ONLY evaluates TimeOfDayA (tod + 4728);
// TimeOfDayB (tod + 7608) has zero reads in sub_82688030 (no Xbox One weather blend).
struct Fh2DrawContextLayout {
  static constexpr uint32_t kPass9SubmitAddr = 0x82449A58u;
  static constexpr uint32_t kDrawContextUploadAddr = 0x82423C78u;
  static constexpr uint32_t kDrawContextOfsInRenderer = 59792u;  // Shifted +80 B vs FH1 59712.
  static constexpr uint32_t kPassIdMainView = 9u;
  static constexpr uint32_t kSubPassMain = 0u;

  static constexpr uint32_t kV2LightmapCol1C247 = 640u;  // VS 5872, PS 9968
  static constexpr uint32_t kV2LightmapCol2C248 = 656u;  // VS 5888, PS 9984
  static constexpr uint32_t kTimeGain0C249X = 672u;      // c249.x
  static constexpr uint32_t kTimeGain1C249Y = 680u;      // c249.y
  static constexpr uint32_t kC222Ofs = 684u;             // VS 5472, PS 9568
  static constexpr uint32_t kC216WOfs = 716u;            // c216 = {0, 0, 0, dctx+716}
  static constexpr uint32_t kSunIntensityOfs = 724u;     // c251.xyz = dctx[+736..+744] * dctx[+724]
  static constexpr uint32_t kSunColorRgbOfs = 736u;      // +736 R, +740 G, +744 B
  static constexpr uint32_t kTimeGain2C249Z = 752u;      // c249.z
  static constexpr uint32_t kTimeGain3C249W = 756u;      // c249.w (road_spec_gain)
  static constexpr uint32_t kSunColorWC251W = 760u;      // c251.w (road_spec_power)
  static constexpr uint32_t kSunDirC250 = 768u;          // VS 5920, PS 10016
  static constexpr uint32_t kAmbColorC221 = 800u;        // VS 5456, PS 9552
  static constexpr uint32_t kSkyColorC196 = 816u;        // VS/PS c196..c199 block start
  static constexpr uint32_t kGroundColorC197 = 832u;     // c197
  static constexpr uint32_t kFogConstsC241 = 880u;       // VS 5776
  static constexpr uint32_t kFogColorC242 = 896u;        // VS 5792, PS 9888
  static constexpr uint32_t kFogConsts2C214 = 912u;      // VS 5344
  static constexpr uint32_t kFogColor2C215 = 928u;       // VS 5360
  static constexpr uint32_t kC223Ofs = 948u;             // VS 5488, PS 9584
  static constexpr uint32_t kRoadSpecParams2C224 = 964u; // VS 5504, PS 9600
  static constexpr uint32_t kEmissiveSwitchC213 = 1360u; // Shifted +16 B vs FH1 1344; VS 5328, PS 9424
  static constexpr uint32_t kMinSize = 1376u;            // 1360 + 16
};

struct Fh2ObservedAuthLighting {
  ShiftAuthLightingState state{};
  float c216[4]{};
  float c222[4]{};
  float c223[4]{};
  float c247[4]{};
  uint32_t dctx_addr = 0u;
  uint32_t track_id = 0u;
  float tod_sec = -1.0f;
  uint64_t seq = 0u;
};

namespace detail {

inline float ReadBeF32Bytes(const uint8_t* p) {
  const uint32_t be = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
                      (uint32_t(p[2]) << 8) | uint32_t(p[3]);
  float f = 0.0f;
  std::memcpy(&f, &be, sizeof(f));
  return f;
}

inline void ReadBeF32x4(const uint8_t* base, uint32_t ofs, float dst[4]) {
  for (uint32_t i = 0u; i < 4u; ++i) {
    dst[i] = ReadBeF32Bytes(base + ofs + i * 4u);
  }
}

inline bool Finite3(const float v[3]) {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline bool Finite4(const float v[4]) {
  return Finite3(v) && std::isfinite(v[3]);
}

inline bool RgbInRange(const float v[3]) {
  return Finite3(v) &&
         v[0] >= -0.01f && v[0] <= 100.0f &&
         v[1] >= -0.01f && v[1] <= 100.0f &&
         v[2] >= -0.01f && v[2] <= 100.0f;
}

}  // namespace detail

// True iff sub_82449A58 is executing the main-view world pass (pass_id == 9, sub_pass == 0),
// excluding shadow cascades (0..5), light passes (6..8), and reflection/mirror views (10..14).
inline bool IsMainViewPass9(uint32_t pass_id, uint32_t sub_pass) {
  return pass_id == Fh2DrawContextLayout::kPassIdMainView &&
         sub_pass == Fh2DrawContextLayout::kSubPassMain;
}

// Shortest distance in seconds on the 24-hour [0, 86400) ToD circle.
inline float CircularTodDiffSec(float a_sec, float b_sec) {
  auto wrap = [](float s) {
    float r = std::fmod(s, 86400.0f);
    if (r < 0.0f) r += 86400.0f;
    return r;
  };
  const float raw = std::fabs(wrap(a_sec) - wrap(b_sec));
  return std::min(raw, 86400.0f - raw);
}

// Validates a packed ShiftAuthLightingState against both FH2 TU2 retail invariants and
// shift-engine's apply_guest_auth_lighting() contract.
inline bool IsValidFh2AuthLightingState(const ShiftAuthLightingState& s) {
  if (s.valid == 0u) return false;
  if (!detail::Finite3(s.sun_dir) || !detail::Finite4(s.sun_color) ||
      !detail::Finite4(s.amb_color) || !detail::Finite4(s.sky_color) ||
      !detail::Finite4(s.ground_color) || !detail::Finite4(s.fog_consts) ||
      !detail::Finite4(s.fog_color) || !detail::Finite4(s.fog_consts2) ||
      !detail::Finite4(s.fog_color2) || !detail::Finite4(s.emissive_switch) ||
      !detail::Finite4(s.v2_lightmap_col2) || !detail::Finite4(s.road_spec_params2) ||
      !detail::Finite4(s.time_gain)) {
    return false;
  }
  const float slen = std::sqrt(s.sun_dir[0] * s.sun_dir[0] +
                               s.sun_dir[1] * s.sun_dir[1] +
                               s.sun_dir[2] * s.sun_dir[2]);
  if (slen < 0.5f || slen > 1.5f) return false;
  if (s.fog_consts[3] < 0.0f) return false;
  if (s.fog_consts2[1] <= s.fog_consts2[0]) return false;
  if (s.fog_color2[3] < 1.0f) return false;
  if (s.time_gain[3] < 0.0f) return false;
  if (s.emissive_switch[0] < -1.5f || s.emissive_switch[0] > 1.5f) return false;
  if (!detail::RgbInRange(s.sun_color) || !detail::RgbInRange(s.amb_color) ||
      !detail::RgbInRange(s.sky_color) || !detail::RgbInRange(s.ground_color) ||
      !detail::RgbInRange(s.fog_color) || !detail::RgbInRange(s.fog_color2) ||
      !detail::RgbInRange(s.v2_lightmap_col2)) {
    return false;
  }
  return true;
}

// Extracts and validates FH2 TU2's live main-view c196..c251 constant bank from
// big-endian CDrawContext bytes (>= 1376 bytes). Rejects any NaN/Inf/out-of-range
// or truncated buffer loudly (Zero Silent Fallbacks).
inline bool ExtractFh2AuthLightingFromDrawContext(const uint8_t* be_dctx_bytes,
                                                  size_t dctx_size,
                                                  Fh2ObservedAuthLighting& out) {
  out = {};
  if (!be_dctx_bytes || dctx_size < Fh2DrawContextLayout::kMinSize) return false;

  ShiftAuthLightingState s{};
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kSunDirC250, s.sun_dir);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kAmbColorC221, s.amb_color);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kSkyColorC196, s.sky_color);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kGroundColorC197, s.ground_color);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kFogConstsC241, s.fog_consts);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kFogColorC242, s.fog_color);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kFogConsts2C214, s.fog_consts2);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kFogColor2C215, s.fog_color2);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kEmissiveSwitchC213, s.emissive_switch);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kV2LightmapCol2C248, s.v2_lightmap_col2);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kRoadSpecParams2C224, s.road_spec_params2);

  // TU2 sub_82423C78 final VS/PS c251 (sun_color):
  //   c251.xyz = CDrawContext[+736..+744] * CDrawContext[+724] (SunIntensity)
  //   c251.w   = CDrawContext[+760] (road_spec_power)
  const float sun_intensity =
      detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kSunIntensityOfs);
  const float sun_r = detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kSunColorRgbOfs);
  const float sun_g =
      detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kSunColorRgbOfs + 4u);
  const float sun_b =
      detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kSunColorRgbOfs + 8u);
  const float sun_w = detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kSunColorWC251W);
  if (!std::isfinite(sun_intensity) || !std::isfinite(sun_r) || !std::isfinite(sun_g) ||
      !std::isfinite(sun_b) || !std::isfinite(sun_w)) {
    return false;
  }
  s.sun_color[0] = sun_r * sun_intensity;
  s.sun_color[1] = sun_g * sun_intensity;
  s.sun_color[2] = sun_b * sun_intensity;
  s.sun_color[3] = sun_w;

  // TU2 sub_82423C78 VS/PS c249 (TimeGain): CDrawContext[+672, +680, +752, +756].
  const float tg0 = detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kTimeGain0C249X);
  const float tg1 = detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kTimeGain1C249Y);
  const float tg2 = detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kTimeGain2C249Z);
  const float tg3 = detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kTimeGain3C249W);
  s.time_gain[0] = (std::isfinite(tg0) && tg0 >= 0.0f) ? tg0 : -1.0f;
  s.time_gain[1] = std::isfinite(tg1) ? tg1 : 0.0f;
  s.time_gain[2] = std::isfinite(tg2) ? tg2 : 0.0f;
  s.time_gain[3] = std::isfinite(tg3) ? tg3 : 8.0f;

  // Extra constant bank registers verified in sub_82423C78.
  float c216[4]{0.0f, 0.0f, 0.0f,
                detail::ReadBeF32Bytes(be_dctx_bytes + Fh2DrawContextLayout::kC216WOfs)};
  float c222[4]{}, c223[4]{}, c247[4]{};
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kC222Ofs, c222);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kC223Ofs, c223);
  detail::ReadBeF32x4(be_dctx_bytes, Fh2DrawContextLayout::kV2LightmapCol1C247, c247);
  if (!detail::Finite4(c216) || !detail::Finite4(c222) || !detail::Finite4(c223) ||
      !detail::Finite4(c247)) {
    return false;
  }

  s.sun_dir[3] = 0.0f;
  s.valid = 1u;
  if (!IsValidFh2AuthLightingState(s)) return false;

  out.state = s;
  std::memcpy(out.c216, c216, sizeof(out.c216));
  std::memcpy(out.c222, c222, sizeof(out.c222));
  std::memcpy(out.c223, c223, sizeof(out.c223));
  std::memcpy(out.c247, c247, sizeof(out.c247));
  return true;
}

// Stale-track, >300s ToD jump, and showroom guards: rejects lighting snapshotted on a
// previous track/menu/fast-travel or across a sudden ToD jump before pass-9 runs on the new scene.
inline bool ValidateFh2AuthLightingForFrame(const Fh2ObservedAuthLighting& obs,
                                            uint32_t current_track_id,
                                            float current_tod_sec,
                                            bool is_showroom,
                                            float max_tod_diff_sec = 300.0f) {
  if (is_showroom) return false;
  if (obs.seq == 0u || !IsValidFh2AuthLightingState(obs.state)) return false;
  if (obs.track_id != 0u && current_track_id != 0u && obs.track_id != current_track_id) {
    return false;
  }
  if (obs.tod_sec >= 0.0f && std::isfinite(current_tod_sec)) {
    if (CircularTodDiffSec(obs.tod_sec, current_tod_sec) > max_tod_diff_sec) {
      return false;
    }
  }
  return true;
}

class Fh2AuthLightingStore {
 public:
  void Publish(const Fh2ObservedAuthLighting& obs) {
    if (!IsValidFh2AuthLightingState(obs.state)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    current_ = obs;
    current_.seq = ++seq_;
  }

  void Invalidate() {
    std::lock_guard<std::mutex> lock(mutex_);
    current_ = {};
  }

  bool SnapshotForFrame(uint32_t current_track_id,
                        float current_tod_sec,
                        bool is_showroom,
                        Fh2ObservedAuthLighting& out,
                        float max_tod_diff_sec = 300.0f) const {
    Fh2ObservedAuthLighting copy{};
    {
      std::lock_guard<std::mutex> lock(mutex_);
      copy = current_;
    }
    if (!ValidateFh2AuthLightingForFrame(copy, current_track_id, current_tod_sec, is_showroom,
                                         max_tod_diff_sec)) {
      out = {};
      return false;
    }
    out = copy;
    return true;
  }

 private:
  mutable std::mutex mutex_;
  Fh2ObservedAuthLighting current_{};
  uint64_t seq_ = 0u;
};

}  // namespace lavender_shift::native_renderer::forzatech_bridge
