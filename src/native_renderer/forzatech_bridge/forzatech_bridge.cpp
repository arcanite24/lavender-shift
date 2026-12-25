#include "native_renderer/forzatech_bridge/forzatech_bridge.h"

#include "audio_mix.h"
#include "diagnostics.h"
#include "diagnostics/frame_profiler.h"
#include "fh2_render_test.h"
#include "guest_native/guest_native.h"
#include "native_audio/forzatech_audio_bridge.h"
#include "render_settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging/macros.h>
#include <rex/memory.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/types.h>
#include <rex/ui/overlay/debug_overlay.h>
#include <imgui.h>

namespace rex::kernel::xam {
bool xeXamIsUIActive();
}

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
#include <shift/forzatech_render_api.h>
#include <vulkan/vulkan.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#endif

REXCVAR_DECLARE(double, lavender_fov_scale);
REXCVAR_DECLARE(bool, lavender_native_audio);

REXCVAR_DEFINE_STRING(
    lavender_native_renderer, "xenos", "Graphics",
    "3D world/car renderer backend: 'xenos' (default Xenos PM4 executor) or 'native' "
    "(Shift Engine native Vulkan 1.3 ForzaTech renderer on the borrowed VkDevice)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_renderer_msaa, 4, "Graphics",
                      "MSAA sample count for native ForzaTech renderer (1, 2, or 4)")
    .range(1, 4)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_renderer_shadow_size, 2048, "Graphics",
                      "Sun shadow cascade resolution for native ForzaTech renderer")
    .range(0, 4096)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_renderer_shadow_cascades, 3, "Graphics",
                      "Sun shadow cascade count for native ForzaTech renderer (2 or 3)")
    .range(2, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(
    lavender_native_renderer_quality, 4, "Graphics",
    "Native ForzaTech renderer quality preset (0=Low, 1=Medium, 2=High, 3=Ultra, 4=Retail Pure, 5=Custom)")
    .range(0, 5)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_renderer_rt, 0, "Graphics",
                      "Native ForzaTech hardware ray tracing (0=Off, 1=Hybrid, 2=PathTrace)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(
    lavender_native_renderer_bypass_stage, 3, "Graphics",
    "Native ForzaTech guest PM4 bypass stage (1=GPU skip only, 2=+RunCommandBuffer skip, "
    "3=+direct D3D draw elision with Xenos Transmittance-Alpha HUD [default], "
    "4=+native 1:1 UI4 HUD/minimap zero-Xenos driving bypass)")
    .range(1, 4)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DECLARE(bool, disable_motion_blur);
REXCVAR_DECLARE(bool, disable_bloom);
REXCVAR_DECLARE(bool, disable_depth_of_field);
REXCVAR_DEFINE_BOOL(lavender_native_bloom, true, "Graphics",
                    "Enable retail ToD bloom on the Native ForzaTech renderer")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_dof, true, "Graphics",
                    "Enable depth of field on the Native ForzaTech renderer")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// Decoupled modern PC target resolution, aspect ratio, render scale, and granular quality knobs.
REXCVAR_DEFINE_UINT32(lavender_native_target_width, 0, "Graphics",
                      "Native ForzaTech output target width in pixels (0 = Desktop/Monitor Native)")
    .range(0, 7680)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_target_height, 0, "Graphics",
                      "Native ForzaTech output target height in pixels (0 = Desktop/Monitor Native)")
    .range(0, 4320)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(lavender_native_aspect, "auto", "Graphics",
                      "Native ForzaTech aspect ratio override: auto, 16:9, 16:10, 21:9, 32:9")
    .allowed({"auto", "16:9", "16:10", "21:9", "32:9"})
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_render_scale_pct, 100, "Graphics",
                      "Native ForzaTech internal render scale percentage (33..200) when upscaler quality is Auto/Custom")
    .range(33, 200)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_anisotropy, 16, "Graphics",
                      "Native ForzaTech anisotropic filtering level (1, 2, 4, 8, 16)")
    .range(1, 16)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_texture_cap, 0, "Graphics",
                      "Native ForzaTech max texture cap (0=Full, 1=2048, 2=1024, 3=512)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(lavender_native_mip_bias, 0.0, "Graphics",
                      "Native ForzaTech texture mip LOD bias (-1.0..+0.5)")
    .range(-1.0, 0.5)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_ssao, 0, "Graphics",
                      "Native ForzaTech GTAO/SSAO quality (0=Off, 1=Low, 2=Medium, 3=High)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_contact_shadows, false, "Graphics",
                    "Native ForzaTech screen-space contact shadows")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_ssr, 0, "Graphics",
                      "Native ForzaTech screen-space reflections (0=Off, 1=Low, 2=High)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_volumetric_fog, 0, "Graphics",
                      "Native ForzaTech volumetric fog quality (0=Off, 1=Low, 2=High)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_shadow_pcss, false, "Graphics",
                    "Native ForzaTech PCSS soft shadows")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_shadow_distance, 0, "Graphics",
                      "Native ForzaTech shadow distance (0=Default, 1=Far, 2=Ultra)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_velocity_blur, 1, "Graphics",
                      "Native ForzaTech camera/velocity motion blur (0=Off, 1=Low, 2=High)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_vrs, false, "Graphics",
                    "Native ForzaTech variable rate shading (2x2 peripheral VRS)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_tonemapper, 0, "Graphics",
                      "Native ForzaTech tonemapper (0=Hable, 1=ACES, 2=AgX, 3=Reinhard)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_car_detail, false, "Graphics",
                    "Native ForzaTech ultra car LOD detail")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_hex_tiling, false, "Graphics",
                    "Native ForzaTech stochastic hex-tiling anti-repetition")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_model_lod, 2, "Graphics",
                      "Native ForzaTech model LOD quality (0=Low, 1=Medium, 2=High, 3=Ultra)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_draw_distance, 2, "Graphics",
                      "Native ForzaTech draw distance quality (0=Low, 1=Medium, 2=High, 3=Ultra)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_max_lod, false, "Graphics",
                    "Native ForzaTech force max LOD0 meshes & mip-0 textures")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_rt_bounces, 2, "Graphics",
                      "Native ForzaTech RT reflection/GI bounce count (1..4)")
    .range(1, 4)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_rt_spp, 1, "Graphics",
                      "Native ForzaTech RT samples per pixel (1..4)")
    .range(1, 4)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_rt_denoise, true, "Graphics",
                    "Native ForzaTech RT denoiser")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_UINT32(
    lavender_native_renderer_compare, 0, "Graphics",
    "Lockstep Xenos vs Native ForzaTech visual comparison (0=Off, 1=Half-Half Xenos|Native, "
    "2=Xenos|Diff Heatmap, 3=Full-Res Side-by-Side 2xW, 4=HUD-Only Lockstep Diff, "
    "5=Full-Res HUD-Only Side-by-Side 2xW)")
    .range(0, 5)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(
    lavender_native_renderer_compare_split, 0.5, "Graphics",
    "Horizontal split ratio [0.05..0.95] for 3D renderer comparison mode")
    .range(0.05, 0.95)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_STRING(
    lavender_native_renderer_dll, "", "Graphics",
    "Optional explicit path to shift_forzatech_render.dll / libshift_forzatech_render.so")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(
    lavender_native_fmv, true, "Graphics",
    "Decode fullscreen WMV9/WMA Pro movies natively via Shift Engine Media Foundation / FFmpeg "
    "without guest XAudio2 voice hand-back")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::native_renderer::forzatech_bridge {
namespace {

std::atomic<float> g_aspect_scale{1.0f};
std::atomic<float> g_native_active_aspect{0.0f};
std::atomic<uint32_t> g_native_live_render_w{0u};
std::atomic<uint32_t> g_native_live_render_h{0u};
std::atomic<uint32_t> g_native_live_output_w{0u};
std::atomic<uint32_t> g_native_live_output_h{0u};
std::atomic<bool> g_narrow_view{true};
std::atomic<bool> g_game_view_active{false};
std::atomic<bool> g_map_view_active{false};
std::atomic<bool> g_pause_menu_open{false};
std::atomic<bool> g_bypass_active{false};
std::atomic<bool> g_full_bypass_active{false};
std::atomic<bool> g_renderer_ready{false};
std::atomic<bool> g_native_fmv_active{false};
std::atomic<bool> g_native_fmv_finished{false};
std::atomic<uint64_t> g_bypassed_cmdbufs{0};
std::mutex g_race_stats_mutex;
GuestRaceStatsSnapshot g_race_stats_snapshot{};
GuestProfileHudSettings g_profile_hud_settings{};

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER

struct RenderApi {
#if defined(_WIN32)
  HMODULE handle = nullptr;
#else
  void* handle = nullptr;
#endif
  decltype(&shift_render_create) create = nullptr;
  decltype(&shift_render_destroy) destroy = nullptr;
  decltype(&shift_render_mount_content) mount_content = nullptr;
  decltype(&shift_render_set_world) set_world = nullptr;
  decltype(&shift_render_prewarm) prewarm = nullptr;
  decltype(&shift_render_prewarm_ex) prewarm_ex = nullptr;
  decltype(&shift_render_has_car_asset) has_car_asset = nullptr;
  decltype(&shift_render_prewarm_car) prewarm_car = nullptr;
  decltype(&shift_render_prime_spawn) prime_spawn = nullptr;
  decltype(&shift_render_reset_auto_exposure) reset_auto_exposure = nullptr;
  decltype(&shift_render_set_car_livery_rgba) set_car_livery_rgba = nullptr;
  decltype(&shift_render_set_car_livery_blocks) set_car_livery_blocks = nullptr;
  decltype(&shift_render_compose_car_livery) compose_car_livery = nullptr;
  decltype(&shift_render_clear_car_livery) clear_car_livery = nullptr;
  decltype(&shift_render_set_car_damage) set_car_damage = nullptr;
  decltype(&shift_render_trigger_collision_vfx) trigger_collision_vfx = nullptr;
  decltype(&shift_render_record_frame) record_frame = nullptr;
  decltype(&shift_render_set_quality) set_quality = nullptr;
  decltype(&shift_render_set_graphics) set_graphics = nullptr;
  decltype(&shift_render_trim_caches) trim_caches = nullptr;
  decltype(&shift_render_get_debug_stats) get_debug_stats = nullptr;
  decltype(&shift_fmv_open_file) fmv_open_file = nullptr;
  decltype(&shift_fmv_close) fmv_close = nullptr;
  decltype(&shift_fmv_update) fmv_update = nullptr;
  decltype(&shift_fmv_read_audio_stereo) fmv_read_audio_stereo = nullptr;
  decltype(&shift_fmv_record_frame) fmv_record_frame = nullptr;

  bool Load() {
    if (handle) return true;
    std::vector<std::filesystem::path> candidates;
    const std::string override_path = REXCVAR_GET(lavender_native_renderer_dll);
    if (!override_path.empty()) candidates.emplace_back(override_path);
#if defined(_WIN32)
    wchar_t exe_buf[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
      const auto exe_dir = std::filesystem::path(exe_buf).parent_path();
      candidates.push_back(exe_dir / "shift_forzatech_render.dll");
    }
    if (const char* env = std::getenv("LAVENDER_SHIFT_FORZATECH_RENDER_DLL"); env && *env) {
      candidates.emplace_back(env);
    }
#if defined(LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL)
    candidates.emplace_back(LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL);
#endif
#else
    if (const char* env = std::getenv("LAVENDER_SHIFT_FORZATECH_RENDER_DLL"); env && *env) {
      candidates.emplace_back(env);
    }
    candidates.emplace_back("libshift_forzatech_render.so");
#endif
    for (const auto& path : candidates) {
      std::error_code ec;
      if (!path.is_absolute() || std::filesystem::exists(path, ec)) {
#if defined(_WIN32)
        handle = LoadLibraryW(path.c_str());
#else
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        if (handle) {
          REXLOG_INFO("ForzaTech native renderer loaded: {}", path.string());
          break;
        }
      }
    }
    if (!handle) return false;
    auto sym = [&](const char* name) -> void* {
#if defined(_WIN32)
      return reinterpret_cast<void*>(GetProcAddress(handle, name));
#else
      return dlsym(handle, name);
#endif
    };
    create = reinterpret_cast<decltype(create)>(sym("shift_render_create"));
    destroy = reinterpret_cast<decltype(destroy)>(sym("shift_render_destroy"));
    mount_content = reinterpret_cast<decltype(mount_content)>(sym("shift_render_mount_content"));
    set_world = reinterpret_cast<decltype(set_world)>(sym("shift_render_set_world"));
    prewarm = reinterpret_cast<decltype(prewarm)>(sym("shift_render_prewarm"));
    prewarm_ex = reinterpret_cast<decltype(prewarm_ex)>(sym("shift_render_prewarm_ex"));
    has_car_asset = reinterpret_cast<decltype(has_car_asset)>(sym("shift_render_has_car_asset"));
    prewarm_car = reinterpret_cast<decltype(prewarm_car)>(sym("shift_render_prewarm_car"));
    prime_spawn = reinterpret_cast<decltype(prime_spawn)>(sym("shift_render_prime_spawn"));
    reset_auto_exposure =
        reinterpret_cast<decltype(reset_auto_exposure)>(sym("shift_render_reset_auto_exposure"));
    set_car_livery_rgba =
        reinterpret_cast<decltype(set_car_livery_rgba)>(sym("shift_render_set_car_livery_rgba"));
    set_car_livery_blocks = reinterpret_cast<decltype(set_car_livery_blocks)>(
        sym("shift_render_set_car_livery_blocks"));
    compose_car_livery =
        reinterpret_cast<decltype(compose_car_livery)>(sym("shift_render_compose_car_livery"));
    clear_car_livery =
        reinterpret_cast<decltype(clear_car_livery)>(sym("shift_render_clear_car_livery"));
    set_car_damage =
        reinterpret_cast<decltype(set_car_damage)>(sym("shift_render_set_car_damage"));
    trigger_collision_vfx = reinterpret_cast<decltype(trigger_collision_vfx)>(
        sym("shift_render_trigger_collision_vfx"));
    record_frame = reinterpret_cast<decltype(record_frame)>(sym("shift_render_record_frame"));
    set_quality = reinterpret_cast<decltype(set_quality)>(sym("shift_render_set_quality"));
    set_graphics = reinterpret_cast<decltype(set_graphics)>(sym("shift_render_set_graphics"));
    trim_caches = reinterpret_cast<decltype(trim_caches)>(sym("shift_render_trim_caches"));
    get_debug_stats =
        reinterpret_cast<decltype(get_debug_stats)>(sym("shift_render_get_debug_stats"));
    fmv_open_file = reinterpret_cast<decltype(fmv_open_file)>(sym("shift_fmv_open_file"));
    fmv_close = reinterpret_cast<decltype(fmv_close)>(sym("shift_fmv_close"));
    fmv_update = reinterpret_cast<decltype(fmv_update)>(sym("shift_fmv_update"));
    fmv_read_audio_stereo =
        reinterpret_cast<decltype(fmv_read_audio_stereo)>(sym("shift_fmv_read_audio_stereo"));
    fmv_record_frame = reinterpret_cast<decltype(fmv_record_frame)>(sym("shift_fmv_record_frame"));
    if (!create || !destroy || !mount_content || !set_world || !prewarm || !record_frame) {
      Unload();
      return false;
    }
    return true;
  }

  void Unload() {
    if (handle) {
#if defined(_WIN32)
      FreeLibrary(handle);
#else
      dlclose(handle);
#endif
      handle = nullptr;
    }
    create = nullptr;
    destroy = nullptr;
    mount_content = nullptr;
    set_world = nullptr;
    prewarm = nullptr;
    record_frame = nullptr;
  }
};

struct TargetSlot {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct LiveryMirrorEntry {
  uint64_t stable_id = 0;
  bool has_baked = false;
  uint32_t base_addr = 0;
  uint32_t data_format = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pitch_px = 0;
  uint32_t endian = 0;
  bool tiled = false;
};

struct DamageMirrorState {
  uint64_t stable_id = 0;
  float body_dirt = 0.0f;
  float tyre_dirt = 0.0f;
  float overall_damage = 0.0f;
  uint32_t detached_mask = 0;
  bool valid = false;
};

struct SceneSnapshot {
  static constexpr uint32_t kMaxCars = 32;
  static constexpr uint32_t kMaxBlips = 64;
  static constexpr uint32_t kMaxGpsRoute = 512;
  static constexpr uint32_t kMaxCheckpoints = 8;
  static constexpr uint32_t kMaxDrivingLine = 128;
  static constexpr uint32_t kMaxAnimatedObjects = 8;
  uint64_t seq = 0;
  bool valid_3d = false;
  bool is_showroom = false;
  bool host_ui_open = false;
  bool suppress_motion_blur = false;
  bool load_game_ready = false;
  bool pure_driving_stage4 = false;
  uint32_t game_mode = 0;
  uint32_t track_id = 0;
  uint32_t camera_mode = 0;
  bool is_paused = false;
  bool is_rewinding = false;
  bool race_started = false;
  float race_time_s = 0.0f;
  double view_proj_d[16]{};
  double eye_d[3]{};
  float near_plane = 0.25f;
  float far_plane = 20000.0f;
  float fov_y = 1.0472f;
  float proj00 = 1.0f;
  float proj11 = -1.0f;
  float time_of_day_sec = 45000.0f;
  float real_time_sec = 0.0f;
  float dt_sec = 1.0f / 60.0f;
  bool rearview_mirror_enabled = false;
  float mirror_vp[16]{};
  float mirror_eye[3]{};
  uint32_t car_count = 0;
  ShiftCarState cars[kMaxCars]{};
  LiveryMirrorEntry liveries[kMaxCars]{};
  DamageMirrorState car_damages[kMaxCars]{};
  DamageMirrorState player_damage{};
  uint32_t checkpoint_count = 0;
  ShiftCheckpointState checkpoints[kMaxCheckpoints]{};
  uint32_t driving_line_count = 0;
  ShiftDrivingLineVertex driving_line[kMaxDrivingLine]{};
  uint32_t animated_object_count = 0;
  ShiftAnimatedObjectState animated_objects[kMaxAnimatedObjects]{};
  ShiftDrivingHudState hud{};
  ShiftMinimapBlip hud_blips[kMaxBlips]{};
  ShiftHudLeaderboardRow hud_leaderboard[kMaxCars]{};
  uint32_t hud_gps_route_count = 0;
  ShiftHudRoutePoint hud_gps_route[kMaxGpsRoute]{};
};

// Map FH2 Tracks.id to Shift Engine world manifest name.
// Tracks 302 (UIThumbnail) and 303 (UIThumBig) render car-card RTTs and must stay on Xenos.
const char* ResolveWorldName(uint32_t track_id, bool& out_is_showroom, bool& out_is_thumbnail) {
  out_is_showroom = false;
  out_is_thumbnail = false;
  switch (track_id) {
    case 300u:
      out_is_showroom = true;
      return "uiautoshow";
    case 301u:
      out_is_showroom = true;
      return "uipaintshop";
    case 302u:
    case 303u:
      out_is_thumbnail = true;
      return nullptr;
    case 304u:
      out_is_showroom = true;
      return "uiworkshop";
    default:
      return "anthem";
  }
}

// Helpers to safely read big-endian guest memory on the render thread.
bool GuestReadable(rex::memory::Memory* mem, uint32_t addr, uint32_t size) {
  if (!mem || addr < 0x10000u || size == 0u || addr > UINT32_MAX - size) return false;
  auto* heap = mem->LookupHeap(addr);
  return heap &&
         heap->QueryRangeAccess(addr, addr + size - 1u) != rex::memory::PageAccess::kNoAccess;
}

uint32_t ReadBeU32(rex::memory::Memory* mem, uint32_t addr) {
  return rex::byte_swap(*mem->TranslateVirtual<uint32_t*>(addr));
}

uint8_t ReadU8(rex::memory::Memory* mem, uint32_t addr) {
  return *mem->TranslateVirtual<uint8_t*>(addr);
}

float ReadBeF32(rex::memory::Memory* mem, uint32_t addr) {
  const uint32_t bits = ReadBeU32(mem, addr);
  float v = 0.0f;
  std::memcpy(&v, &bits, sizeof(v));
  return v;
}

double ReadBeF64(rex::memory::Memory* mem, uint32_t addr) {
  uint64_t raw = 0;
  std::memcpy(&raw, mem->TranslateVirtual<const uint8_t*>(addr), sizeof(raw));
  raw = rex::byte_swap(raw);
  double v = 0.0;
  std::memcpy(&v, &raw, sizeof(v));
  return v;
}

uint32_t ReadGuestPtr(rex::memory::Memory* mem, uint32_t field, uint32_t target_size) {
  if (!GuestReadable(mem, field, 4u)) return 0u;
  const uint32_t ptr = ReadBeU32(mem, field);
  if ((ptr & 3u) != 0u) return 0u;
  return (ptr && GuestReadable(mem, ptr, target_size)) ? ptr : 0u;
}

void ReadGuestMsvcString(rex::memory::Memory* mem, uint32_t addr, char* out, size_t out_size) {
  if (!out || out_size == 0) return;
  out[0] = '\0';
  if (!GuestReadable(mem, addr, 28u)) return;
  const uint32_t len = ReadBeU32(mem, addr + 16u);
  const uint32_t cap = ReadBeU32(mem, addr + 20u);
  if (len == 0u || len > 128u || cap < len || cap > 4096u) return;
  const uint32_t data_addr = (cap < 16u) ? addr : ReadBeU32(mem, addr);
  if (!GuestReadable(mem, data_addr, len)) return;
  const size_t n = std::min(size_t(len), out_size - 1u);
  const auto* src = mem->TranslateVirtual<const char*>(data_addr);
  for (size_t i = 0; i < n; ++i) {
    const unsigned char c = static_cast<unsigned char>(src[i]);
    if (c < 0x20u || c > 0x7Eu) {
      out[0] = '\0';
      return;
    }
    out[i] = static_cast<char>(c);
  }
  out[n] = '\0';
}

bool ReadGuestUtf16ToAscii(rex::memory::Memory* mem, uint32_t waddr, char* out, size_t out_size) {
  if (!out || out_size < 2u || !waddr || (waddr & 1u) != 0u || !GuestReadable(mem, waddr, 4u)) return false;
  size_t n = 0u;
  const size_t max_chars = std::min<size_t>(out_size - 1u, 48u);
  for (size_t i = 0u; i < max_chars; ++i) {
    const uint32_t a = waddr + uint32_t(i * 2u);
    if (!GuestReadable(mem, a, 2u)) break;
    uint16_t ch = 0u;
    std::memcpy(&ch, mem->TranslateVirtual<const uint8_t*>(a), 2u);
    ch = rex::byte_swap(ch);
    if (ch == 0u) break;
    if (ch < 0x20u || ch > 0x024Fu) return false;
    out[n++] = (ch <= 0x7Eu) ? static_cast<char>(ch) : '?';
  }
  out[n] = '\0';
  return n >= 2u;
}

bool ReadGuestStringHandle(rex::memory::Memory* mem, uint32_t handle, char* out, size_t out_size) {
  if (!handle || !out || out_size < 2u || !GuestReadable(mem, handle, 16u)) return false;
  out[0] = '\0';
  // FH1 intrusive wide-string handle (sub_82CAC8D8 / sub_82CAC2C8):
  // +0 vtable, +4 UTF-16BE wchar_t* buffer, +8 capacity, +12 refcount.
  const uint32_t wptr = ReadGuestPtr(mem, handle + 4u, 4u);
  if (wptr && ReadGuestUtf16ToAscii(mem, wptr, out, out_size)) return true;
  for (uint32_t off : {8u, 12u}) {
    const uint32_t p = ReadGuestPtr(mem, handle + off, 4u);
    if (p && ReadGuestUtf16ToAscii(mem, p, out, out_size)) return true;
  }
  return false;
}

bool ReadGuestDriverName(rex::memory::Memory* mem, uint32_t rec_addr, uint32_t car_addr,
                         char* out, size_t out_size) {
  if (!out || out_size < 2u) return false;
  out[0] = '\0';
  // CRaceStatRecord + 40/+44 (copied via sub_82630200 from CCar + 12472/+12476)
  // store the intrusive UTF-16BE driver display-name handles.
  if (rec_addr) {
    for (uint32_t off : {40u, 44u}) {
      const uint32_t h = ReadGuestPtr(mem, rec_addr + off, 16u);
      if (h && ReadGuestStringHandle(mem, h, out, out_size)) return true;
    }
  }
  if (car_addr) {
    for (uint32_t off : {12472u, 12476u}) {
      const uint32_t h = ReadGuestPtr(mem, car_addr + off, 16u);
      if (h && ReadGuestStringHandle(mem, h, out, out_size)) return true;
    }
  }
  return false;
}

uint32_t ResolveGameComponent(rex::memory::Memory* mem, uint32_t idx_global_addr, size_t min_bytes) {
  if (!mem || !idx_global_addr) return 0u;
  const uint32_t game = ReadGuestPtr(mem, 0x83422224u, 8u);
  if (!game) return 0u;
  const uint32_t scene = ReadGuestPtr(mem, game + 4u, 0x78u);
  if (!scene) return 0u;
  const uint32_t registry = ReadGuestPtr(mem, scene + 116u, 4u);
  const uint32_t slots = registry ? ReadGuestPtr(mem, registry, 4u) : 0u;
  const uint32_t count = GuestReadable(mem, 0x83424B54u, 4u) ? ReadBeU32(mem, 0x83424B54u) : 0u;
  if (!slots || !count || !GuestReadable(mem, idx_global_addr, 4u)) return 0u;
  const uint32_t idx = ReadBeU32(mem, idx_global_addr);
  if (idx >= count || idx > 4096u) return 0u;
  return ReadGuestPtr(mem, slots + idx * 4u, min_bytes);
}

void ReadSatNavRoute(rex::memory::Memory* mem, const double player_pos[3], SceneSnapshot& out) {
  out.hud_gps_route_count = 0u;
  out.hud.has_gps_dest = 0u;
  const uint32_t satnav = ResolveGameComponent(mem, 0x83446998u, 608u);
  if (!satnav) return;
  const uint32_t state = ReadBeU32(mem, satnav + 584u);
  if (state != 3u) return;

  // Destination list: satnav+52 = RoadPoint*[], satnav+60 = count (sub_82999820).
  const uint32_t dest_arr = ReadGuestPtr(mem, satnav + 52u, 4u);
  const uint32_t dest_cnt = ReadBeU32(mem, satnav + 60u);
  if (dest_arr && dest_cnt > 0u && dest_cnt <= 64u) {
    const uint32_t dest_pt = ReadGuestPtr(mem, dest_arr + (dest_cnt - 1u) * 4u, 16u);
    if (dest_pt) {
      const float dx = ReadBeF32(mem, dest_pt + 4u);
      const float dz = ReadBeF32(mem, dest_pt + 12u);
      if (std::isfinite(dx) && std::isfinite(dz) && (std::fabs(dx) > 1e-2f || std::fabs(dz) > 1e-2f)) {
        out.hud.has_gps_dest = 1u;
        out.hud.gps_dest_x = double(dx);
        out.hud.gps_dest_z = double(dz);
      }
    }
  }

  // Segment linked-list vector at satnav+592..596, active cursor at satnav+588 (sub_82CD93A0).
  const uint32_t seg_beg = ReadBeU32(mem, satnav + 592u);
  const uint32_t seg_end = ReadBeU32(mem, satnav + 596u);
  if (seg_end <= seg_beg || ((seg_end - seg_beg) & 3u) != 0u || (seg_end - seg_beg) > 128u * 4u ||
      !GuestReadable(mem, seg_beg, seg_end - seg_beg)) {
    return;
  }
  const uint32_t seg_cnt = (seg_end - seg_beg) / 4u;
  const uint32_t cur_head0 = ReadGuestPtr(mem, satnav + 588u, 24u);
  uint32_t out_n = 0u;
  out.hud_gps_route[out_n++] = {player_pos[0], player_pos[2]};
  double last_x = player_pos[0], last_z = player_pos[2];
  uint32_t total_steps = 0u;
  for (uint32_t si = 0u; si < seg_cnt && out_n < SceneSnapshot::kMaxGpsRoute && total_steps < 2048u; ++si) {
    uint32_t node = (si == 0u && cur_head0) ? cur_head0 : ReadGuestPtr(mem, seg_beg + si * 4u, 24u);
    uint32_t guard = 0u;
    while (node && guard < 1024u && total_steps < 2048u && out_n < SceneSnapshot::kMaxGpsRoute) {
      ++guard;
      ++total_steps;
      const uint32_t road_pt = ReadGuestPtr(mem, node + 20u, 16u);
      if (road_pt) {
        const float px = ReadBeF32(mem, road_pt + 4u);
        const float pz = ReadBeF32(mem, road_pt + 12u);
        if (std::isfinite(px) && std::isfinite(pz)) {
          const double ddx = double(px) - last_x;
          const double ddz = double(pz) - last_z;
          if (ddx * ddx + ddz * ddz >= 16.0) {
            out.hud_gps_route[out_n++] = {double(px), double(pz)};
            last_x = double(px);
            last_z = double(pz);
          }
        }
      }
      const uint32_t next = ReadGuestPtr(mem, node + 4u, 24u);
      if (next == node) break;
      node = next;
    }
  }
  if (out.hud.has_gps_dest && out_n < SceneSnapshot::kMaxGpsRoute) {
    const double ddx = out.hud.gps_dest_x - last_x;
    const double ddz = out.hud.gps_dest_z - last_z;
    if (ddx * ddx + ddz * ddz >= 9.0) {
      out.hud_gps_route[out_n++] = {out.hud.gps_dest_x, out.hud.gps_dest_z};
    }
  }
  out.hud_gps_route_count = (out_n >= 2u) ? out_n : 0u;
}

bool ProbeNearestActivityPrompt(rex::memory::Memory* mem, const double player_pos[3],
                                ShiftDrivingHudState& hud, ShiftMinimapBlip* out_blips,
                                uint32_t& blip_count, uint32_t max_blips) {
  const uint32_t mgr = ResolveGameComponent(mem, 0x834467B4u, 256u);
  if (!mgr) return false;
  const uint32_t beg = ReadBeU32(mem, mgr + 0u);
  const uint32_t end = ReadBeU32(mem, mgr + 4u);
  const uint32_t count = (end - beg) / 4u;
  double best_d2 = 1e18;
  char best_name[64]{};
  char best_action[32]{};
  double best_pos[3]{};
  bool found = false;
  for (uint32_t i = 0u; i < count; ++i) {
    const uint32_t act = ReadGuestPtr(mem, beg + i * 4u, 244u);
    if (!act) continue;
    const float tx = ReadBeF32(mem, act + 112u);
    const float ty = ReadBeF32(mem, act + 116u);
    const float tz = ReadBeF32(mem, act + 120u);
    if (!std::isfinite(tx) || !std::isfinite(ty) || !std::isfinite(tz)) continue;
    if (std::fabs(tx) < 1e-2f && std::fabs(tz) < 1e-2f) continue;
    const double dx = double(tx) - player_pos[0];
    const double dy = double(ty) - player_pos[1];
    const double dz = double(tz) - player_pos[2];
    const double d2 = dx * dx + dz * dz;

    char raw_nm[64]{};
    ReadGuestMsvcString(mem, act + 16u, raw_nm, sizeof(raw_nm));
    std::string lo = raw_nm;
    for (char& c : lo) c = char(std::tolower(static_cast<unsigned char>(c)));
    const bool skip_prompt =
        lo.find("flyer") != std::string::npos || lo.find("speed") != std::string::npos ||
        lo.find("zone") != std::string::npos || lo.find("camera") != std::string::npos ||
        lo.find("barn") != std::string::npos || lo.find("gas") != std::string::npos ||
        lo.find("prstunt") != std::string::npos;

    // Emit nearby minimap POI blips (<= 1000 m) while scanning CActivityManager.
    if (out_blips && blip_count < max_blips && d2 <= 1000.0 * 1000.0 && raw_nm[0]) {
      ShiftMinimapBlip& pb = out_blips[blip_count++];
      pb = {};
      pb.world_x = double(tx);
      pb.world_z = double(tz);
      pb.world_y = ty;
      pb.kind = 3u;
      if (lo.find("festival") != std::string::npos || lo.find("hub") != std::string::npos) {
        pb.poi_icon_id = 0u;  // Festival Hub icon
        pb.color_rgba = 0xFF6103FFu;
      } else if (lo.find("outpost") != std::string::npos) {
        pb.poi_icon_id = 1u;  // Outpost
        pb.color_rgba = 0xFF38C4FFu;
      } else if (lo.find("garage") != std::string::npos || lo.find("workshop") != std::string::npos ||
                 lo.find("paintshop") != std::string::npos || lo.find("autoshow") != std::string::npos) {
        pb.poi_icon_id = 2u;  // Shop / Garage
        pb.color_rgba = 0xFFF2F4F8u;
      } else if (lo.find("speed") != std::string::npos || lo.find("camera") != std::string::npos) {
        pb.poi_icon_id = (lo.find("zone") != std::string::npos) ? 11u : 10u;
        pb.color_rgba = 0xFFFFB038u;
      } else if (lo.find("flyer") != std::string::npos || lo.find("sign") != std::string::npos) {
        pb.poi_icon_id = 12u;
        pb.color_rgba = 0xFF80F0FFu;
      } else if (lo.find("barn") != std::string::npos) {
        pb.poi_icon_id = 13u;
        pb.color_rgba = 0xFFE8B060u;
      } else {
        pb.poi_icon_id = 7u;  // Race / Event
        pb.color_rgba = 0xFF28E0FFu;
      }
    }

    if (skip_prompt) continue;
    const float raw_rad = ReadBeF32(mem, act + 144u);
    const double trig_r = (std::isfinite(raw_rad) && raw_rad >= 6.0f && raw_rad <= 60.0f)
                              ? std::clamp(double(raw_rad), 12.0, 45.0)
                              : 24.0;
    if (d2 > trig_r * trig_r || d2 >= best_d2 || std::fabs(dy) > 16.0) continue;

    char loc_title[64]{};
    char loc_cta[32]{};
    const uint32_t th = ReadGuestPtr(mem, act + 164u, 16u);
    const uint32_t ch = ReadGuestPtr(mem, act + 168u, 16u);
    if (th) ReadGuestStringHandle(mem, th, loc_title, sizeof(loc_title));
    if (ch) ReadGuestStringHandle(mem, ch, loc_cta, sizeof(loc_cta));
    if (!loc_title[0] && !raw_nm[0]) continue;

    best_d2 = d2;
    std::snprintf(best_name, sizeof(best_name), "%s", loc_title[0] ? loc_title : raw_nm);
    std::snprintf(best_action, sizeof(best_action), "%s", loc_cta[0] ? loc_cta : "ENTER");
    best_pos[0] = double(tx);
    best_pos[1] = double(ty) + 2.5;
    best_pos[2] = double(tz);
    found = true;
  }
  if (!found) return false;
  std::string pretty = best_name;
  for (char& c : pretty) {
    if (c == '_') c = ' ';
    else c = char(std::toupper(static_cast<unsigned char>(c)));
  }
  if (pretty.find("AUTOSHOW") != std::string::npos) pretty = "HORIZON AUTOSHOW";
  else if (pretty.find("PAINTSHOP") != std::string::npos) pretty = "HORIZON PAINTSHOP";
  else if (pretty.find("GARAGE") != std::string::npos || pretty.find("WORKSHOP") != std::string::npos) pretty = "DAK'S GARAGE";
  else if (pretty.find("FESTIVAL") != std::string::npos && pretty.size() < 22u) pretty = "HORIZON FESTIVAL";
  else if (pretty.find("OUTPOST") != std::string::npos && pretty.size() < 22u) pretty = "HORIZON OUTPOST";
  std::snprintf(hud.prompt_title, sizeof(hud.prompt_title), "%s", pretty.c_str());
  std::snprintf(hud.prompt_action, sizeof(hud.prompt_action), "%s", best_action[0] ? best_action : "ENTER");
  hud.prompt_world_pos[0] = float(best_pos[0]);
  hud.prompt_world_pos[1] = float(best_pos[1]);
  hud.prompt_world_pos[2] = float(best_pos[2]);
  hud.prompt_has_world_pos = 1u;
  return true;
}

void ReadCarPaint(rex::memory::Memory* mem, uint32_t car, ShiftCarState& cs) {
  // M0.1 confirmed chain (base & v4): car+12292 (CCarLiveryResource*) -> +148 (livery_data*)
  // -> +56 + 4*region (region 0 = body): +8 has_primary, +9 has_secondary, +12 primary ARGB,
  // +16 secondary ARGB, +36 finish (0=Normal, 1=Metallic, 2=Normal/Carbon, 3=Matte).
  const uint32_t livery_res = ReadGuestPtr(mem, car + 12292u, 168u);
  if (!livery_res) return;
  const uint32_t livery_data = ReadGuestPtr(mem, livery_res + 148u, 88u);
  if (!livery_data) return;
  const uint32_t body_region = ReadGuestPtr(mem, livery_data + 56u, 40u);
  if (!body_region) return;
  if (ReadU8(mem, body_region + 8u) != 0u) {
    const uint32_t argb = ReadBeU32(mem, body_region + 12u);
    cs.paint_rgb[0] = float((argb >> 16) & 0xFFu) / 255.0f;
    cs.paint_rgb[1] = float((argb >> 8) & 0xFFu) / 255.0f;
    cs.paint_rgb[2] = float(argb & 0xFFu) / 255.0f;
    cs.has_paint_override = 1u;
  }
  const uint32_t fin = ReadBeU32(mem, body_region + 36u);
  if (fin == 1u) {
    cs.paint_finish = 1u;  // Metallic
  } else if (fin == 3u) {
    cs.paint_finish = 2u;  // Matte
  } else {
    cs.paint_finish = 0u;  // Gloss / Normal
  }
}

uint32_t ResolveCarPresentation(rex::memory::Memory* mem, uint32_t car) {
  uint32_t iface = ReadGuestPtr(mem, car + 11668u, 16u);
  if (!iface) return 0u;
  constexpr uint32_t kDeferredVtable = 0x822503ACu;
  uint32_t vtbl = ReadBeU32(mem, iface);
  if (vtbl == kDeferredVtable) {
    iface = ReadGuestPtr(mem, iface + 4u, 5700u);
    if (!iface) return 0u;
    vtbl = ReadBeU32(mem, iface);
  }
  if (vtbl < 0x82000000u || vtbl >= 0x84000000u || (vtbl & 3u) != 0u) return 0u;
  return GuestReadable(mem, iface, 5700u) ? iface : 0u;
}

uint32_t ResolveCarModel(rex::memory::Memory* mem, uint32_t pres) {
  if (!pres) return 0u;
  constexpr uint32_t kModelOfs = 5676u;
  return ReadGuestPtr(mem, pres + kModelOfs, 33000u);
}

void ReadCarLiveryDescriptor(rex::memory::Memory* mem, uint32_t car_model, uint64_t stable_id,
                             LiveryMirrorEntry& out) {
  out = {};
  out.stable_id = stable_id;
  if (!car_model) return;
  if (ReadU8(mem, car_model + 985u) == 0u) return;
  uint32_t tex_res = ReadGuestPtr(mem, car_model + 928u + 8u, 176u);  // pristine LOD0
  if (!tex_res) tex_res = ReadGuestPtr(mem, car_model + 928u + 4u, 176u);
  if (!tex_res) return;
  const uint32_t ctex = ReadGuestPtr(mem, tex_res + 168u, 16u);
  if (!ctex) return;
  const uint32_t d3dtex = ReadGuestPtr(mem, ctex + 4u, 56u);
  if (!d3dtex) return;
  const uint32_t w0 = ReadBeU32(mem, d3dtex + 28u);
  const uint32_t w2 = ReadBeU32(mem, d3dtex + 36u);
  const uint32_t w3 = ReadBeU32(mem, d3dtex + 40u);
  const uint32_t base_addr = w2 & ~0xFFFu;
  const uint32_t fmt = w2 & 0x3Fu;
  const uint32_t w = (w3 & 0x1FFFu) + 1u;
  const uint32_t h = ((w3 >> 13) & 0x1FFFu) + 1u;
  if (!base_addr || w < 32u || h < 32u || w > 2048u || h > 2048u) return;
  out.has_baked = true;
  out.base_addr = base_addr;
  out.data_format = fmt;
  out.width = w;
  out.height = h;
  out.pitch_px = ((w0 >> 22) & 0x1FFu) * 32u;
  out.endian = (w2 >> 6) & 3u;
  out.tiled = (w0 >> 31) != 0u;
}

void ReadPlayerDamageState(rex::memory::Memory* mem, uint32_t car_model, uint64_t stable_id,
                           DamageMirrorState& out) {
  out = {};
  out.stable_id = stable_id;
  if (!car_model) return;
  const uint32_t begin = ReadBeU32(mem, car_model + 32844u);
  const uint32_t end = ReadBeU32(mem, car_model + 32848u);
  if (end <= begin || end - begin > 8u * 64u || !GuestReadable(mem, begin, end - begin)) return;
  float max_dmg = 0.0f;
  uint32_t detached_mask = 0u;
  uint32_t idx = 0u;
  for (uint32_t p = begin; p + 8u <= end && idx < 32u; p += 8u, ++idx) {
    const uint32_t part = ReadGuestPtr(mem, p, 268u);
    if (!part) continue;
    const uint8_t det = ReadU8(mem, part + 30u);
    if (det != 0u && idx < 5u) detached_mask |= (1u << idx);
    const float dmg = ReadBeF32(mem, part + 256u);
    if (std::isfinite(dmg) && dmg >= 0.0f && dmg <= 2.0f) {
      max_dmg = std::max(max_dmg, std::min(dmg, 1.0f));
    }
  }
  out.overall_damage = max_dmg;
  out.detached_mask = detached_mask;
  out.valid = true;
}

// Xbox 360 2D tile address (32x32 macro-tile, 8x8 micro-tile) for BC/RGBA blocks.
uint32_t XenosTile2D(uint32_t x, uint32_t y, uint32_t pitch_blocks, uint32_t log2_bpb) {
  const uint32_t macro = ((x >> 5) + (y >> 5) * ((pitch_blocks + 31u) >> 5)) << (log2_bpb + 7u);
  const uint32_t micro = (((x & 7u) + ((y & 6u) << 2)) << log2_bpb);
  const uint32_t offset = macro + ((micro & ~15u) << 1) + (micro & 15u) + ((y & 8u) << (3u + log2_bpb));
  return (((offset & ~511u) << 3) + ((offset & 448u) << 2) + (offset & 63u) +
          ((y & 16u) << 7) + (((((y & 8u) >> 2) + (x >> 3)) & 3u) << 6) + ((y & 1u) << 4u)) >>
         log2_bpb;
}

// Fast zero-decode Xenos untile + endian swap directly into Vulkan BC1/BC3/RGBA8 payload.
bool ExtractGuestLiveryBlocks(rex::memory::Memory* mem, const LiveryMirrorEntry& desc,
                              std::vector<uint8_t>& out, uint32_t& out_format) {
  if (!mem || !desc.has_baked || desc.width == 0u || desc.height == 0u) return false;
  if (desc.data_format == 0x12u || desc.data_format == 0x14u) {
    const bool is_dxt5 = (desc.data_format == 0x14u);
    const uint32_t bw = (desc.width + 3u) / 4u;
    const uint32_t bh = (desc.height + 3u) / 4u;
    const uint32_t pitch_hint_b = (desc.pitch_px >= desc.width) ? ((desc.pitch_px + 3u) / 4u) : bw;
    const uint32_t pitch_b = desc.tiled ? ((pitch_hint_b + 31u) & ~31u) : pitch_hint_b;
    const uint32_t h_b = desc.tiled ? ((bh + 31u) & ~31u) : bh;
    const uint32_t bpb = is_dxt5 ? 16u : 8u;
    const uint32_t log2_bpb = is_dxt5 ? 4u : 3u;
    if (!GuestReadable(mem, desc.base_addr, pitch_b * h_b * bpb)) return false;
    const auto* src = mem->TranslateVirtual<const uint8_t*>(desc.base_addr);
    out.resize(size_t(bw) * size_t(bh) * bpb);
    const bool swap16 = (desc.endian == 1u || desc.endian == 0u);  // Xenos DXT stores 8-in-16 BE
    const bool swap32 = (desc.endian == 2u);
    for (uint32_t by = 0; by < bh; ++by) {
      for (uint32_t bx = 0; bx < bw; ++bx) {
        const uint32_t bi = desc.tiled ? XenosTile2D(bx, by, pitch_b, log2_bpb) : (by * pitch_b + bx);
        const uint8_t* s = src + size_t(bi) * bpb;
        uint8_t* d = out.data() + (size_t(by) * bw + bx) * bpb;
        if (swap32) {
          for (uint32_t k = 0; k < bpb; k += 4u) {
            d[k + 0] = s[k + 3];
            d[k + 1] = s[k + 2];
            d[k + 2] = s[k + 1];
            d[k + 3] = s[k + 0];
          }
        } else if (swap16) {
          for (uint32_t k = 0; k < bpb; k += 2u) {
            d[k + 0] = s[k + 1];
            d[k + 1] = s[k + 0];
          }
        } else {
          std::memcpy(d, s, bpb);
        }
      }
    }
    out_format = is_dxt5 ? SHIFT_LIVERY_FMT_BC3 : SHIFT_LIVERY_FMT_BC1;
    return true;
  }
  if (desc.data_format == 0x06u) {
    const uint32_t pitch_hint = (desc.pitch_px >= desc.width) ? desc.pitch_px : desc.width;
    const uint32_t pitch = desc.tiled ? ((pitch_hint + 31u) & ~31u) : pitch_hint;
    const uint32_t h_al = desc.tiled ? ((desc.height + 31u) & ~31u) : desc.height;
    if (!GuestReadable(mem, desc.base_addr, pitch * h_al * 4u)) return false;
    const auto* src = mem->TranslateVirtual<const uint32_t*>(desc.base_addr);
    out.resize(size_t(desc.width) * size_t(desc.height) * 4u);
    for (uint32_t y = 0; y < desc.height; ++y) {
      for (uint32_t x = 0; x < desc.width; ++x) {
        const uint32_t idx = desc.tiled ? XenosTile2D(x, y, pitch, 2u) : (y * pitch + x);
        const uint32_t px = rex::byte_swap(src[idx]);
        uint8_t* d = &out[(size_t(y) * desc.width + x) * 4u];
        d[0] = uint8_t((px >> 16) & 0xFFu);
        d[1] = uint8_t((px >> 8) & 0xFFu);
        d[2] = uint8_t(px & 0xFFu);
        d[3] = uint8_t((px >> 24) & 0xFFu);
      }
    }
    out_format = SHIFT_LIVERY_FMT_RGBA8;
    return true;
  }
  return false;
}

void DecodeRgb565(uint16_t c, uint8_t out[3]) {
  out[0] = uint8_t((((c >> 11) & 31u) * 255u + 15u) / 31u);
  out[1] = uint8_t((((c >> 5) & 63u) * 255u + 31u) / 63u);
  out[2] = uint8_t(((c & 31u) * 255u + 15u) / 31u);
}

bool DecodeGuestLiveryToRgba(rex::memory::Memory* mem, const LiveryMirrorEntry& desc,
                             std::vector<uint8_t>& rgba_out) {
  if (!mem || !desc.has_baked || desc.width == 0u || desc.height == 0u) return false;
  // Xbox 360 D3DFMT codes: 0x12=DXT1 (8 B/block), 0x14=DXT5 (16 B/block), 0x06=A8R8G8B8 (4 B/px).
  if (desc.data_format != 0x12u && desc.data_format != 0x14u && desc.data_format != 0x06u) {
    return false;
  }
  rgba_out.assign(size_t(desc.width) * size_t(desc.height) * 4u, 255u);
  if (desc.data_format == 0x06u) {
    const uint32_t pitch = desc.tiled ? ((desc.width + 31u) & ~31u) : desc.width;
    const uint32_t h_al = desc.tiled ? ((desc.height + 31u) & ~31u) : desc.height;
    if (!GuestReadable(mem, desc.base_addr, pitch * h_al * 4u)) return false;
    const auto* src = mem->TranslateVirtual<const uint32_t*>(desc.base_addr);
    for (uint32_t y = 0; y < desc.height; ++y) {
      for (uint32_t x = 0; x < desc.width; ++x) {
        const uint32_t idx = desc.tiled ? XenosTile2D(x, y, pitch, 2u) : (y * pitch + x);
        const uint32_t px = rex::byte_swap(src[idx]);
        uint8_t* d = &rgba_out[(size_t(y) * desc.width + x) * 4u];
        d[0] = uint8_t((px >> 16) & 0xFFu);
        d[1] = uint8_t((px >> 8) & 0xFFu);
        d[2] = uint8_t(px & 0xFFu);
        d[3] = uint8_t((px >> 24) & 0xFFu);
      }
    }
    return true;
  }
  const bool is_dxt5 = (desc.data_format == 0x14u);
  const uint32_t bw = (desc.width + 3u) / 4u;
  const uint32_t bh = (desc.height + 3u) / 4u;
  const uint32_t pitch_b = desc.tiled ? ((bw + 31u) & ~31u) : bw;
  const uint32_t h_b = desc.tiled ? ((bh + 31u) & ~31u) : bh;
  const uint32_t bpb = is_dxt5 ? 16u : 8u;
  const uint32_t log2_bpb = is_dxt5 ? 4u : 3u;
  if (!GuestReadable(mem, desc.base_addr, pitch_b * h_b * bpb)) return false;
  const auto* src = mem->TranslateVirtual<const uint8_t*>(desc.base_addr);
  for (uint32_t by = 0; by < bh; ++by) {
    for (uint32_t bx = 0; bx < bw; ++bx) {
      const uint32_t bi = desc.tiled ? XenosTile2D(bx, by, pitch_b, log2_bpb) : (by * pitch_b + bx);
      const uint8_t* blk = src + size_t(bi) * bpb;
      // Xbox 360 stores BC blocks 16-bit endian-swapped.
      auto rd16 = [](const uint8_t* p) -> uint16_t { return uint16_t((uint16_t(p[0]) << 8) | p[1]); };
      uint8_t alpha_lut[8]{255, 255, 255, 255, 255, 255, 255, 255};
      uint64_t alpha_bits = 0;
      const uint8_t* cblk = blk;
      if (is_dxt5) {
        const uint16_t a01 = rd16(blk);
        const uint8_t a0 = uint8_t(a01 & 0xFFu);
        const uint8_t a1 = uint8_t(a01 >> 8);
        alpha_lut[0] = a0;
        alpha_lut[1] = a1;
        if (a0 > a1) {
          for (int k = 1; k <= 6; ++k) alpha_lut[k + 1] = uint8_t(((7 - k) * a0 + k * a1) / 7);
        } else {
          for (int k = 1; k <= 4; ++k) alpha_lut[k + 1] = uint8_t(((5 - k) * a0 + k * a1) / 5);
          alpha_lut[6] = 0u;
          alpha_lut[7] = 255u;
        }
        alpha_bits = uint64_t(rd16(blk + 2)) | (uint64_t(rd16(blk + 4)) << 16) |
                     (uint64_t(rd16(blk + 6)) << 32);
        cblk = blk + 8;
      }
      const uint16_t c0 = rd16(cblk);
      const uint16_t c1 = rd16(cblk + 2);
      uint8_t pal[4][4]{};
      DecodeRgb565(c0, pal[0]);
      DecodeRgb565(c1, pal[1]);
      pal[0][3] = pal[1][3] = pal[2][3] = pal[3][3] = 255u;
      if (c0 > c1 || is_dxt5) {
        for (int ch = 0; ch < 3; ++ch) {
          pal[2][ch] = uint8_t((2u * pal[0][ch] + pal[1][ch]) / 3u);
          pal[3][ch] = uint8_t((pal[0][ch] + 2u * pal[1][ch]) / 3u);
        }
      } else {
        for (int ch = 0; ch < 3; ++ch) pal[2][ch] = uint8_t((pal[0][ch] + pal[1][ch]) / 2u);
        pal[3][3] = 0u;
      }
      const uint32_t cbits = uint32_t(rd16(cblk + 4)) | (uint32_t(rd16(cblk + 6)) << 16);
      for (uint32_t py = 0; py < 4u; ++py) {
        const uint32_t y = by * 4u + py;
        if (y >= desc.height) continue;
        for (uint32_t px = 0; px < 4u; ++px) {
          const uint32_t x = bx * 4u + px;
          if (x >= desc.width) continue;
          const uint32_t pidx = py * 4u + px;
          const uint32_t ci = (cbits >> (pidx * 2u)) & 3u;
          uint8_t* d = &rgba_out[(size_t(y) * desc.width + x) * 4u];
          d[0] = pal[ci][0];
          d[1] = pal[ci][1];
          d[2] = pal[ci][2];
          d[3] = is_dxt5 ? alpha_lut[(alpha_bits >> (pidx * 3u)) & 7u] : pal[ci][3];
        }
      }
    }
  }
  return true;
}

void BuildRearviewMirrorVp(const float rx[3], const float ry[3], const float rz[3],
                           const double car_pos[3], float out_vp[16], float out_eye[3]) {
  // Look backward along -rz from interior mirror height (car_pos is hub plane, +0.85 m = ~1.14 m above road).
  const double ex = car_pos[0] + ry[0] * 0.85 + rz[0] * 0.20;
  const double ey = car_pos[1] + ry[1] * 0.85 + rz[1] * 0.20;
  const double ez = car_pos[2] + ry[2] * 0.85 + rz[2] * 0.20;
  out_eye[0] = float(ex);
  out_eye[1] = float(ey);
  out_eye[2] = float(ez);
  // Right-handed rear-facing camera (det = +1 so world triangles are not backface-culled;
  // showroom_frag.glsl already mirrors horizontal U via 1.0 - u_loc).
  const double r[3] = {-rx[0], -rx[1], -rx[2]};
  const double u[3] = {ry[0], ry[1], ry[2]};
  const double f[3] = {-rz[0], -rz[1], -rz[2]};
  double view[16]{};
  view[0] = r[0]; view[4] = r[1]; view[8] = r[2];
  view[12] = -(r[0] * ex + r[1] * ey + r[2] * ez);
  view[1] = u[0]; view[5] = u[1]; view[9] = u[2];
  view[13] = -(u[0] * ex + u[1] * ey + u[2] * ez);
  view[2] = -f[0]; view[6] = -f[1]; view[10] = -f[2];
  view[14] = (f[0] * ex + f[1] * ey + f[2] * ez);
  view[15] = 1.0;
  const double fov = 55.0 * 3.14159265358979323846 / 180.0;
  const double fv = 1.0 / std::tan(fov * 0.5);
  const double aspect = 2.6;
  const double zn = 0.25, zf = 2500.0;
  double proj[16]{};
  proj[0] = fv / aspect;
  proj[5] = -fv;
  proj[10] = zn / (zf - zn);
  proj[11] = -1.0;
  proj[14] = (zf * zn) / (zf - zn);
  for (int c = 0; c < 4; ++c) {
    for (int row = 0; row < 4; ++row) {
      out_vp[c * 4 + row] = float(proj[0 * 4 + row] * view[c * 4 + 0] +
                                  proj[1 * 4 + row] * view[c * 4 + 1] +
                                  proj[2 * 4 + row] * view[c * 4 + 2] +
                                  proj[3 * 4 + row] * view[c * 4 + 3]);
    }
  }
}

bool ComputeCarCheckpointProgress(rex::memory::Memory* mem, uint32_t car_addr,
                                  const double car_pos[3], float& out_progress_01) {
  if (!car_addr) return false;
  const uint32_t tracker = ReadGuestPtr(mem, car_addr + 11744u, 112u);
  if (!tracker) return false;
  const uint32_t begin = ReadBeU32(mem, tracker + 20u);
  const uint32_t end = ReadBeU32(mem, tracker + 24u);
  if (end <= begin || (end - begin) % 144u != 0u) return false;
  const uint32_t total = (end - begin) / 144u;
  if (total == 0u || total > 256u || !GuestReadable(mem, begin, end - begin)) return false;
  const int32_t next_gate = int32_t(ReadBeU32(mem, tracker + 36u));
  if (next_gate < 0 || uint32_t(next_gate) >= total) return false;
  const uint32_t cp = begin + uint32_t(next_gate) * 144u;
  float next_p = ReadBeF32(mem, cp + 80u);
  if (!std::isfinite(next_p) || next_p < 0.0f || next_p > 1.05f) {
    next_p = float(next_gate + 1) / float(total);
  }
  float prev_p = 0.0f;
  double prev_x = car_pos[0], prev_z = car_pos[2];
  if (next_gate > 0) {
    const uint32_t pcp = begin + uint32_t(next_gate - 1) * 144u;
    const float pp = ReadBeF32(mem, pcp + 80u);
    prev_p = (std::isfinite(pp) && pp >= 0.0f && pp <= next_p) ? pp : (float(next_gate) / float(total));
    prev_x = double(ReadBeF32(mem, pcp + 0u));
    prev_z = double(ReadBeF32(mem, pcp + 8u));
  }
  const double nx = double(ReadBeF32(mem, cp + 0u));
  const double nz = double(ReadBeF32(mem, cp + 8u));
  float frac = 0.0f;
  if (std::isfinite(nx) && std::isfinite(nz)) {
    const double seg = std::max(1.0, std::hypot(nx - prev_x, nz - prev_z));
    const double rem = std::hypot(nx - car_pos[0], nz - car_pos[2]);
    frac = std::clamp(float(1.0 - rem / seg), 0.0f, 1.0f);
  }
  out_progress_01 = std::clamp(prev_p + (next_p - prev_p) * frac, 0.0f, 1.0f);
  return true;
}

void ReadPlayerCheckpoints(rex::memory::Memory* mem, uint32_t player_car, SceneSnapshot& out) {
  out.checkpoint_count = 0;
  const uint32_t tracker = ReadGuestPtr(mem, player_car + 11744u, 112u);
  if (!tracker) return;
  const uint32_t begin = ReadBeU32(mem, tracker + 20u);
  const uint32_t end = ReadBeU32(mem, tracker + 24u);
  if (end <= begin || (end - begin) % 144u != 0u) return;
  const uint32_t total = (end - begin) / 144u;
  if (total == 0u || total > 256u || !GuestReadable(mem, begin, end - begin)) return;
  const int32_t next_gate = int32_t(ReadBeU32(mem, tracker + 36u));
  if (next_gate < 0 || uint32_t(next_gate) >= total) return;
  const uint32_t ind_mode = std::clamp(ReadBeU32(mem, tracker + 100u), 1u, 2u);
  const bool final_lap =
      (!out.hud.circuit || out.hud.total_laps <= 1 || out.hud.lap >= out.hud.total_laps);
  const uint32_t emit_gates = std::min<uint32_t>(2u, total - uint32_t(next_gate));
  for (uint32_t gi = 0u; gi < emit_gates && out.checkpoint_count < SceneSnapshot::kMaxCheckpoints; ++gi) {
    const uint32_t gate_idx = uint32_t(next_gate) + gi;
    const uint32_t cp = begin + gate_idx * 144u;
    const float cx = ReadBeF32(mem, cp + 0u);
    const float cy = ReadBeF32(mem, cp + 4u);
    const float cz = ReadBeF32(mem, cp + 8u);
    const float lx = ReadBeF32(mem, cp + 16u);
    const float lz = ReadBeF32(mem, cp + 24u);
    const float rx = ReadBeF32(mem, cp + 32u);
    const float rz = ReadBeF32(mem, cp + 40u);
    const float iax = ReadBeF32(mem, cp + 48u);
    const float iay = ReadBeF32(mem, cp + 52u);
    const float iaz = ReadBeF32(mem, cp + 56u);
    const float ibx = ReadBeF32(mem, cp + 64u);
    const float iby = ReadBeF32(mem, cp + 68u);
    const float ibz = ReadBeF32(mem, cp + 72u);
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz)) continue;
    const float dx = rx - lx;
    const float dz = rz - lz;
    ShiftCheckpointState& dst = out.checkpoints[out.checkpoint_count++];
    dst = {};
    dst.center[0] = cx;
    dst.center[1] = cy;
    dst.center[2] = cz;
    dst.heading_rad = std::atan2(dx, -dz);
    dst.width_m = std::clamp(std::sqrt(dx * dx + dz * dz), 6.0f, 40.0f);
    dst.is_active = (gi == 0u) ? 1u : 0u;
    dst.is_finish = (final_lap && gate_idx + 1u == total) ? 1u : 0u;
    dst.indicator_count = (dst.is_finish || ind_mode >= 2u) ? 2u : 1u;
    const bool valid_a = std::isfinite(iax) && std::isfinite(iay) && std::isfinite(iaz) &&
                         (std::fabs(iax) > 0.01f || std::fabs(iaz) > 0.01f);
    const bool valid_b = std::isfinite(ibx) && std::isfinite(iby) && std::isfinite(ibz) &&
                         (std::fabs(ibx) > 0.01f || std::fabs(ibz) > 0.01f);
    dst.indicator_a[0] = valid_a ? iax : lx;
    dst.indicator_a[1] = valid_a ? iay : cy;
    dst.indicator_a[2] = valid_a ? iaz : lz;
    dst.indicator_b[0] = valid_b ? ibx : rx;
    dst.indicator_b[1] = valid_b ? iby : cy;
    dst.indicator_b[2] = valid_b ? ibz : rz;
    if (dst.is_finish) {
      dst.accent_rgb[0] = 0.95f; dst.accent_rgb[1] = 0.18f; dst.accent_rgb[2] = 0.15f;
    } else {
      dst.accent_rgb[0] = 1.0f; dst.accent_rgb[1] = 0.62f; dst.accent_rgb[2] = 0.08f;
    }
  }
}

void ReadDrivingLine(rex::memory::Memory* mem, const double player_pos[3], SceneSnapshot& out) {
  out.driving_line_count = 0;
  (void)mem;
  (void)player_pos;
  const uint32_t rl = 0u;
  if (!rl) return;
  // CRaceLineRenderer is 60 bytes (constructor sub_8259E588): rl + 36 = vector.begin,
  // rl + 40 = vector.end (80 B/SRaceLineNode). sub_825A1CB0 empties the vector when
  // driving line is off or outside an active route.
  const uint32_t begin = ReadBeU32(mem, rl + 36u);
  const uint32_t end = ReadBeU32(mem, rl + 40u);
  if (end <= begin || (end - begin) % 80u != 0u) return;
  const uint32_t total = (end - begin) / 80u;
  if (total < 2u || total > 16384u || !GuestReadable(mem, begin, end - begin)) return;

  const uint32_t emit_count = std::min<uint32_t>(SceneSnapshot::kMaxDrivingLine, total);
  float local_arc[SceneSnapshot::kMaxDrivingLine]{};
  float pos_x[SceneSnapshot::kMaxDrivingLine]{};
  float pos_y[SceneSnapshot::kMaxDrivingLine]{};
  float pos_z[SceneSnapshot::kMaxDrivingLine]{};
  float acc = 0.0f;
  double best_d2 = 1e30;
  uint32_t best = 0u;
  for (uint32_t i = 0u; i < emit_count; ++i) {
    const uint32_t n = begin + i * 80u;
    pos_x[i] = ReadBeF32(mem, n + 0u);
    pos_y[i] = ReadBeF32(mem, n + 4u);
    pos_z[i] = ReadBeF32(mem, n + 8u);
    if (!std::isfinite(pos_x[i]) || !std::isfinite(pos_y[i]) || !std::isfinite(pos_z[i])) {
      return;
    }
    if (i > 0u) {
      const float dx = pos_x[i] - pos_x[i - 1u];
      const float dy = pos_y[i] - pos_y[i - 1u];
      const float dz = pos_z[i] - pos_z[i - 1u];
      const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (std::isfinite(d) && d < 50.0f) acc += d;
    }
    local_arc[i] = acc;
    const double cdx = double(pos_x[i]) - player_pos[0];
    const double cdz = double(pos_z[i]) - player_pos[2];
    const double cd2 = cdx * cdx + cdz * cdz;
    if (cd2 < best_d2) {
      best_d2 = cd2;
      best = i;
    }
  }
  if (best_d2 > 22500.0) return;  // >150m away from driving line

  // Keep chevron phase world-locked as the guest ~114-node sliding window advances along the route.
  static bool s_has_anchor = false;
  static double s_anchor_pos[3]{};
  static double s_anchor_s = 0.0;
  double s_base = 0.0;
  if (s_has_anchor) {
    uint32_t nearest_anchor = 0u;
    double nearest_d2 = 1e30;
    for (uint32_t i = 0u; i < emit_count; ++i) {
      const double dx = double(pos_x[i]) - s_anchor_pos[0];
      const double dz = double(pos_z[i]) - s_anchor_pos[2];
      const double d2 = dx * dx + dz * dz;
      if (d2 < nearest_d2) {
        nearest_d2 = d2;
        nearest_anchor = i;
      }
    }
    if (nearest_d2 < 400.0) {
      // Project residual onto local ribbon tangent for sub-node world-locking.
      const uint32_t j0 = (nearest_anchor > 0u) ? (nearest_anchor - 1u) : nearest_anchor;
      const uint32_t j1 = (nearest_anchor + 1u < emit_count) ? (nearest_anchor + 1u) : nearest_anchor;
      double tx = double(pos_x[j1]) - double(pos_x[j0]);
      double tz = double(pos_z[j1]) - double(pos_z[j0]);
      const double tlen = std::hypot(tx, tz);
      double proj = 0.0;
      if (tlen > 1e-4) {
        tx /= tlen;
        tz /= tlen;
        proj = (double(pos_x[nearest_anchor]) - s_anchor_pos[0]) * tx +
               (double(pos_z[nearest_anchor]) - s_anchor_pos[2]) * tz;
      }
      s_base = s_anchor_s + proj - double(local_arc[nearest_anchor]);
    }
  }
  s_anchor_pos[0] = double(pos_x[best]);
  s_anchor_pos[1] = double(pos_y[best]);
  s_anchor_pos[2] = double(pos_z[best]);
  s_anchor_s = s_base + double(local_arc[best]);
  s_has_anchor = true;
  // Keep arc-length bounded modulo 420m (exact multiple of 4.2m chevron pitch) to preserve float precision.
  constexpr double kWrapPeriodM = 420.0;
  double s_base_mod = std::fmod(s_base, kWrapPeriodM);
  if (s_base_mod < 0.0) s_base_mod += kWrapPeriodM;
  s_anchor_s = s_base_mod + double(local_arc[best]);

  for (uint32_t i = 0u; i < emit_count; ++i) {
    const uint32_t n = begin + i * 80u;
    const uint32_t argb = ReadBeU32(mem, n + 64u);
    const float a = float((argb >> 24) & 0xFFu) / 255.0f;
    ShiftDrivingLineVertex& v = out.driving_line[out.driving_line_count++];
    v.position[0] = pos_x[i];
    v.position[1] = pos_y[i];
    v.position[2] = pos_z[i];
    v.half_width[0] = ReadBeF32(mem, n + 32u);
    v.half_width[1] = ReadBeF32(mem, n + 36u);
    v.half_width[2] = ReadBeF32(mem, n + 40u);
    v.normal[0] = ReadBeF32(mem, n + 48u);
    v.normal[1] = ReadBeF32(mem, n + 52u);
    v.normal[2] = ReadBeF32(mem, n + 56u);
    v.arc_length_m = float(s_base_mod + double(local_arc[i]));
    v.color_rgba[0] = float((argb >> 16) & 0xFFu) / 255.0f;
    v.color_rgba[1] = float((argb >> 8) & 0xFFu) / 255.0f;
    v.color_rgba[2] = float(argb & 0xFFu) / 255.0f;
    v.color_rgba[3] = a;
  }
}

void BasisRowsToQuat(const float rx[3], const float ry[3], const float rz[3], float out_q[4]) {
  // Body local axes in world coordinates form the columns of rotation matrix R.
  const float r00 = rx[0], r01 = ry[0], r02 = rz[0];
  const float r10 = rx[1], r11 = ry[1], r12 = rz[1];
  const float r20 = rx[2], r21 = ry[2], r22 = rz[2];
  const float trace = r00 + r11 + r22;
  if (trace > 0.0f) {
    const float s = std::sqrt(trace + 1.0f) * 2.0f;
    out_q[3] = 0.25f * s;
    out_q[0] = (r21 - r12) / s;
    out_q[1] = (r02 - r20) / s;
    out_q[2] = (r10 - r01) / s;
  } else if (r00 > r11 && r00 > r22) {
    const float s = std::sqrt(std::max(1.0f + r00 - r11 - r22, 1e-8f)) * 2.0f;
    out_q[3] = (r21 - r12) / s;
    out_q[0] = 0.25f * s;
    out_q[1] = (r01 + r10) / s;
    out_q[2] = (r02 + r20) / s;
  } else if (r11 > r22) {
    const float s = std::sqrt(std::max(1.0f + r11 - r00 - r22, 1e-8f)) * 2.0f;
    out_q[3] = (r02 - r20) / s;
    out_q[0] = (r01 + r10) / s;
    out_q[1] = 0.25f * s;
    out_q[2] = (r12 + r21) / s;
  } else {
    const float s = std::sqrt(std::max(1.0f + r22 - r00 - r11, 1e-8f)) * 2.0f;
    out_q[3] = (r10 - r01) / s;
    out_q[0] = (r02 + r20) / s;
    out_q[1] = (r12 + r21) / s;
    out_q[2] = 0.25f * s;
  }
  const float len = std::sqrt(out_q[0] * out_q[0] + out_q[1] * out_q[1] +
                              out_q[2] * out_q[2] + out_q[3] * out_q[3]);
  if (len > 1e-6f) {
    const float inv = (out_q[3] < 0.0f ? -1.0f : 1.0f) / len;
    for (int i = 0; i < 4; ++i) out_q[i] *= inv;
  } else {
    out_q[0] = out_q[1] = out_q[2] = 0.0f;
    out_q[3] = 1.0f;
  }
}

bool IsValidGuestViewMatrix(const float v_guest[16], const double eye[3]) {
  for (int i = 0; i < 16; ++i) {
    if (!std::isfinite(v_guest[i])) return false;
  }
  for (int i = 0; i < 3; ++i) {
    if (!std::isfinite(eye[i])) return false;
  }
  const double r2 = double(v_guest[0]) * v_guest[0] + double(v_guest[4]) * v_guest[4] +
                    double(v_guest[8]) * v_guest[8];
  const double u2 = double(v_guest[1]) * v_guest[1] + double(v_guest[5]) * v_guest[5] +
                    double(v_guest[9]) * v_guest[9];
  const double f2 = double(v_guest[2]) * v_guest[2] + double(v_guest[6]) * v_guest[6] +
                    double(v_guest[10]) * v_guest[10];
  if (r2 < 0.25 || r2 > 4.0 || u2 < 0.25 || u2 > 4.0 || f2 < 0.25 || f2 > 4.0) return false;
  const double e2 = eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2];
  return e2 > 1.0 && e2 < 1.0e11;
}

void BuildVulkanVpFromGuestView(const float v_guest[16], float fov_rad, float aspect,
                                double near_plane, double out_vp[16], double out_eye[3],
                                float& out_proj00, float& out_proj11) {
  // Guest controller+0xF0 is a row-vector world-to-camera matrix (columns = right, up, fwd).
  const double rx = v_guest[0], ry = v_guest[4], rz = v_guest[8], rt = v_guest[12];
  const double ux = v_guest[1], uy = v_guest[5], uz = v_guest[9], ut = v_guest[13];
  const double fx = v_guest[2], fy = v_guest[6], fz = v_guest[10], ft = v_guest[14];
  out_eye[0] = -(rt * rx + ut * ux + ft * fx);
  out_eye[1] = -(rt * ry + ut * uy + ft * fy);
  out_eye[2] = -(rt * rz + ut * uz + ft * fz);

  // Shift Engine column-major view matrix (render_depth.cpp:74-86):
  // row 0 = +right, row 1 = +up, row 2 = -fwd.
  double view[16]{};
  view[0] = rx;
  view[4] = ry;
  view[8] = rz;
  view[12] = rt;
  view[1] = ux;
  view[5] = uy;
  view[9] = uz;
  view[13] = ut;
  view[2] = -fx;
  view[6] = -fy;
  view[10] = -fz;
  view[14] = -ft;
  view[15] = 1.0;

  constexpr double kMaxFov = 170.0 * 3.14159265358979323846 / 180.0;
  const double scale = REXCVAR_GET(lavender_fov_scale);
  double eff_fov = double(fov_rad);
  if (!(eff_fov > 0.05 && eff_fov < 3.05)) eff_fov = 60.0 * 3.14159265358979323846 / 180.0;
  if (scale != 1.0) eff_fov = std::min(eff_fov * scale, std::max(eff_fov, kMaxFov));
  const double f = 1.0 / std::tan(eff_fov * 0.5);
  const double safe_aspect = std::max(double(aspect), 0.25);
  const double zn = near_plane;
  const double zf = 20000.0;
  double proj[16]{};
  proj[0] = f / safe_aspect;
  proj[5] = -f;
  // Match Xbox 360 D3D9 half-pixel center (-0.5 guest px at 1280x720 = -1.0 px at 2x 2560x1440).
  // Since proj[11] = -1.0 (w_clip = -z_view), +proj[8] shifts x_ndc by -proj[8] (left) and
  // +proj[9] shifts y_ndc by -proj[9] (up).
  proj[8] = 1.0 / 1280.0;
  proj[9] = 1.0 / 720.0;
  proj[10] = zn / (zf - zn);
  proj[11] = -1.0;
  proj[14] = (zf * zn) / (zf - zn);
  out_proj00 = float(proj[0]);
  out_proj11 = float(proj[5]);

  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      out_vp[c * 4 + r] = proj[0 * 4 + r] * view[c * 4 + 0] + proj[1 * 4 + r] * view[c * 4 + 1] +
                          proj[2 * 4 + r] * view[c * 4 + 2] + proj[3 * 4 + r] * view[c * 4 + 3];
    }
  }
}

bool IsTemporalUpscalerActive() {
  const std::string eff = rex::cvar::GetFlagByName("present_effect");
  return eff == "dlss" || eff == "fsr2" || eff == "fsr3" || eff == "taa";
}

uint32_t RoundEvenClamped(double v, uint32_t lo, uint32_t hi) {
  const uint32_t rounded = uint32_t(std::lround(v));
  const uint32_t even = rounded & ~1u;
  return std::clamp(even, lo, hi);
}

struct NativeFrameSizing {
  uint32_t render_w = 1280u;
  uint32_t render_h = 720u;
  uint32_t display_w = 1280u;
  uint32_t display_h = 720u;
  bool pre_scaled = false;
};

NativeFrameSizing ComputeNativeFrameSizing(const rex::system::NativePreSwapRequest& req,
                                           uint32_t compare_mode) {
  NativeFrameSizing s;
  if (compare_mode != 0u) {
    s.render_w = req.width;
    s.render_h = req.height;
    s.display_w = req.width;
    s.display_h = req.height;
    s.pre_scaled = false;
    return s;
  }
  uint32_t out_w = REXCVAR_GET(lavender_native_target_width);
  uint32_t out_h = REXCVAR_GET(lavender_native_target_height);
  if (out_w == 0u || out_h == 0u) {
    if (req.display_surface_width >= 640u && req.display_surface_height >= 360u) {
      out_w = req.display_surface_width;
      out_h = req.display_surface_height;
    } else {
      out_w = req.width;
      out_h = req.height;
    }
  }
  out_w = RoundEvenClamped(double(out_w), 640u, 7680u);
  out_h = RoundEvenClamped(double(out_h), 360u, 4320u);

  const std::string aspect_str = REXCVAR_GET(lavender_native_aspect);
  double forced_aspect = 0.0;
  if (aspect_str == "16:9") forced_aspect = 16.0 / 9.0;
  else if (aspect_str == "16:10") forced_aspect = 16.0 / 10.0;
  else if (aspect_str == "21:9") forced_aspect = 21.0 / 9.0;
  else if (aspect_str == "32:9") forced_aspect = 32.0 / 9.0;
  if (forced_aspect > 0.0) {
    const double cur_aspect = double(out_w) / double(out_h);
    if (cur_aspect > forced_aspect) {
      out_w = RoundEvenClamped(double(out_h) * forced_aspect, 640u, out_w);
    } else {
      out_h = RoundEvenClamped(double(out_w) / forced_aspect, 360u, out_h);
    }
  }

  double scale = double(REXCVAR_GET(lavender_native_render_scale_pct)) / 100.0;
  if (IsTemporalUpscalerActive()) {
    const std::string qm = rex::cvar::GetFlagByName("present_fsr_quality_mode");
    if (qm == "nativeaa") scale = 1.0;
    else if (qm == "quality") scale = 1.0 / 1.5;
    else if (qm == "balanced") scale = 1.0 / 1.7;
    else if (qm == "performance") scale = 0.5;
    else if (qm == "ultra_performance") scale = 1.0 / 3.0;
  }
  scale = std::clamp(scale, 0.33, 2.0);
  s.display_w = out_w;
  s.display_h = out_h;
  s.render_w = RoundEvenClamped(double(out_w) * scale, 640u, 7680u);
  s.render_h = RoundEvenClamped(double(out_h) * scale, 360u, 4320u);
  s.pre_scaled = true;
  return s;
}

uint32_t EffectiveNativeMsaa() {
  if (IsTemporalUpscalerActive()) {
    return 1u;  // Temporal upscaler (DLSS / FSR 2 / FSR 3 / TAA) owns anti-aliasing.
  }
  const uint32_t raw_msaa = REXCVAR_GET(lavender_native_renderer_msaa);
  const uint32_t live_h = g_native_live_render_h.load(std::memory_order_relaxed);
  if (live_h >= 2160u && raw_msaa > 2u) {
    return 2u;
  }
  const auto sy_str = rex::cvar::GetFlagByName("draw_resolution_scale_y");
  uint32_t scale_y = 1u;
  if (!sy_str.empty()) {
    try {
      scale_y = std::max(1u, uint32_t(std::stoul(sy_str)));
    } catch (...) {}
  }
  return (live_h == 0u && scale_y >= 3u && raw_msaa > 2u) ? 2u : raw_msaa;
}

ShiftNativeGraphicsDesc BuildNativeGraphicsDesc() {
  ShiftNativeGraphicsDesc d{};
  d.struct_size = sizeof(ShiftNativeGraphicsDesc);
  const uint8_t q = uint8_t(REXCVAR_GET(lavender_native_renderer_quality));
  d.quality_preset = q;
  d.apply_overrides = (q == SHIFT_RENDER_QUALITY_CUSTOM) ? 1u : 0u;
  d.msaa = uint8_t(EffectiveNativeMsaa());
  d.shadow_size = REXCVAR_GET(lavender_native_renderer_shadow_size);
  d.shadow_cascades = uint8_t(REXCVAR_GET(lavender_native_renderer_shadow_cascades));
  d.anisotropy = float(REXCVAR_GET(lavender_native_anisotropy));
  d.mip_bias = float(REXCVAR_GET(lavender_native_mip_bias));
  d.texture_cap = uint8_t(REXCVAR_GET(lavender_native_texture_cap));
  d.ssao = uint8_t(REXCVAR_GET(lavender_native_ssao));
  d.contact_shadows = REXCVAR_GET(lavender_native_contact_shadows) ? 1u : 0u;
  d.ssr = uint8_t(REXCVAR_GET(lavender_native_ssr));
  d.volumetric_fog = uint8_t(REXCVAR_GET(lavender_native_volumetric_fog));
  d.shadow_pcss = REXCVAR_GET(lavender_native_shadow_pcss) ? 1u : 0u;
  d.shadow_distance = uint8_t(REXCVAR_GET(lavender_native_shadow_distance));
  d.velocity_blur = uint8_t(REXCVAR_GET(lavender_native_velocity_blur));
  d.vrs = REXCVAR_GET(lavender_native_vrs) ? 1u : 0u;
  d.tonemapper = uint8_t(REXCVAR_GET(lavender_native_tonemapper));
  d.car_detail = REXCVAR_GET(lavender_native_car_detail) ? 1u : 0u;
  d.hex_tiling = REXCVAR_GET(lavender_native_hex_tiling) ? 1u : 0u;
  d.model_lod = uint8_t(REXCVAR_GET(lavender_native_model_lod));
  d.draw_distance = uint8_t(REXCVAR_GET(lavender_native_draw_distance));
  d.max_lod = REXCVAR_GET(lavender_native_max_lod) ? 1u : 0u;
  d.rt_mode = uint8_t(REXCVAR_GET(lavender_native_renderer_rt));
  d.rt_bounces = uint8_t(REXCVAR_GET(lavender_native_rt_bounces));
  d.rt_spp = uint8_t(REXCVAR_GET(lavender_native_rt_spp));
  d.rt_denoise = REXCVAR_GET(lavender_native_rt_denoise) ? 1u : 0u;
  return d;
}

class BridgeState {
 public:
  static constexpr uint32_t kRingSize = 8;
  static constexpr uint32_t kTargetSlots = 4;

  void Install(rex::system::IGraphicsSystem* gs, const MountConfig& mount) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      mount_ = mount;
      graphics_system_ = gs;
    }
    if (!gs) return;
    rex::system::NativeSceneBridge bridge{};
    bridge.user = this;
    bridge.on_device_ready = &OnDeviceReadyThunk;
    bridge.on_device_shutdown = &OnDeviceShutdownThunk;
    bridge.on_prepare_swap = &OnPrepareSwapThunk;
    bridge.on_finish_swap = &OnFinishSwapThunk;
    gs->SetNativeSceneBridge(&bridge);
  }

  void Uninstall(rex::system::IGraphicsSystem* gs) {
    shutting_down_.store(true, std::memory_order_release);
    g_renderer_ready.store(false, std::memory_order_release);
    g_bypass_active.store(false, std::memory_order_release);
    g_full_bypass_active.store(false, std::memory_order_release);
    if (gs) {
      gs->SetNativeFullBypassActive(false);
      gs->SetNative3dBypassActive(false);
      gs->SetNativeSceneBridge(nullptr);
    }
    JoinInitThread();
    JoinPrimeThread();
    // Avoid blocking the UI thread in vkDeviceWaitIdle while VulkanPresenter
    // is still submitting FIFO presents against the live swapchain (which can
    // deadlock with Windows DWM during OnWindowCloseRequested). OnDeviceShutdown
    // tears down Vulkan objects once the command processor has stopped.
    if (!gs) {
      std::lock_guard<std::mutex> lock(mutex_);
      ShutdownRendererLocked();
    }
    graphics_system_ = nullptr;
    const uint64_t skipped_cb = g_bypassed_cmdbufs.load(std::memory_order_relaxed);
    if (skipped_cb > 0u) {
      REXLOG_INFO("ForzaTech native renderer bypassed {} guest RunCommandBuffer calls", skipped_cb);
    }
  }

  void ObserveVdSwap(uint64_t seq) {
    const bool cap_active = (dual_cap_state_.load(std::memory_order_acquire) != 0u);
    const uint32_t compare_mode = cap_active ? 3u : REXCVAR_GET(lavender_native_renderer_compare);
    const bool want_native =
        cap_active || (REXCVAR_GET(lavender_native_renderer) == "native") || compare_mode != 0u;
    const bool want_audio = REXCVAR_GET(lavender_native_audio);
    if (!want_native && !want_audio) {
      if (g_bypass_active.load(std::memory_order_acquire) && has_last_valid_snap_) {
        exit_hold_until_seq_.store(seq, std::memory_order_release);
        if (g_full_bypass_active.load(std::memory_order_acquire)) {
          stage4_exit_hold_seq_.store(seq, std::memory_order_release);
        }
      }
      SetBypassState(false, false);
      lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      lavender_shift::diagnostics::RecordProfilerFrame(seq, 0.0f, false);
      return;
    }
    if (want_native && !g_renderer_ready.load(std::memory_order_acquire) &&
        !init_started_.load(std::memory_order_acquire) &&
        !shutting_down_.load(std::memory_order_acquire)) {
      MaybeStartAsyncInit();
    }
    if (want_native && g_renderer_ready.load(std::memory_order_acquire) &&
        !scene_primed_.load(std::memory_order_acquire)) {
      ProbeGuestSpawnForPriming();
    }
    MaybeReleaseHeldLoadingScreen();
    SceneSnapshot snap{};
    snap.seq = seq;
    const auto ct0 = std::chrono::steady_clock::now();
    CaptureGuestScene(snap);
    const double cap_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ct0).count();
    last_capture_ms_.store(cap_ms, std::memory_order_relaxed);
    if (!want_native) {
      if (g_bypass_active.load(std::memory_order_acquire) && has_last_valid_snap_) {
        exit_hold_until_seq_.store(seq, std::memory_order_release);
        if (g_full_bypass_active.load(std::memory_order_acquire)) {
          stage4_exit_hold_seq_.store(seq, std::memory_order_release);
        }
      }
      SetBypassState(false, false);
      lavender_shift::diagnostics::RecordProfilerFrame(seq, float(cap_ms), false);
      return;
    }
    const uint32_t slot = ring_write_.load(std::memory_order_relaxed) & (kRingSize - 1u);
    ring_[slot] = snap;
    ring_write_.fetch_add(1u, std::memory_order_release);
    lavender_shift::fh2_render_test::ObserveGameMode(snap.game_mode);
    if (snap.car_count > 0u) {
      lavender_shift::fh2_render_test::ObserveVehiclePose(
          float(snap.cars[0].position[0]), float(snap.cars[0].position[1]),
          float(snap.cars[0].position[2]));
    }
    {
      const uint32_t gsig = (uint32_t(snap.valid_3d ? 1u : 0u)) |
                            (uint32_t(snap.load_game_ready ? 1u : 0u) << 1) |
                            (uint32_t(g_game_view_active.load(std::memory_order_relaxed) ? 1u : 0u) << 2) |
                            (uint32_t(g_map_view_active.load(std::memory_order_relaxed) ? 1u : 0u) << 3) |
                            (uint32_t(g_narrow_view.load(std::memory_order_relaxed) ? 1u : 0u) << 4) |
                            (uint32_t(snap.car_count > 0u ? 1u : 0u) << 5) |
                            (uint32_t(scene_primed_.load(std::memory_order_relaxed) ? 1u : 0u) << 6) |
                            ((snap.game_mode & 0xFFu) << 8) |
                            ((snap.track_id & 0x3FFu) << 16);
      if (gsig != last_gate_sig_) {
        last_gate_sig_ = gsig;
        REXLOG_INFO(
            "ForzaTech gate seq={} mode={} track={} cars={} valid_3d={} load_ready={} "
            "game_view={} map_view={} narrow={} primed={}",
            seq, snap.game_mode, snap.track_id, snap.car_count, snap.valid_3d ? 1 : 0,
            snap.load_game_ready ? 1 : 0,
            g_game_view_active.load(std::memory_order_relaxed) ? 1 : 0,
            g_map_view_active.load(std::memory_order_relaxed) ? 1 : 0,
            g_narrow_view.load(std::memory_order_relaxed) ? 1 : 0,
            scene_primed_.load(std::memory_order_relaxed) ? 1 : 0);
      }
    }

    // Background spawn priming: wait for valid_3d + un-narrowed gameplay view (or jump re-prime)
    // so we never lock priming onto pre-load stale coordinates before save/script placement settles.
    if (g_renderer_ready.load(std::memory_order_acquire)) {
      if (snap.car_count > 0u && !prime_running_.load(std::memory_order_acquire)) {
        const int32_t cid = snap.cars[0].car_id;
        const char* mname = snap.cars[0].media_name[0] ? snap.cars[0].media_name : nullptr;
        if (cid > 0 && prewarmed_car_id_.load(std::memory_order_relaxed) != cid) {
          PrewarmPlayerCar(cid, mname, snap.cars[0].stable_id);
        }
      }
      const double fx = snap.car_count > 0u ? snap.cars[0].position[0] : snap.eye_d[0];
      const double fz = snap.car_count > 0u ? snap.cars[0].position[2] : snap.eye_d[2];
      const bool have_focus =
          snap.valid_3d && !g_narrow_view.load(std::memory_order_relaxed) &&
          (std::fabs(fx) > 1.0 || std::fabs(fz) > 1.0);
      if (have_focus) {
        bool want_showroom = false;
        bool want_thumb = false;
        const char* want_world = ResolveWorldName(snap.track_id, want_showroom, want_thumb);
        const bool world_mismatch = want_world && (snap.track_id != 0u) &&
                                    !active_world_name_.empty() && active_world_name_ != want_world;
        const bool focus_jumped =
            has_prev_focus_ && (std::hypot(fx - prev_focus_x_, fz - prev_focus_z_) > 150.0);
        prev_focus_x_ = fx;
        prev_focus_z_ = fz;
        has_prev_focus_ = true;
        if (world_mismatch || focus_jumped) {
          reprime_needed_.store(true, std::memory_order_release);
          scene_primed_.store(false, std::memory_order_release);
        }
        if (want_world && !prime_running_.load(std::memory_order_acquire) &&
            (!scene_primed_.load(std::memory_order_acquire) || reprime_needed_.load(std::memory_order_acquire))) {
          reprime_needed_.store(false, std::memory_order_release);
          const int32_t cid = snap.car_count > 0u ? snap.cars[0].car_id : 0;
          const char* mname = snap.car_count > 0u ? snap.cars[0].media_name : nullptr;
          const uint64_t sid = snap.car_count > 0u ? snap.cars[0].stable_id : 0u;
          MaybeStartPrimeSpawn(want_world, fx, fz, cid, mname, sid);
        }
      }
    }

    // Once world chunks + player car are primed during the loading screen, switch
    // to Native on Frame 0 (entry_stable_frames_ >= 1) for zero Xenos Free-Roam frames.
    const bool ready_for_native = g_renderer_ready.load(std::memory_order_acquire) &&
                                  scene_primed_.load(std::memory_order_acquire);
    if (snap.valid_3d && ready_for_native) {
      if (entry_stable_frames_ < 4u) ++entry_stable_frames_;
    } else {
      entry_stable_frames_ = 0u;
    }
    const bool want_native_present =
        snap.valid_3d && ready_for_native && (entry_stable_frames_ >= 1u);
    const bool can_bypass =
        (compare_mode == 0u || compare_mode == 4u || compare_mode == 5u) && want_native_present;
    const bool was_bypass = g_bypass_active.load(std::memory_order_acquire);
    if (was_bypass && !can_bypass) {
      // Hold native presentation for the already-bypassed frame while Xenos draws a fresh
      // swap_texture_view on this frame, preventing a 1-frame stale/black Xenos flash.
      exit_hold_until_seq_.store(seq, std::memory_order_release);
    }
    if (!was_bypass && can_bypass) {
      reset_exposure_on_reentry_.store(true, std::memory_order_release);
      lavender_shift::diagnostics::RecordEvent(
          "native_renderer.active",
          {{"frame_seq", std::to_string(seq)},
           {"xenos_3d_frames_before_native", std::to_string(xenos_3d_frames_before_native_)}});
    } else if (!can_bypass && snap.valid_3d && compare_mode == 0u &&
               !had_native_activation_yet_) {
      ++xenos_3d_frames_before_native_;
    }
    if (can_bypass) had_native_activation_yet_ = true;
    const bool stage4_eligible =
        can_bypass && (compare_mode == 0u) &&
        REXCVAR_GET(lavender_native_renderer_bypass_stage) >= 4u &&
        snap.pure_driving_stage4;
    // Wait 15 stable pure-driving frames before activating Stage 4 so the first
    // freeroam frame finishes guest D3D/UI4 initialization; exit Stage 4 in 0 frames
    // with a 1-frame Native HUD hold while Xenos refreshes hud_trans_view.
    if (stage4_eligible) {
      if (stage4_stable_frames_ < 15u) ++stage4_stable_frames_;
    } else {
      stage4_stable_frames_ = 0u;
    }
    const bool want_full_bypass = stage4_eligible && (stage4_stable_frames_ >= 15u);
    const bool was_full_bypass = g_full_bypass_active.load(std::memory_order_acquire);
    if (was_full_bypass && !want_full_bypass) {
      stage4_exit_hold_seq_.store(seq, std::memory_order_release);
    }
    SetBypassState(can_bypass, want_full_bypass);
    lavender_shift::diagnostics::RecordProfilerFrame(seq, float(cap_ms), can_bypass);
  }

 private:
  void SetBypassState(bool active, bool full_bypass) {
    const bool prev = g_bypass_active.exchange(active, std::memory_order_acq_rel);
    if (prev != active && graphics_system_) {
      graphics_system_->SetNative3dBypassActive(active);
    }
    const bool eff_full = active && full_bypass;
    const bool prev_full = g_full_bypass_active.exchange(eff_full, std::memory_order_acq_rel);
    if (prev_full != eff_full && graphics_system_) {
      graphics_system_->SetNativeFullBypassActive(eff_full);
    }
  }

  void CaptureGuestScene(SceneSnapshot& out) {
    auto* ks = rex::system::kernel_state();
    auto* mem = ks ? ks->memory() : nullptr;
    if (!mem) return;
    const auto now = std::chrono::steady_clock::now();
    if (!has_clock_) {
      start_time_ = now;
      last_time_ = now;
      has_clock_ = true;
    }
    out.real_time_sec = std::chrono::duration<float>(now - start_time_).count();
    out.dt_sec = std::clamp(std::chrono::duration<float>(now - last_time_).count(), 0.001f, 0.25f);
    last_time_ = now;

    const bool map_active = g_map_view_active.load(std::memory_order_relaxed);
    const bool narrow_view = g_narrow_view.load(std::memory_order_relaxed);
    const bool game_view_active = g_game_view_active.load(std::memory_order_relaxed);
    const bool pause_open = g_pause_menu_open.load(std::memory_order_relaxed);
    if (map_active) {
      had_live_driving_frame_ = false;
      lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      return;
    }
    // Observe guest CAudioDynamics snapshots (+21244 Gameplay, +21256 VO, +21264 Radio, +21268 SatNav)
    // and CMulliganComponent (+176/+177) so Rewind (Option 4B) and VO/PreEvent ducking (Option 5B)
    // respond on Frame 0 without any extra PPC mid-function hooks.
    uint32_t gameplay_snap = 0u;
    uint32_t vo_snap = 27u;
    uint32_t radio_snap = 36u;
    uint32_t satnav_snap = 38u;
    std::array<int32_t, 9> dyn_snaps_arr{-1, -1, -1, -1, -1, -1, -1, -1, -1};
    int32_t all_dyn_snaps[9]{-1, -1, -1, -1, -1, -1, -1, -1, -1};
    const bool have_dyn_snaps = lavender_shift::audio_mix::CurrentSnapshots(dyn_snaps_arr);
    if (have_dyn_snaps) {
      for (int g = 0; g < 9; ++g) all_dyn_snaps[g] = dyn_snaps_arr[size_t(g)];
      gameplay_snap = uint32_t(all_dyn_snaps[2]);
      vo_snap = uint32_t(all_dyn_snaps[5]);
      radio_snap = uint32_t(all_dyn_snaps[7]);
      satnav_snap = uint32_t(all_dyn_snaps[8]);
    }
    const bool rewind_active = (gameplay_snap == 8u);
    const bool pre_event_active = (gameplay_snap == 5u);
    const bool vo_duck_active =
        (vo_snap == 26u || vo_snap == 28u || vo_snap == 29u || radio_snap == 34u ||
         radio_snap == 35u || satnav_snap == 37u);

    const uint32_t world_raw = lavender_shift::render_settings::World();
    const uint32_t world = (world_raw && GuestReadable(mem, world_raw, 0x104u)) ? world_raw : 0u;
    if (!world) {
      had_live_driving_frame_ = false;
      lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      return;
    }
    const uint32_t session = ReadGuestPtr(mem, world + 124, 68);
    if (!session) {
      had_live_driving_frame_ = false;
      lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      return;
    }
    const uint32_t mode = ReadBeU32(mem, session + 56);
    const uint32_t track_id = ReadBeU32(mem, session + 60);
    bool is_showroom_track = false;
    bool is_thumbnail_track = false;
    (void)ResolveWorldName(track_id, is_showroom_track, is_thumbnail_track);
    if (is_thumbnail_track) {
      had_live_driving_frame_ = false;
      lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      return;
    }
    const bool mode_ok =
        is_showroom_track || (mode == 3u || mode == 17u || mode == 18u || mode == 20u);
    if (!mode_ok) {
      had_live_driving_frame_ = false;
      lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      return;
    }
    const bool host_ui_open = rex::kernel::xam::xeXamIsUIActive();
    out.host_ui_open = host_ui_open;
    // Keep pause blur on Pause menus and Host UI (F6); Garage/Autoshow/Paintshop/Hub render crisp 3D.
    out.is_paused = pause_open || host_ui_open;
    out.is_showroom = is_showroom_track;
    out.is_rewinding = rewind_active;
    out.game_mode = mode;
    out.track_id = track_id;
    out.race_started = (mode != 3u && mode != 18u) || !pre_event_active;

    const uint32_t tod = ReadGuestPtr(mem, world + 232, 10512);
    if (tod) {
      const float sec = ReadBeF32(mem, tod + 10488);
      if (std::isfinite(sec) && sec >= 0.0f && sec <= 86400.0f) out.time_of_day_sec = sec;
    }

    const uint32_t controller = ReadGuestPtr(mem, world + 0xFC, 0x140);
    if (!controller) return;
    out.camera_mode = ReadBeU32(mem, controller + 8);
    float v_guest[16]{};
    for (int i = 0; i < 16; ++i) v_guest[i] = ReadBeF32(mem, controller + 0xF0 + uint32_t(i * 4));
    const float fov_rad = ReadBeF32(mem, controller + 0x130);
    out.fov_y = (std::isfinite(fov_rad) && fov_rad > 0.05f && fov_rad < 3.05f) ? fov_rad : 1.0472f;
    const float native_aspect = g_native_active_aspect.load(std::memory_order_relaxed);
    const float aspect = (native_aspect > 0.25f)
                             ? native_aspect
                             : ((16.0f / 9.0f) * g_aspect_scale.load(std::memory_order_relaxed));
    const double near_plane = (out.camera_mode == 2u) ? 0.08 : 0.30;
    out.near_plane = float(near_plane);
    BuildVulkanVpFromGuestView(v_guest, fov_rad, aspect, near_plane, out.view_proj_d, out.eye_d,
                               out.proj00, out.proj11);
    bool camera_valid = IsValidGuestViewMatrix(v_guest, out.eye_d);

    const uint32_t begin = ReadBeU32(mem, world + 128);
    const uint32_t end = ReadBeU32(mem, world + 132);
    if (end < begin || end - begin > 4u * 64u || !GuestReadable(mem, begin, end - begin)) return;

    // Retail FH2 Mediterranean night headlight threshold: < 25200s (07:00) or > 72000s (20:00).
    const bool night_lights =
        !is_showroom_track &&
        (out.time_of_day_sec < 25200.0f || out.time_of_day_sec > 72000.0f);
    uint32_t player_idx = UINT32_MAX;
    uint32_t player_car_addr = 0u;
    uint32_t player_dyn_addr = 0u;
    uint32_t player_cg_ground_cnt = 0u;
    double player_cg_height = 0.0;
    double player_raw_pos[3]{};
    float car_real_rpm[SceneSnapshot::kMaxCars]{};
    float player_rx[3]{1.0f, 0.0f, 0.0f};
    float player_ry[3]{0.0f, 1.0f, 0.0f};
    float player_rz[3]{0.0f, 0.0f, 1.0f};
    for (uint32_t entry = begin; entry < end && out.car_count < SceneSnapshot::kMaxCars;
         entry += 4) {
      const uint32_t car = ReadGuestPtr(mem, entry, 12448u);
      if (!car) continue;
      const uint32_t dyn = ReadGuestPtr(mem, car + 0x2D90u, 3936u + 4u * 1040u);
      if (!dyn) continue;
      const uint32_t body = dyn - 0xAD0u;
      if (!GuestReadable(mem, body, 0x4F00u)) continue;

      ShiftCarState& cs = out.cars[out.car_count];
      cs = {};
      cs.stable_id = car;
      cs.car_id = ReadBeU32(mem, car + 11856u);
      ReadGuestMsvcString(mem, car + 12388u, cs.media_name, sizeof(cs.media_name));
      const uint32_t driver_type = ReadBeU32(mem, car + 11728u);
      cs.is_player = (driver_type == 0u) ? 1u : 0u;
      cs.is_cockpit_view = (cs.is_player && out.camera_mode == 2u) ? 1u : 0u;
      cs.prefer_slod = (driver_type == 4u) ? 1u : 0u;
      cs.fade_alpha = 1.0f;
      cs.paint_rgb[0] = 0.82f;
      cs.paint_rgb[1] = 0.14f;
      cs.paint_rgb[2] = 0.12f;
      ReadCarPaint(mem, car, cs);

      const uint32_t pres = ResolveCarPresentation(mem, car);
      const uint32_t car_model = ResolveCarModel(mem, pres);
      ReadCarLiveryDescriptor(mem, car_model, cs.stable_id, out.liveries[out.car_count]);
      if (car_model && !cs.prefer_slod) {
        ReadPlayerDamageState(mem, car_model, cs.stable_id, out.car_damages[out.car_count]);
        if (cs.is_player) out.player_damage = out.car_damages[out.car_count];
      }

      cs.position[0] = double(ReadBeF32(mem, body + 0x4EE0u));
      cs.position[1] = double(ReadBeF32(mem, body + 0x4EE4u));
      cs.position[2] = double(ReadBeF32(mem, body + 0x4EE8u));
      if (!std::isfinite(cs.position[0]) || !std::isfinite(cs.position[1]) ||
          !std::isfinite(cs.position[2])) {
        continue;
      }
      float rx[3] = {ReadBeF32(mem, body + 0x70u), ReadBeF32(mem, body + 0x74u),
                     ReadBeF32(mem, body + 0x78u)};
      float ry[3] = {ReadBeF32(mem, body + 0x80u), ReadBeF32(mem, body + 0x84u),
                     ReadBeF32(mem, body + 0x88u)};
      float rz[3] = {ReadBeF32(mem, body + 0x90u), ReadBeF32(mem, body + 0x94u),
                     ReadBeF32(mem, body + 0x98u)};
      BasisRowsToQuat(rx, ry, rz, cs.orientation_quat);
      cs.velocity[0] = ReadBeF32(mem, body + 0xC0u);
      cs.velocity[1] = ReadBeF32(mem, body + 0xC4u);
      cs.velocity[2] = ReadBeF32(mem, body + 0xC8u);

      const float speed_mps = ReadBeF32(mem, dyn + 3128u);
      const float gas_in = ReadBeF32(mem, dyn + 3904u);
      const float brake_in = ReadBeF32(mem, dyn + 3904u + 4u);
      const float steer_in = ReadBeF32(mem, dyn + 3904u + 8u);
      // dyn+3904 controls: +0 throttle, +4 brake, +8 steer, +12 clutch, +16 handbrake.
      const float handbrake_in = ReadBeF32(mem, dyn + 3904u + 16u);
      const uint8_t gear = ReadU8(mem, dyn + 2240u);
      const float rpm_rads = ReadBeF32(mem, dyn + 324u);
      const float red_rads = ReadBeF32(mem, dyn + 452u);
      const float real_rpm =
          (std::isfinite(rpm_rads) && rpm_rads > 0.0f) ? (rpm_rads * 9.5492966f) : 900.0f;
      const float red_rpm =
          (std::isfinite(red_rads) && red_rads > 100.0f) ? (red_rads * 9.5492966f) : 7000.0f;
      car_real_rpm[out.car_count] = real_rpm;
      cs.speed_mps = std::isfinite(speed_mps) ? std::fabs(speed_mps) : 0.0f;
      cs.throttle = std::isfinite(gas_in) ? std::clamp(gas_in, 0.0f, 1.0f) : 0.0f;
      cs.rpm_norm = std::clamp(real_rpm / std::max(red_rpm, 1000.0f), 0.0f, 1.05f);
      cs.gear = (gear == 0u) ? int8_t(-1) : ((gear == 9u) ? int8_t(0) : int8_t(gear));
      cs.handbrake = (std::isfinite(handbrake_in) && handbrake_in > 0.25f) ? 1u : 0u;
      if (cs.is_player) {
        const bool gear_changed = (prev_player_gear_ > 0 && cs.gear != prev_player_gear_);
        const bool gear_upshift = (prev_player_gear_ > 0 && cs.gear > prev_player_gear_);
        const bool high_rpm_lift = (prev_player_throttle_ > 0.65f && cs.throttle < 0.15f && cs.rpm_norm > 0.62f);
        cs.shifting = gear_changed ? 1u : 0u;
        cs.backfire_pulse = (gear_upshift || high_rpm_lift) ? 1u : 0u;
        prev_player_gear_ = cs.gear;
        prev_player_throttle_ = cs.throttle;
      }
      cs.steer_wheel_rad = steer_in * 1.57f;
      cs.has_lamp_vectors = 1u;
      if (is_showroom_track) {
        // Retail Showroom rule: force all dynamic lamps off in Autoshow/Workshop/Paintshop.
        for (int li = 0; li < 4; ++li) {
          cs.dynamic_lights_amount[li] = 0.0f;
          cs.dynamic_lights_2[li] = 0.0f;
        }
      } else {
        cs.dynamic_lights_amount[0] =
            (std::isfinite(brake_in) && brake_in > 0.08f &&
             ((cs.speed_mps > 0.35f) || (out.race_started && out.game_mode != 17u)))
                ? 1.0f
                : 0.0f;
        cs.dynamic_lights_amount[1] = (gear == 0u) ? 1.0f : 0.0f;
        cs.dynamic_lights_2[0] = night_lights ? 1.0f : 0.0f;
        cs.dynamic_lights_2[2] = 1.0f;  // DRL
      }
      // Smooth thermal decay for brake rotors so discs cool gradually instead of snapping off.
      auto& rotor_heat = car_rotor_heat_[cs.stable_id];
      const float rotor_dt = out.is_paused ? 0.0f : std::clamp(out.dt_sec, 0.0f, 0.1f);
      const float target_heat =
          (std::isfinite(brake_in) && brake_in > 0.15f && cs.speed_mps > 12.0f)
              ? std::clamp(brake_in * (cs.speed_mps / 45.0f), 0.0f, 1.0f)
              : 0.0f;
      if (target_heat > rotor_heat) {
        rotor_heat = std::min(target_heat, rotor_heat + rotor_dt * 1.4f);
      } else {
        rotor_heat *= std::exp(-rotor_dt * 0.45f);
        if (rotor_heat < 0.01f) rotor_heat = 0.0f;
      }
      cs.brake_glow_front = rotor_heat;
      cs.brake_glow_rear = rotor_heat * 0.45f;
      const float aero_spd = std::fabs(cs.speed_mps);
      cs.active_aero_deploy =
          (aero_spd > 36.0f) ? std::clamp((aero_spd - 36.0f) / 28.0f, 0.0f, 1.0f) : 0.0f;

      double cg_ground_sum = 0.0;
      double cg_fwd_sum = 0.0;
      uint32_t cg_ground_count = 0u;
      auto& spin_angles = car_wheel_spin_[cs.stable_id];
      const float wheel_dt = out.is_paused ? 0.0f : std::clamp(out.dt_sec, 0.0f, 0.1f);
      // FH1 guest wheel order is [0=FL, 1=FR, 2=RR, 3=RL]; Shift Engine expects
      // [0=FL, 1=FR, 2=RL, 3=RR]. Remap rear corners so spin, slip, skids, smoke,
      // and tyre audio land on the correct side of the car.
      static constexpr uint32_t kGuestWheelForShift[4] = {0u, 1u, 3u, 2u};
      float front_steer_sum = 0.0f;
      uint32_t front_steer_n = 0u;
      for (uint32_t w = 0; w < 4u; ++w) {
        const uint32_t gw = kGuestWheelForShift[w];
        const uint32_t wb = dyn + 3936u + gw * 1040u;
        const float omega = ReadBeF32(mem, wb + 12u);
        cs.wheels[w].omega_rad_s = std::isfinite(omega) ? omega : 0.0f;
        spin_angles[w] = std::fmod(spin_angles[w] + cs.wheels[w].omega_rad_s * wheel_dt, 6.2831853f);
        cs.wheels[w].spin_rad = spin_angles[w];
        // Read true physical road-wheel forward vector (wb + 272) projected onto body rx/rz
        // so both AI and player front wheels steer smoothly without dyn+3912 1-in-5 zero jitter.
        float steer_rad = 0.0f;
        if (w < 2u) {
          const float wfx = ReadBeF32(mem, wb + 272u);
          const float wfy = ReadBeF32(mem, wb + 276u);
          const float wfz = ReadBeF32(mem, wb + 280u);
          const float wlen2 = wfx * wfx + wfy * wfy + wfz * wfz;
          if (std::isfinite(wlen2) && wlen2 > 0.25f && wlen2 < 2.25f) {
            const float local_x = wfx * rx[0] + wfy * rx[1] + wfz * rx[2];
            const float local_z = wfx * rz[0] + wfy * rz[1] + wfz * rz[2];
            steer_rad = std::clamp(std::atan2(local_x, std::max(std::fabs(local_z), 0.1f)), -0.75f, 0.75f);
            front_steer_sum += steer_rad;
            ++front_steer_n;
          } else {
            steer_rad = steer_in * 0.65f;
          }
        }
        cs.wheels[w].steer_rad = steer_rad;
        cs.wheels[w].radius = 0.33f;
        cs.wheels[w].right_side = (w == 1u || w == 3u) ? 1u : 0u;
        cs.wheels[w].surface_index = ReadU8(mem, wb + 337u);
        // Average the 5-slot slip ratio ring buffer (wb + 496..+512) for smooth tyre slip.
        float slip_sum = 0.0f;
        uint32_t slip_n = 0u;
        for (uint32_t si = 0u; si < 5u; ++si) {
          const float sv = ReadBeF32(mem, wb + 496u + si * 4u);
          if (std::isfinite(sv)) {
            slip_sum += sv;
            ++slip_n;
          }
        }
        cs.wheels[w].slip_ratio = (slip_n > 0u) ? (slip_sum / float(slip_n)) : 0.0f;
        cs.wheels[w].slip_angle = ReadBeF32(mem, wb + 520u);
        cs.wheels[w].contact = ReadU8(mem, wb + 800u);
        {
          const double wx = double(ReadBeF32(mem, wb + 208u));
          const double wy = double(ReadBeF32(mem, wb + 212u));
          const double wz = double(ReadBeF32(mem, wb + 216u));
          if (std::isfinite(wx) && std::isfinite(wy) && std::isfinite(wz)) {
            const double dx = cs.position[0] - wx;
            const double dy = cs.position[1] - wy;
            const double dz = cs.position[2] - wz;
            const double d2 = dx * dx + dy * dy + dz * dz;
            const double h_up = dx * double(ry[0]) + dy * double(ry[1]) + dz * double(ry[2]);
            const double h_fwd = dx * double(rz[0]) + dy * double(rz[1]) + dz * double(rz[2]);
            if (d2 < 12.25 && h_up > -0.25 && h_up < 1.15) {
              cg_ground_sum += h_up;
              cg_fwd_sum += h_fwd;
              ++cg_ground_count;
            }
          }
        }
      }
      if (front_steer_n > 0u) {
        cs.steer_wheel_rad = std::clamp((front_steer_sum / float(front_steer_n)) * 2.4f, -2.2f, 2.2f);
      }
      // body+0x4EE0 is the physics centre of mass (CG); wb+208 is the wheel hub centre.
      // Subtract CG-to-hub height & longitudinal offset; shift_forzatech_render drops by tyre radius.
      double cg_height = 0.086;
      double cg_fwd = 0.0;
      if (cg_ground_count >= 2u) {
        cg_height = cg_ground_sum / double(cg_ground_count);
        car_cg_height_[cs.stable_id] = cg_height;
      } else if (auto it = car_cg_height_.find(cs.stable_id); it != car_cg_height_.end()) {
        cg_height = it->second;
      }
      if (cg_ground_count == 4u) {
        cg_fwd = std::clamp(cg_fwd_sum / 4.0, -0.35, 0.35);
        car_cg_fwd_[cs.stable_id] = cg_fwd;
      } else if (auto it = car_cg_fwd_.find(cs.stable_id); it != car_cg_fwd_.end()) {
        cg_fwd = it->second;
      }
      if (cs.is_player) {
        player_cg_ground_cnt = cg_ground_count;
        player_cg_height = cg_height;
        std::memcpy(player_raw_pos, cs.position, sizeof(player_raw_pos));
      }
      const double eff_cg_h = cg_height + 0.031;
      cs.position[0] -= double(ry[0]) * eff_cg_h + double(rz[0]) * cg_fwd;
      cs.position[1] -= double(ry[1]) * eff_cg_h + double(rz[1]) * cg_fwd;
      cs.position[2] -= double(ry[2]) * eff_cg_h + double(rz[2]) * cg_fwd;
      // Keep carbin rest wheel hub centres (SceneHost replaces centre[1] when
      // has_wheel_suspension is set, so leaving 0 keeps exact wheel-arch fit).
      cs.has_wheel_suspension = 0u;

      if (cs.is_player) {
        player_idx = out.car_count;
        player_car_addr = car;
        player_dyn_addr = dyn;
        std::memcpy(player_rx, rx, sizeof(rx));
        std::memcpy(player_ry, ry, sizeof(ry));
        std::memcpy(player_rz, rz, sizeof(rz));
      }
      ++out.car_count;
    }

    // In Autoshow/Workshop/Paintshop showrooms, promote car 0 if no driver_type==0 player exists.
    if (player_idx == UINT32_MAX && is_showroom_track && out.car_count > 0u) {
      player_idx = 0u;
      out.cars[0].is_player = 1u;
    }
    // SceneHost expects player car at index 0.
    if (player_idx != UINT32_MAX && player_idx != 0u) {
      std::swap(out.cars[0], out.cars[player_idx]);
      std::swap(out.liveries[0], out.liveries[player_idx]);
      std::swap(out.car_damages[0], out.car_damages[player_idx]);
      std::swap(car_real_rpm[0], car_real_rpm[player_idx]);
    }
    if (player_idx != UINT32_MAX) {
      if (out.camera_mode == 2u) {
        out.rearview_mirror_enabled = true;
        BuildRearviewMirrorVp(player_rx, player_ry, player_rz, out.cars[0].position,
                              out.mirror_vp, out.mirror_eye);
      }
      ReadPlayerCheckpoints(mem, player_car_addr, out);
      ReadDrivingLine(mem, out.cars[0].position, out);

      // Populate native driving HUD telemetry & minimap blips for Stage 4 bypass.
      if (player_dyn_addr != 0u) {
        ShiftDrivingHudState& hud = out.hud;
        hud = {};
        const float rpm_rads = ReadBeF32(mem, player_dyn_addr + 324u);
        const float red_rads = ReadBeF32(mem, player_dyn_addr + 452u);
        const float max_rads = ReadBeF32(mem, player_dyn_addr + 456u);
        hud.rpm = std::isfinite(rpm_rads) ? std::max(0.0f, rpm_rads * 9.5492966f) : 900.0f;
        hud.redline_rpm =
            (std::isfinite(red_rads) && red_rads > 100.0f) ? (red_rads * 9.5492966f) : 7000.0f;
        hud.max_rpm =
            (std::isfinite(max_rads) && max_rads > 100.0f) ? (max_rads * 9.5492966f) : 8500.0f;
        const float spd = ReadBeF32(mem, player_dyn_addr + 3128u);
        hud.speed_mps = std::isfinite(spd) ? std::fabs(spd) : 0.0f;
        const uint8_t raw_gear = ReadU8(mem, player_dyn_addr + 2240u);
        hud.gear = (raw_gear == 0u) ? int8_t(-1) : ((raw_gear == 9u) ? int8_t(0) : int8_t(raw_gear));
        GuestProfileHudSettings psets{};
        {
          std::lock_guard<std::mutex> plk(g_race_stats_mutex);
          psets = g_profile_hud_settings;
        }
        hud.abs_active = (int32_t(ReadBeU32(mem, player_dyn_addr + 3020u)) != 0) ? 1u : 0u;
        hud.abs_enabled = (int32_t(ReadBeU32(mem, player_dyn_addr + 3436u)) != 0) ? 1u : 0u;
        const float tcs_f = ReadBeF32(mem, player_dyn_addr + 3004u);
        hud.tcs_active = (std::isfinite(tcs_f) && tcs_f >= 0.1f) ? 1u : 0u;
        hud.tcs_enabled = psets.valid ? psets.tcs_enabled : 1u;
        hud.stm_active = (int32_t(ReadBeU32(mem, player_dyn_addr + 3016u)) != 0) ? 1u : 0u;
        hud.stm_enabled = psets.valid ? psets.stm_enabled : 1u;
        hud.metric_units = psets.valid ? psets.metric_units : 1u;
        hud.show_minimap = 1u;
        hud.player_x = out.cars[0].position[0];
        hud.player_z = out.cars[0].position[2];
        // Use vehicle forward heading (player_rz) so Look-Back camera never flips the minimap.
        if (player_rz[0] * player_rz[0] + player_rz[2] * player_rz[2] > 1e-4f) {
          hud.player_heading_rad = std::atan2(player_rz[0], player_rz[2]);
        } else {
          hud.player_heading_rad = std::atan2(v_guest[2], v_guest[10]);
        }
        const bool race_started = (mode != 3u && mode != 18u) || !pre_event_active;
        out.race_started = race_started;
        hud.in_race = (mode == 3u || mode == 18u || (race_started && out.checkpoint_count > 0u)) ? 1u : 0u;
        if (hud.in_race) {
          GuestRaceStatsSnapshot rstats{};
          {
            std::lock_guard<std::mutex> rlk(g_race_stats_mutex);
            rstats = g_race_stats_snapshot;
          }
          double rtime = -1.0;
          if (rstats.valid && std::isfinite(rstats.race_time_s) && rstats.race_time_s >= 0.0 &&
              rstats.race_time_s < 86400.0) {
            rtime = rstats.race_time_s;
            if (rstats.place > 0u && rstats.total_cars > 0u) {
              hud.place = rstats.place;
              hud.total_cars = rstats.total_cars;
            }
            if (std::isfinite(rstats.progress_01) && rstats.progress_01 >= 0.0f &&
                rstats.progress_01 <= 1.05f) {
              hud.progress_01 = std::clamp(rstats.progress_01, 0.0f, 1.0f);
            }
          }
          if (rtime >= 0.0) {
            hud.race_time_s = rtime;
            out.race_time_s = float(rtime);
          }
          // Primary source: live guest CCar::GetProgress ([car + 11776] -> +20 f32, sub_824A37C8)
          // with fallback to CLapProgress ([car + 11740]: +104 P2P / +80 circuit) + CRaceStatistics.
          const uint32_t lp = ReadGuestPtr(mem, player_car_addr + 11740u, 160u);
          bool is_p2p = false;
          if (lp) {
            const float start_l = ReadBeF32(mem, lp + 64u);
            const float fin_l = ReadBeF32(mem, lp + 68u);
            is_p2p = (std::isfinite(start_l) && std::isfinite(fin_l) &&
                      (std::fabs(start_l) > 1e-4f || std::fabs(fin_l - 1.0f) > 1e-4f));
            hud.circuit = is_p2p ? 0u : 1u;
          }
          float live_prog = -1.0f;
          const uint32_t prog_obj = ReadGuestPtr(mem, player_car_addr + 11776u, 32u);
          if (prog_obj) {
            const float p20 = ReadBeF32(mem, prog_obj + 20u);
            if (std::isfinite(p20) && p20 >= 0.0f && p20 <= 1.05f) {
              live_prog = std::clamp(p20, 0.0f, 1.0f);
            }
          }
          if (live_prog < 0.0f && lp) {
            const float start_l = ReadBeF32(mem, lp + 64u);
            const float fin_l = ReadBeF32(mem, lp + 68u);
            const double p_raw = ReadBeF64(mem, lp + (is_p2p ? 104u : 80u));
            const double p_alt = ReadBeF64(mem, lp + (is_p2p ? 80u : 104u));
            const double p_use = (std::isfinite(p_raw) && p_raw > 0.0 && p_raw <= 100.0)
                                     ? p_raw
                                     : ((std::isfinite(p_alt) && p_alt >= 0.0 && p_alt <= 100.0) ? p_alt : -1.0);
            if (p_use >= 0.0) {
              if (is_p2p) {
                double frac = p_use;
                if (fin_l > start_l + 0.001f && p_use >= double(start_l) - 0.02 &&
                    p_use <= double(fin_l) + 0.02 && (start_l > 0.01f || fin_l < 0.99f)) {
                  frac = (p_use - double(start_l)) / double(fin_l - start_l);
                }
                live_prog = std::clamp(float(frac), 0.0f, 1.0f);
              } else {
                live_prog = std::clamp(float(p_use - std::floor(p_use)), 0.0f, 1.0f);
              }
            }
          }
          if (out.race_time_s < 0.5f || out.is_rewinding) {
            race_progress_hwm_ = (live_prog >= 0.0f) ? live_prog : 0.0f;
          } else if (live_prog > 0.0005f) {
            if (is_p2p) {
              race_progress_hwm_ = std::max(race_progress_hwm_, live_prog);
            } else {
              race_progress_hwm_ = live_prog;
            }
          }
          hud.progress_01 = race_progress_hwm_;
          const uint32_t stats = 0u;
          if (stats) {
            const uint32_t sb = ReadBeU32(mem, stats + 864u);
            const uint32_t se = ReadBeU32(mem, stats + 868u);
            if (se > sb && ((se - sb) & 3u) == 0u && (se - sb) <= 128u &&
                GuestReadable(mem, sb, se - sb)) {
              const uint32_t rec_cnt = (se - sb) / 4u;
              uint32_t lb_n = 0u;
              double rec_times[SceneSnapshot::kMaxCars]{};
              uint32_t rec_cars[SceneSnapshot::kMaxCars]{};
              for (uint32_t ri = 0u; ri < rec_cnt; ++ri) {
                const uint32_t rec = ReadGuestPtr(mem, sb + ri * 4u, 176u);
                if (!rec) continue;
                const uint32_t rec_car = ReadBeU32(mem, rec + 16u);
                const uint8_t rec_place = ReadU8(mem, rec + 136u);
                const uint8_t rec_total = ReadU8(mem, rec + 137u);
                const uint32_t place_val = rec_place ? uint32_t(rec_place) : (ri + 1u);
                const uint32_t total_val = rec_total ? uint32_t(rec_total) : rec_cnt;
                const bool is_me = (rec_car != 0u && rec_car == player_car_addr);
                const double rt = ReadBeF64(mem, rec + 72u);
                if (is_me) {
                  hud.place = int32_t(place_val);
                  hud.total_cars = int32_t(total_val);
                  if (std::isfinite(rt) && rt >= 0.0 && rt < 86400.0) {
                    hud.race_time_s = rt;
                    out.race_time_s = float(rt);
                  }
                  const double cur_l = ReadBeF64(mem, rec + 104u);
                  const double best_l = ReadBeF64(mem, rec + 112u);
                  if (std::isfinite(cur_l) && cur_l >= 0.0 && cur_l < 86400.0) hud.current_lap_s = cur_l;
                  if (std::isfinite(best_l) && best_l > 0.0 && best_l < 86400.0) hud.best_lap_s = best_l;
                  const uint32_t laps_done = ReadBeU32(mem, rec + 124u);
                  if (laps_done < 100u) hud.lap = int32_t(laps_done + 1u);
                }
                if (lb_n < SceneSnapshot::kMaxCars) {
                  const uint32_t row_idx = lb_n++;
                  ShiftHudLeaderboardRow& row = out.hud_leaderboard[row_idx];
                  row = {};
                  row.place = int32_t(place_val);
                  row.is_player = is_me ? 1u : 0u;
                  rec_times[row_idx] = (std::isfinite(rt) && rt >= 0.0 && rt < 86400.0) ? rt : -1.0;
                  rec_cars[row_idx] = rec_car;
                  char drv_name[48]{};
                  const bool has_drv = ReadGuestDriverName(mem, rec, rec_car, drv_name, sizeof(drv_name));
                  const char* car_label = nullptr;
                  bool found_in_cars = false;
                  for (uint32_t ci = 0u; ci < out.car_count; ++ci) {
                    if (uint32_t(out.cars[ci].stable_id) == rec_car) {
                      found_in_cars = true;
                      if (out.cars[ci].media_name[0]) car_label = out.cars[ci].media_name;
                      break;
                    }
                  }
                  if (has_drv) {
                    std::snprintf(row.name, sizeof(row.name), "%s", drv_name);
                  } else if (is_me) {
                    std::snprintf(row.name, sizeof(row.name), "Player");
                  } else if (car_label) {
                    std::snprintf(row.name, sizeof(row.name), "%s", car_label);
                  } else {
                    std::snprintf(row.name, sizeof(row.name), "Rival %u", unsigned(place_val));
                  }
                  // Detect airborne showcase opponent (Chopper / Biplane / P-51 Mustang) absent from CCar pool.
                  if (!is_me && !found_in_cars && out.animated_object_count < SceneSnapshot::kMaxAnimatedObjects) {
                    std::string low_nm = row.name;
                    for (char& ch : low_nm) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                    uint8_t sc_kind = 0u;
                    if (low_nm.find("chopper") != std::string::npos || low_nm.find("heli") != std::string::npos) {
                      sc_kind = 1u;
                    } else if (low_nm.find("biplane") != std::string::npos) {
                      sc_kind = 2u;
                    } else if (low_nm.find("mustang") != std::string::npos || low_nm.find("p-51") != std::string::npos ||
                               low_nm.find("p51") != std::string::npos) {
                      sc_kind = 3u;
                    } else if (total_val == 2u && out.car_count == 1u) {
                      sc_kind = 1u;  // 1v1 airborne showcase fallback (Chopper).
                    }
                    if (sc_kind != 0u) {
                      ShiftAnimatedObjectState& ao = out.animated_objects[out.animated_object_count++];
                      ao = {};
                      ao.kind = sc_kind;
                      ao.scale = 1.0f;
                      // Place showcase aircraft smoothly along the road ribbon ahead/overhead of player.
                      double ax = out.cars[0].position[0] + double(player_rz[0]) * 38.0;
                      double ay = out.cars[0].position[1] + 22.0;
                      double az = out.cars[0].position[2] + double(player_rz[2]) * 38.0;
                      float ayaw = std::atan2(player_rz[0], player_rz[2]);
                      if (out.driving_line_count >= 4u) {
                        const uint32_t ahead = (place_val == 1u)
                                                   ? std::min(out.driving_line_count - 1u, out.driving_line_count * 2u / 3u)
                                                   : std::min(out.driving_line_count - 1u, out.driving_line_count / 3u);
                        const uint32_t prev_i = (ahead > 0u) ? (ahead - 1u) : 0u;
                        const auto& p1 = out.driving_line[ahead];
                        const auto& p0 = out.driving_line[prev_i];
                        ax = double(p1.position[0]);
                        ay = double(p1.position[1]) + 20.0 + 3.5 * std::sin(double(out.real_time_sec) * 0.85);
                        az = double(p1.position[2]);
                        const float tdx = p1.position[0] - p0.position[0];
                        const float tdz = p1.position[2] - p0.position[2];
                        if (tdx * tdx + tdz * tdz > 1e-3f) ayaw = std::atan2(tdx, tdz);
                      }
                      ao.pos[0] = ax;
                      ao.pos[1] = ay;
                      ao.pos[2] = az;
                      ao.quat[0] = 0.0f;
                      ao.quat[1] = std::sin(ayaw * 0.5f);
                      ao.quat[2] = 0.0f;
                      ao.quat[3] = std::cos(ayaw * 0.5f);
                      lavender_shift::native_audio::forzatech_audio_bridge::ShowcaseAudioInput sai{};
                      sai.active = true;
                      sai.kind = (sc_kind == 1u) ? 4u : ((sc_kind == 2u) ? 3u : 0u);
                      sai.position[0] = float(ax);
                      sai.position[1] = float(ay);
                      sai.position[2] = float(az);
                      sai.velocity[0] = float(std::sin(ayaw) * 45.0f);
                      sai.velocity[1] = 0.0f;
                      sai.velocity[2] = float(std::cos(ayaw) * 45.0f);
                      sai.speed_mps = 45.0f;
                      lavender_shift::native_audio::forzatech_audio_bridge::PushShowcase(sai);
                    }
                  }
                }
              }
              // Fill time gaps relative to leader (or runner-up when player is P1).
              if (lb_n > 0u && rec_times[0] >= 0.0) {
                for (uint32_t k = 0u; k < lb_n; ++k) {
                  if (rec_times[k] < 0.0) continue;
                  if (k == 0u) {
                    if (out.hud_leaderboard[0].is_player && lb_n > 1u && rec_times[1] >= 0.0) {
                      out.hud_leaderboard[0].gap_s = float(rec_times[0] - rec_times[1]);
                    }
                  } else {
                    out.hud_leaderboard[k].gap_s = float(rec_times[k] - rec_times[0]);
                  }
                }
              }
              hud.leaderboard_count = lb_n;
              if (hud.total_cars == 0 && lb_n > 0u) hud.total_cars = int32_t(lb_n);
            }
          }
          // Fallback: street/nemesis checkpoint tracker standings when CRaceStatistics is empty.
          if (hud.leaderboard_count == 0u) {
            struct RacerProg {
              uint32_t ci;
              float prog;
            };
            std::vector<RacerProg> racers;
            racers.reserve(out.car_count);
            for (uint32_t ci = 0u; ci < out.car_count; ++ci) {
              const ShiftCarState& rc = out.cars[ci];
              if (rc.prefer_slod) continue;  // skip civilian traffic
              float prog = 0.0f;
              if (ComputeCarCheckpointProgress(mem, uint32_t(rc.stable_id), rc.position, prog)) {
                racers.push_back({ci, prog});
              }
            }
            if (!racers.empty()) {
              std::stable_sort(racers.begin(), racers.end(),
                               [](const RacerProg& a, const RacerProg& b) { return a.prog > b.prog; });
              hud.total_cars = int32_t(racers.size());
              uint32_t lb_n = 0u;
              for (size_t ri = 0u; ri < racers.size() && lb_n < SceneSnapshot::kMaxCars; ++ri) {
                const ShiftCarState& rc = out.cars[racers[ri].ci];
                if (rc.is_player) {
                  hud.place = int32_t(ri + 1u);
                  if (hud.progress_01 <= 0.0001f) hud.progress_01 = racers[ri].prog;
                }
                ShiftHudLeaderboardRow& row = out.hud_leaderboard[lb_n++];
                row = {};
                row.place = int32_t(ri + 1u);
                row.is_player = rc.is_player;
                if (rc.is_player) {
                  std::snprintf(row.name, sizeof(row.name), "Player");
                } else if (rc.media_name[0] != '\0') {
                  std::snprintf(row.name, sizeof(row.name), "%s", rc.media_name);
                } else {
                  std::snprintf(row.name, sizeof(row.name), "Rival %u", unsigned(ri + 1u));
                }
              }
              hud.leaderboard_count = lb_n;
            }
          }
        }
        // Populate retail 947_HUD::RadioStation toast from native audio (with guest CRadioSystem fallback).
        {
          lavender_shift::native_audio::forzatech_audio_bridge::RadioHudSnapshot rh{};
          auto map_fh2_station = [](int32_t st) -> uint8_t {
            if (st == 0) return 1u;  // FH2 Radio1 = Horizon Pulse -> RS_PULSE
            if (st == 1) return 0u;  // FH2 Radio2 = Bass Arena -> RS_BASSARENA
            return uint8_t(std::clamp<int32_t>(st, 0, 7));
          };
          if (lavender_shift::native_audio::forzatech_audio_bridge::GetRadioHudSnapshot(rh)) {
            hud.radio_station_id = map_fh2_station(rh.station_id);
            hud.radio_off = rh.off ? 1u : 0u;
            hud.radio_popup_visible = rh.popup_visible ? 1u : 0u;
            hud.radio_popup_alpha = rh.popup_alpha;
            std::snprintf(hud.radio_track, sizeof(hud.radio_track), "%s", rh.track);
            std::snprintf(hud.radio_artist, sizeof(hud.radio_artist), "%s", rh.artist);
          } else {
            int32_t off_idx = 3;
            const int32_t guest_st = lavender_shift::guest_native::GetGuestRadioStation(&off_idx);
            static int32_t last_guest_radio_hud_st = -2;
            static float radio_popup_until_sec = -1.0f;
            if (guest_st >= 0) {
              if (last_guest_radio_hud_st != -2 && guest_st != last_guest_radio_hud_st) {
                radio_popup_until_sec = out.real_time_sec + 2.2f;
              }
              last_guest_radio_hud_st = guest_st;
              const bool is_off = (guest_st == off_idx || guest_st >= 3);
              hud.radio_station_id = is_off ? 7u : map_fh2_station(guest_st);
              hud.radio_off = is_off ? 1u : 0u;
              if (out.real_time_sec < radio_popup_until_sec) {
                const float rem = (radio_popup_until_sec - out.real_time_sec) / 2.2f;
                hud.radio_popup_visible = 1u;
                hud.radio_popup_alpha = std::clamp(rem * 4.0f, 0.0f, 1.0f);
              }
            }
          }
        }
        uint32_t blips = 0u;
        for (uint32_t ci = 1u; ci < out.car_count && blips < SceneSnapshot::kMaxCars; ++ci) {
          const ShiftCarState& oc = out.cars[ci];
          ShiftMinimapBlip& b = out.hud_blips[blips++];
          b = {};
          b.world_x = oc.position[0];
          b.world_z = oc.position[2];
          b.world_y = float(oc.position[1]);
          b.kind = oc.prefer_slod ? 0u : 1u;
          b.color_rgba = oc.prefer_slod ? 0xE8D8D8D8u : 0xFFF0F2F6u;
        }
        ReadSatNavRoute(mem, out.cars[0].position, out);
        if (!hud.in_race) {
          ProbeNearestActivityPrompt(mem, out.cars[0].position, hud, out.hud_blips, blips,
                                     SceneSnapshot::kMaxBlips);
        }
        hud.blip_count = blips;
      }

      // Pure-driving Stage 4 gate (FH2 TU v2 verified): CGameControl owner == 0
      // (0x83429C84) and LoadGame state == 24 (0x8342BA58, vs 22 in FH1).
      const uint32_t gc = ReadGuestPtr(mem, 0x83429C84u, 8u);
      const uint32_t game_ctrl_owner = gc ? ReadBeU32(mem, gc) : 1u;
      const uint32_t loader = ReadGuestPtr(mem, 0x8342BA58u, 4u);
      const bool load_game_ready = loader && (ReadBeU32(mem, loader) == 24u);
      out.load_game_ready = load_game_ready;
      bool hud_hidden = false;
      if (GuestReadable(mem, 0x83449CA2u, 1u)) {
        hud_hidden = (ReadU8(mem, 0x83449CA2u) != 0u);
      }
      out.hud.enabled = (!hud_hidden && !out.is_paused) ? 1u : 0u;
      const bool in_supported_mode =
          (mode == 3u || mode == 17u || mode == 18u || mode == 20u);
      // Exclude v4 Rally (mode 20) from Stage 4 until HUDCoDriver / RallySplitTime are wired.
      const bool in_stage4_hud_mode = (mode == 3u || mode == 17u || mode == 18u);
      out.pure_driving_stage4 = !map_active && !narrow_view && !is_showroom_track && !pause_open &&
                                !out.host_ui_open && !rewind_active && !pre_event_active &&
                                (game_ctrl_owner == 0u) && load_game_ready &&
                                (out.camera_mode <= 4u) && in_stage4_hud_mode;
      out.suppress_motion_blur = (game_ctrl_owner != 0u) || pre_event_active || !out.race_started ||
                                 map_active || narrow_view || is_showroom_track ||
                                 (out.camera_mode > 4u && out.camera_mode != 6u);
      // Keep native audio active during free roam AND the entire pre-start race
      // sequence (grid flyby, revving on grid, 3-2-1-GO countdown), handing audio
      // back to Retail FMOD on Frame 0 during Rewind (Option 4B) so TapeStart +
      // RewindDSPConfig play 1:1.
      const bool audio_driving = !map_active && !narrow_view && !is_showroom_track &&
                                 !pause_open && !rewind_active && load_game_ready &&
                                 in_supported_mode &&
                                 ((game_ctrl_owner == 0u) || (mode == 3u) || (mode == 18u));

      // Push live vehicle, homespace, & AI telemetry to Stage 3b native audio engine.
      if ((player_dyn_addr != 0u || is_showroom_track) && (!narrow_view || pause_open || rewind_active || is_showroom_track)) {
        lavender_shift::native_audio::forzatech_audio_bridge::DrivingAudioInput ai{};
        ai.valid_driving = !is_showroom_track;
        ai.pure_driving = audio_driving;
        ai.pre_event = pre_event_active;
        ai.vo_ducking = vo_duck_active;
        ai.is_paused = out.is_paused;
        ai.in_race = out.hud.in_race != 0u;
        ai.is_cockpit = (out.camera_mode == 2u);
        ai.camera_view = (out.camera_mode == 2u)
                             ? 1u
                             : ((out.camera_mode == 3u) ? 2u
                                                        : ((out.camera_mode == 4u) ? 3u : 0u));
        ai.track_id = out.track_id;
        ai.time_of_day_sec = out.time_of_day_sec;
        ai.dt_sec = out.dt_sec;
        ai.has_dyn_snapshots = have_dyn_snaps;
        for (int g = 0; g < 9; ++g) ai.dyn_snapshots[g] = all_dyn_snaps[g];
        ai.car_media = out.cars[0].media_name;
        ai.engine_damage = out.player_damage.overall_damage;
        ai.drivetrain_damage = out.player_damage.overall_damage * 0.85f;
        {
          std::string lo_media = ai.car_media;
          for (char& ch : lo_media) ch = char(std::tolower(static_cast<unsigned char>(ch)));
          ai.is_electric = (lo_media.find("nis_leaf") != std::string::npos ||
                            lo_media.find("tes_roadster") != std::string::npos ||
                            lo_media.find("electric") != std::string::npos);
        }
        const float aero_spd = std::fabs(out.hud.speed_mps);
        ai.active_aero_deploy = (aero_spd > 36.0f) ? std::clamp((aero_spd - 36.0f) / 28.0f, 0.0f, 1.0f) : 0.0f;
        for (int k = 0; k < 3; ++k) {
          ai.position[k] = float(out.cars[0].position[k]);
          ai.velocity[k] = out.cars[0].velocity[k];
          ai.right[k] = player_rx[k];
          ai.forward[k] = player_rz[k];
        }
        ai.rpm = double(out.hud.rpm);
        ai.idle_rpm = 850.0;
        ai.redline_rpm = double(out.hud.redline_rpm);
        const float thr = player_dyn_addr ? ReadBeF32(mem, player_dyn_addr + 3904u) : 0.0f;
        ai.throttle = std::isfinite(thr) ? std::clamp(double(thr), 0.0, 1.0) : 0.0;
        ai.speed_mps = double(out.hud.speed_mps);
        ai.gear = int32_t(out.hud.gear);
        // Real 9-state gearbox FSM at dyn + 3932 (states 3..6 are active shift phases) +
        // real physics clutch at dyn + 2220 and forced-induction boost PSI at dyn + 3132.
        const uint32_t gbx_state = player_dyn_addr ? ReadBeU32(mem, player_dyn_addr + 3932u) : 0u;
        ai.shifting = (out.cars[0].shifting != 0u) || (gbx_state >= 3u && gbx_state <= 6u);
        const float raw_clutch = player_dyn_addr ? ReadBeF32(mem, player_dyn_addr + 2220u) : 0.0f;
        ai.clutch_pos = std::isfinite(raw_clutch) ? std::clamp(raw_clutch, 0.0f, 1.0f) : 0.0f;
        const float raw_boost = player_dyn_addr ? ReadBeF32(mem, player_dyn_addr + 3132u) : 0.0f;
        const float boost_psi =
            (std::isfinite(raw_boost) && raw_boost > 0.1f && raw_boost < 80.0f) ? raw_boost : 0.0f;
        const float fi_rpm_norm = std::clamp(
            float((ai.rpm - ai.idle_rpm) / std::max(500.0, ai.redline_rpm - ai.idle_rpm)), 0.0f, 1.2f);
        if (boost_psi > 0.5f) {
          ai.has_turbo = true;
          ai.turbo_psi = boost_psi;
          ai.turbo_norm_rpm = std::clamp(boost_psi / 18.0f, 0.0f, 1.2f);
          ai.bov_open = (prev_player_boost_psi_ > 4.5f &&
                         (ai.throttle < 0.15 || ai.shifting) && boost_psi < prev_player_boost_psi_);
        }
        prev_player_boost_psi_ = boost_psi;
        // dynamics.idle_angvel is at dyn + 1228 (base & v4).
        const float min_rads = player_dyn_addr ? ReadBeF32(mem, player_dyn_addr + 1228u) : 0.0f;
        if (std::isfinite(min_rads) && min_rads > 40.0f && min_rads < 400.0f) {
          ai.idle_rpm = double(min_rads * 9.5492966f);
        }
        auto map_fh2_surface_group = [](uint8_t sid) -> uint8_t {
          if (sid == 0u || sid == 28u || sid == 64u) return 0u;  // OnRoad (Asphalt/Concrete)
          if (sid == 2u || (sid >= 15u && sid <= 19u)) return 2u;  // Grass
          if (sid >= 20u && sid <= 22u) return 5u;  // Mud
          if (sid == 6u || sid == 46u || (sid >= 29u && sid <= 35u)) return 3u;  // Brick/Curb/Cobble
          if (sid >= 40u && sid <= 45u) return 4u;  // Trackway/Wood/Bridge
          if (sid == 1u || sid == 23u || sid == 24u || (sid >= 7u && sid <= 14u)) return 1u;  // Dirt/Gravel/Sand
          return 0u;
        };
        static constexpr uint32_t kGuestWheelForShiftAudio[4] = {0u, 1u, 3u, 2u};
        for (int w = 0; w < 4; ++w) {
          ai.wheels[w].slip_ratio = out.cars[0].wheels[w].slip_ratio;
          ai.wheels[w].slip_angle = out.cars[0].wheels[w].slip_angle;
          ai.wheels[w].wheel_rpm = out.cars[0].wheels[w].omega_rad_s * 9.5492966f;
          float wload = out.cars[0].wheels[w].contact ? 1.0f : 0.0f;
          float wpen = 0.0f;
          float wsvel = 0.0f;
          if (player_dyn_addr) {
            const uint32_t wb = player_dyn_addr + 3936u + kGuestWheelForShiftAudio[w] * 1040u;
            const float fz = ReadBeF32(mem, wb + 676u);
            if (std::isfinite(fz) && fz >= 0.0f && fz < 120000.0f && out.cars[0].wheels[w].contact) {
              wload = std::clamp(fz / 3500.0f, 0.05f, 3.0f);
            }
            const float pen = ReadBeF32(mem, wb + 724u);
            if (std::isfinite(pen) && pen > 0.0f && pen < 0.5f) {
              wpen = std::clamp(pen, 0.0f, 0.15f);
              wsvel = (wpen - prev_wheel_pen_[w]) / std::max(out.dt_sec, 0.004f);
              prev_wheel_pen_[w] = wpen;
            }
          }
          ai.wheels[w].load = wload;
          ai.wheels[w].bottom_out_force = (wpen > 0.001f) ? wpen : 0.0f;
          ai.wheels[w].susp_vel = wsvel;
          ai.wheels[w].surface_index = int16_t(out.cars[0].wheels[w].surface_index);
          ai.wheels[w].surface_group = map_fh2_surface_group(out.cars[0].wheels[w].surface_index);
          ai.wheels[w].contact = out.cars[0].wheels[w].contact;
        }
        ai.other_cars.reserve(out.car_count > 1u ? out.car_count - 1u : 0u);
        for (uint32_t ci = 1u; ci < out.car_count; ++ci) {
          const ShiftCarState& oc = out.cars[ci];
          lavender_shift::native_audio::forzatech_audio_bridge::OtherCarInput o{};
          o.car_id = oc.car_id;
          for (int k = 0; k < 3; ++k) {
            o.position[k] = float(oc.position[k]);
            o.velocity[k] = oc.velocity[k];
          }
          const float v = std::sqrt(oc.velocity[0] * oc.velocity[0] +
                                    oc.velocity[1] * oc.velocity[1] +
                                    oc.velocity[2] * oc.velocity[2]);
          o.speed_mph = v * 2.2369363f;
          const float real_ai_rpm = car_real_rpm[ci];
          o.rpm = (std::isfinite(real_ai_rpm) && real_ai_rpm >= 500.0f)
                      ? std::clamp(real_ai_rpm, 650.0f, 9500.0f)
                      : std::clamp(1100.0f + o.speed_mph * 65.0f, 900.0f, 7500.0f);
          o.throttle = std::clamp(oc.throttle, 0.0f, 1.0f);
          o.is_traffic = oc.prefer_slod;
          o.archetype = oc.prefer_slod ? 6u : uint8_t(uint32_t(std::abs(oc.car_id)) % 5u);
          o.slip = std::clamp(std::fabs(oc.wheels[0].slip_ratio) +
                              std::fabs(oc.wheels[2].slip_ratio), 0.0f, 2.0f);
          o.surface_group = map_fh2_surface_group(oc.wheels[0].surface_index);
          ai.other_cars.push_back(o);
        }
        lavender_shift::native_audio::forzatech_audio_bridge::UpdateFromGuestScene(ai);
      } else {
        lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
      }

      // Guard against stale/uninitialized camera matrices far from the player car
      // (e.g. during pre-race lobby or loading cuts before narrow_view settles).
      if (camera_valid) {
        const double cdx = out.eye_d[0] - out.cars[0].position[0];
        const double cdy = out.eye_d[1] - out.cars[0].position[1];
        const double cdz = out.eye_d[2] - out.cars[0].position[2];
        const double cdist2 = cdx * cdx + cdy * cdy + cdz * cdz;
        if (!std::isfinite(cdist2) || cdist2 > 2500.0 * 2500.0) camera_valid = false;
      }

      // In Bumper camera (camera_mode == 4), keep cars[0] as the player car for
      // velocity/motion-space/audio/SH probes and hide only its exterior chassis.
      if (out.camera_mode == 4u && out.car_count > 0u) {
        out.cars[0].fade_alpha = 0.0f;
      }
    }
    const bool showroom_or_hub_ok = is_showroom_track || (narrow_view && camera_valid);
    out.valid_3d = (player_idx != UINT32_MAX) && out.load_game_ready && camera_valid &&
                   (game_view_active || pause_open || rewind_active || showroom_or_hub_ok);
    if (out.valid_3d && !narrow_view && !is_showroom_track && !pause_open) {
      had_live_driving_frame_ = true;
    } else {
      had_live_driving_frame_ = false;
    }
  }

  static void OnDeviceReadyThunk(void* user, const rex::system::NativeVulkanDeviceInfo& info) {
    static_cast<BridgeState*>(user)->OnDeviceReady(info);
  }
  static void OnDeviceShutdownThunk(void* user) {
    static_cast<BridgeState*>(user)->OnDeviceShutdown();
  }
  static bool OnPrepareSwapThunk(void* user, const rex::system::NativePreSwapRequest& req,
                                 rex::system::NativePreSwapResult& out) {
    return static_cast<BridgeState*>(user)->OnPrepareSwap(req, out);
  }
  static void OnFinishSwapThunk(void* user, uint64_t seq) {
    static_cast<BridgeState*>(user)->OnFinishSwap(seq);
  }

  void OnDeviceReady(const rex::system::NativeVulkanDeviceInfo& info) {
    std::lock_guard<std::mutex> lock(mutex_);
    dev_info_ = info;
    have_device_ = true;
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(info.get_instance_proc_addr);
    auto inst = reinterpret_cast<VkInstance>(info.instance);
    auto dev = reinterpret_cast<VkDevice>(info.device);
    if (gipa && inst && dev) {
      vkGetPhysicalDeviceMemoryProperties_ =
          reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
              gipa(inst, "vkGetPhysicalDeviceMemoryProperties"));
      auto gdpa =
          reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(inst, "vkGetDeviceProcAddr"));
      if (gdpa) {
        vkCreateImage_ = reinterpret_cast<PFN_vkCreateImage>(gdpa(dev, "vkCreateImage"));
        vkDestroyImage_ = reinterpret_cast<PFN_vkDestroyImage>(gdpa(dev, "vkDestroyImage"));
        vkGetImageMemoryRequirements_ = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(
            gdpa(dev, "vkGetImageMemoryRequirements"));
        vkAllocateMemory_ = reinterpret_cast<PFN_vkAllocateMemory>(gdpa(dev, "vkAllocateMemory"));
        vkFreeMemory_ = reinterpret_cast<PFN_vkFreeMemory>(gdpa(dev, "vkFreeMemory"));
        vkBindImageMemory_ =
            reinterpret_cast<PFN_vkBindImageMemory>(gdpa(dev, "vkBindImageMemory"));
        vkCreateImageView_ =
            reinterpret_cast<PFN_vkCreateImageView>(gdpa(dev, "vkCreateImageView"));
        vkDestroyImageView_ =
            reinterpret_cast<PFN_vkDestroyImageView>(gdpa(dev, "vkDestroyImageView"));
        vkDeviceWaitIdle_ = reinterpret_cast<PFN_vkDeviceWaitIdle>(gdpa(dev, "vkDeviceWaitIdle"));
      }
    }
    if (REXCVAR_GET(lavender_native_renderer) == "native" ||
        REXCVAR_GET(lavender_native_renderer_compare) != 0u) {
      StartAsyncInitLocked();
    }
  }

  void OnDeviceShutdown() {
    if (shutting_down_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    g_renderer_ready.store(false, std::memory_order_release);
    g_bypass_active.store(false, std::memory_order_release);
    g_full_bypass_active.store(false, std::memory_order_release);
    JoinInitThread();
    JoinPrimeThread();
    std::lock_guard<std::mutex> lock(mutex_);
    ShutdownRendererLocked();
    have_device_ = false;
  }

  void MaybeStartAsyncInit() {
    std::lock_guard<std::mutex> lock(mutex_);
    StartAsyncInitLocked();
  }

  void StartAsyncInitLocked() {
    if (ctx_ || !have_device_ || shutting_down_.load(std::memory_order_acquire)) return;
    if (init_started_.exchange(true, std::memory_order_acq_rel)) return;
    const auto dev_copy = dev_info_;
    const auto mount_copy = mount_;
    init_thread_ = std::thread([this, dev_copy, mount_copy]() {
      InitRendererBackground(dev_copy, mount_copy);
    });
  }

  void JoinInitThread() {
    std::thread to_join;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      to_join = std::move(init_thread_);
    }
    if (to_join.joinable()) to_join.join();
  }

  void JoinPrimeThread() {
    std::thread to_join;
    {
      std::lock_guard<std::mutex> lock(prime_mutex_);
      to_join = std::move(prime_thread_);
    }
    if (to_join.joinable()) to_join.join();
    prime_running_.store(false, std::memory_order_release);
  }

  void ProbeGuestSpawnForPriming() {
    auto* ks = rex::system::kernel_state();
    auto* mem = ks ? ks->memory() : nullptr;
    if (!mem) return;
    const uint32_t world_raw = lavender_shift::render_settings::World();
    const uint32_t world = (world_raw && GuestReadable(mem, world_raw, 0x104u)) ? world_raw : 0u;
    if (!world) return;
    const uint32_t session = ReadGuestPtr(mem, world + 124u, 68u);
    if (!session) return;
    const uint32_t mode = ReadBeU32(mem, session + 56u);
    if (mode != 3u && mode != 17u && mode != 18u && mode != 20u) return;
    const uint32_t track_id = ReadBeU32(mem, session + 60u);
    const uint32_t begin = ReadBeU32(mem, world + 128u);
    const uint32_t end = ReadBeU32(mem, world + 132u);
    if (end <= begin || end - begin > 4u * 64u || !GuestReadable(mem, begin, end - begin)) return;
    for (uint32_t entry = begin; entry < end; entry += 4u) {
      const uint32_t car = ReadGuestPtr(mem, entry, 12448u);
      if (!car) continue;
      if (ReadBeU32(mem, car + 11728u) != 0u) continue;  // player only
      const int32_t cid = int32_t(ReadBeU32(mem, car + 11856u));
      char mname[64]{};
      ReadGuestMsvcString(mem, car + 12388u, mname, sizeof(mname));
      if (cid > 0 || mname[0] != '\0') {
        PrewarmPlayerCar(cid, mname[0] ? mname : nullptr, car);
      }
      return;
    }
  }

 public:
  void PrewarmPlayerCar(int32_t car_id, const char* media_name, uint64_t stable_id) {
    if (car_id <= 0 && (!media_name || !*media_name)) return;
    if (prewarmed_car_id_.load(std::memory_order_relaxed) == car_id && car_id > 0) return;
    if (!g_renderer_ready.load(std::memory_order_acquire)) {
      pending_prewarm_car_id_.store(car_id, std::memory_order_release);
      return;
    }
    std::lock_guard<std::mutex> cl(ctx_mutex_);
    if (ctx_ && api_.prewarm_car) {
      (void)api_.prewarm_car(ctx_, car_id, media_name, stable_id);
      if (car_id > 0) prewarmed_car_id_.store(car_id, std::memory_order_relaxed);
    }
  }

  void NotifySaveDecrypted() { save_decrypted_.store(true, std::memory_order_release); }

  bool ShouldHoldLoadingScreenForPriming() const {
    if (REXCVAR_GET(lavender_native_renderer) != "native") return false;
    if (REXCVAR_GET(lavender_native_renderer_compare) != 0u) return false;
    if (!save_decrypted_.load(std::memory_order_acquire)) return false;
    if (scene_primed_.load(std::memory_order_acquire)) return false;
    if (g_bypass_active.load(std::memory_order_acquire)) return false;
    return true;
  }

  void RegisterLoadingScreenDeadline(uint32_t renderer_guest_addr) {
    if (!renderer_guest_addr) return;
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    held_loading_renderer_.store(renderer_guest_addr, std::memory_order_release);
    held_loading_start_ns_.store(now_ns, std::memory_order_release);
  }

  void TriggerCollisionVfx(const double pos[3], const float normal[3], const float vel[3],
                           float rel_speed_mps, bool should_spark, bool glass_shatter) {
    if (!g_renderer_ready.load(std::memory_order_acquire) || !api_.trigger_collision_vfx) return;
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) return;
    api_.trigger_collision_vfx(ctx_, pos, normal, vel, rel_speed_mps, should_spark ? 1u : 0u,
                               glass_shatter ? 1u : 0u);
  }

 private:

  void MaybeReleaseHeldLoadingScreen() {
    uint32_t renderer = held_loading_renderer_.load(std::memory_order_acquire);
    if (!renderer) return;
    const uint64_t start_ns = held_loading_start_ns_.load(std::memory_order_acquire);
    const uint64_t prime_ns = held_prime_start_ns_.load(std::memory_order_acquire);
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    const bool ready = scene_primed_.load(std::memory_order_acquire);
    const bool prime_cap = (prime_ns != 0ull) && (now_ns > prime_ns) &&
                           (now_ns - prime_ns >= 1'500'000'000ull);
    const bool outer_cap = (now_ns > start_ns) && (now_ns - start_ns >= 4'000'000'000ull);
    if (!ready && !prime_cap && !outer_cap) return;
    if (!held_loading_renderer_.compare_exchange_strong(renderer, 0u, std::memory_order_acq_rel)) {
      return;
    }
    held_prime_start_ns_.store(0ull, std::memory_order_release);
    auto* ks = rex::system::kernel_state();
    auto* mem = ks ? ks->memory() : nullptr;
    if (!mem || !GuestReadable(mem, renderer + 2088u, 8u)) return;
    // Clear FH1 loading screen minimum-time deadline (-1.0) so it exits immediately.
    constexpr uint64_t kNoDeadline = 0xBFF0000000000000ull;
    *mem->TranslateVirtual<rex::be_u64*>(renderer + 2088u) = kNoDeadline;
    const double hold_ms = double(now_ns - start_ns) / 1e6;
    const char* why = ready ? "primed" : (prime_cap ? "prime_cap" : "outer_cap");
    REXLOG_INFO("ForzaTech loading screen hold released ({}, {:.1f} ms)", why, hold_ms);
    lavender_shift::diagnostics::RecordEvent(
        "native_renderer.loading_hold_released",
        {{"reason", why}, {"hold_ms", fmt::format("{:.1f}", hold_ms)}});
  }

  void MaybeStartPrimeSpawn(const char* world_name, double fx, double fz, int32_t car_id,
                            const char* media_name, uint64_t stable_id) {
    if (shutting_down_.load(std::memory_order_acquire)) return;
    if (prime_running_.exchange(true, std::memory_order_acq_rel)) return;
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    held_prime_start_ns_.store(now_ns, std::memory_order_release);
    std::string wname = (world_name && *world_name) ? std::string(world_name) : "anthem";
    std::string mname = (media_name && *media_name) ? std::string(media_name) : std::string();
    std::lock_guard<std::mutex> plock(prime_mutex_);
    if (prime_thread_.joinable()) prime_thread_.join();
    prime_thread_ = std::thread([this, wname = std::move(wname), fx, fz, car_id,
                                 mname = std::move(mname), stable_id]() {
      const auto t0 = std::chrono::steady_clock::now();
      if (!shutting_down_.load(std::memory_order_acquire)) {
        char err[256]{};
        uint8_t ready = 0u;
        bool has_prime_api = false;
        for (int attempt = 0; attempt < 150 && !shutting_down_.load(std::memory_order_acquire);
             ++attempt) {
          {
            // Lock ctx_mutex_ ONLY for the brief prime_spawn poll; release BEFORE sleeping
            // so the Vulkan record thread never blocks on a 1.5s prime wait.
            std::lock_guard<std::mutex> cl(ctx_mutex_);
            if (!ctx_) break;
            if (!api_.prime_spawn) {
              active_world_name_ = wname;
              scene_primed_.store(true, std::memory_order_release);
              break;
            }
            has_prime_api = true;
            if (api_.prime_spawn(ctx_, wname.c_str(), fx, fz, car_id,
                                 mname.empty() ? nullptr : mname.c_str(), stable_id, &ready, err,
                                 sizeof(err)) != 0) {
              REXLOG_WARN("ForzaTech prime_spawn failed ({}): {}", wname, err);
              break;
            }
          }
          if (ready != 0u) break;
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (has_prime_api && !shutting_down_.load(std::memory_order_acquire)) {
          {
            std::lock_guard<std::mutex> cl(ctx_mutex_);
            if (ctx_) {
              active_world_name_ = wname;
              if (api_.reset_auto_exposure) api_.reset_auto_exposure(ctx_);
              if (!reprime_needed_.load(std::memory_order_acquire)) {
                scene_primed_.store(true, std::memory_order_release);
              }
            }
          }
          const double prime_ms =
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                  .count();
          REXLOG_INFO("ForzaTech prime_spawn complete ({}@{:.0f},{:.0f}, ready={}) in {:.1f} ms",
                      wname, fx, fz, ready != 0u, prime_ms);
          lavender_shift::diagnostics::RecordEvent(
              "native_renderer.prime_complete",
              {{"world", wname},
               {"ready", ready != 0u ? "1" : "0"},
               {"prime_ms", fmt::format("{:.1f}", prime_ms)}});
        }
      }
      prime_running_.store(false, std::memory_order_release);
    });
  }

  void InitRendererBackground(const rex::system::NativeVulkanDeviceInfo& dev_copy,
                              const MountConfig& mount_copy) {
    RenderApi local_api{};
    if (!local_api.Load()) return;
    ShiftBorrowedVulkanDesc desc{};
    desc.abi_version = SHIFT_FORZATECH_RENDER_ABI_VERSION;
    desc.instance = dev_copy.instance;
    desc.physical_device = dev_copy.physical_device;
    desc.device = dev_copy.device;
    desc.get_instance_proc_addr =
        reinterpret_cast<ShiftVkGetInstanceProcAddrFn>(dev_copy.get_instance_proc_addr);
    desc.graphics_queue_family = dev_copy.graphics_queue_family;
    desc.graphics_queue = dev_copy.graphics_queue;
    desc.transfer_queue = dev_copy.transfer_queue;
    desc.queue_lock_user = dev_copy.queue_lock_user;
    desc.lock_queue = dev_copy.lock_queue;
    desc.unlock_queue = dev_copy.unlock_queue;
    desc.enabled_features = dev_copy.enabled_feature_bits;
    desc.msaa = EffectiveNativeMsaa();
    desc.shadow_size = REXCVAR_GET(lavender_native_renderer_shadow_size);
    desc.shadow_cascades = REXCVAR_GET(lavender_native_renderer_shadow_cascades);
    desc.anisotropy = 16.0f;
    desc.rt_mode = uint8_t(REXCVAR_GET(lavender_native_renderer_rt));
    desc.quality_preset = uint8_t(REXCVAR_GET(lavender_native_renderer_quality));
    desc.reverse_z = 1u;
    std::string pcache_u8;
    const auto state_root = lavender_shift::diagnostics::LogsDir().parent_path();
    if (!state_root.empty()) {
      const auto cache_path = state_root / "cache" / "shift_forzatech_vk_cache.bin";
      pcache_u8 = cache_path.string();
      desc.pipeline_cache_path = pcache_u8.c_str();
    }

    ShiftRenderContext* local_ctx = nullptr;
    char err[512]{};
    if (local_api.create(&desc, &local_ctx, err, sizeof(err)) != 0 || !local_ctx) {
      REXLOG_ERROR("ForzaTech native renderer create failed: {}", err);
      local_api.Unload();
      return;
    }
    {
      std::lock_guard<std::mutex> lock(fmv_mutex_);
      fmv_ctx_ = local_ctx;
      fmv_open_file_ = local_api.fmv_open_file;
      fmv_close_ = local_api.fmv_close;
      fmv_update_ = local_api.fmv_update;
      fmv_read_audio_stereo_ = local_api.fmv_read_audio_stereo;
      fmv_record_frame_ = local_api.fmv_record_frame;
      if (!pending_fmv_guest_path_.empty()) {
        const std::string pending = std::move(pending_fmv_guest_path_);
        pending_fmv_guest_path_.clear();
        (void)TryOpenNativeFmvLocked(pending);
      }
    }
    if (!shutting_down_.load(std::memory_order_acquire) && !mount_copy.game_root.empty()) {
      const std::string game_u8 = mount_copy.game_root.string();
      const std::string tu_u8 = mount_copy.tu_path.string();
      const std::string dlc_u8 = mount_copy.dlc_dir.string();
      std::vector<std::string> mod_u8;
      std::vector<const char*> mod_ptrs;
      for (const auto& m : mount_copy.mod_roots) {
        if (mod_u8.size() >= SHIFT_RENDER_MAX_EXTRA_ROOTS) break;
        mod_u8.push_back(m.string());
      }
      for (const auto& s : mod_u8) mod_ptrs.push_back(s.c_str());

      ShiftContentMountDesc mdesc{};
      mdesc.game_root = game_u8.c_str();
      mdesc.tu_path = tu_u8.empty() ? nullptr : tu_u8.c_str();
      mdesc.dlc_dir = dlc_u8.empty() ? nullptr : dlc_u8.c_str();
      mdesc.mod_root_count = uint32_t(mod_ptrs.size());
      for (uint32_t i = 0; i < mdesc.mod_root_count; ++i) mdesc.mod_roots[i] = mod_ptrs[i];
      // Defer initial world chunk streaming until the first save/player XYZ arrives via
      // shift_render_prime_spawn so we never waste seconds streaming default_spawn (0,0).
      mdesc.game_id = "fh2";
      mdesc.world_name = local_api.prime_spawn ? nullptr : "anthem";
      mdesc.stream_radius_m = 0.0f;
      if (local_api.mount_content(local_ctx, &mdesc, err, sizeof(err)) != 0) {
        REXLOG_WARN("ForzaTech content mount warning ({}): {}", game_u8, err);
      } else {
        REXLOG_INFO("ForzaTech native renderer mounted FH2 content from {} (async)", game_u8);
      }
      if (!shutting_down_.load(std::memory_order_acquire)) {
        const uint32_t tw = REXCVAR_GET(lavender_native_target_width);
        const uint32_t th = REXCVAR_GET(lavender_native_target_height);
        const auto sx_str = rex::cvar::GetFlagByName("draw_resolution_scale_x");
        const auto sy_str = rex::cvar::GetFlagByName("draw_resolution_scale_y");
        const uint32_t sx = std::clamp(sx_str.empty() ? 1u : uint32_t(std::atoi(sx_str.c_str())), 1u, 3u);
        const uint32_t sy = std::clamp(sy_str.empty() ? 1u : uint32_t(std::atoi(sy_str.c_str())), 1u, 3u);
        const uint32_t pw = (tw >= 640u && th >= 360u) ? tw : (1280u * sx);
        const uint32_t ph = (tw >= 640u && th >= 360u) ? th : (720u * sy);
        const uint8_t want_mv = IsTemporalUpscalerActive() ? 1u : 0u;
        if (local_api.prewarm_ex) {
          (void)local_api.prewarm_ex(local_ctx, pw, ph,
                                     uint32_t(VK_FORMAT_A2B10G10R10_UNORM_PACK32), want_mv, err,
                                     sizeof(err));
        } else if (local_api.prewarm) {
          (void)local_api.prewarm(local_ctx, pw, ph,
                                  uint32_t(VK_FORMAT_A2B10G10R10_UNORM_PACK32), err, sizeof(err));
        }
      }
    }
    if (shutting_down_.load(std::memory_order_acquire)) {
      {
        std::lock_guard<std::mutex> flock(fmv_mutex_);
        CloseNativeFmvLocked();
        fmv_ctx_ = nullptr;
      }
      local_api.destroy(local_ctx);
      local_api.Unload();
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      api_ = local_api;
      ctx_ = local_ctx;
      applied_msaa_ = desc.msaa;
      applied_shadow_size_ = desc.shadow_size;
      applied_shadow_cascades_ = desc.shadow_cascades;
      applied_rt_ = desc.rt_mode;
      applied_quality_ = desc.quality_preset;
      applied_gfx_desc_ = BuildNativeGraphicsDesc();
      has_applied_gfx_desc_ = true;
    }
    g_renderer_ready.store(true, std::memory_order_release);
    const int32_t queued_car = pending_prewarm_car_id_.exchange(0, std::memory_order_acq_rel);
    if (queued_car > 0) {
      PrewarmPlayerCar(queued_car, nullptr, 0u);
    }
  }

  bool EnsureRendererInitializedLocked() {
    if (ctx_) return true;
    if (!have_device_ || !api_.Load()) return false;

    ShiftBorrowedVulkanDesc desc{};
    desc.abi_version = SHIFT_FORZATECH_RENDER_ABI_VERSION;
    desc.instance = dev_info_.instance;
    desc.physical_device = dev_info_.physical_device;
    desc.device = dev_info_.device;
    desc.get_instance_proc_addr =
        reinterpret_cast<ShiftVkGetInstanceProcAddrFn>(dev_info_.get_instance_proc_addr);
    desc.graphics_queue_family = dev_info_.graphics_queue_family;
    desc.graphics_queue = dev_info_.graphics_queue;
    desc.transfer_queue = dev_info_.transfer_queue;
    desc.queue_lock_user = dev_info_.queue_lock_user;
    desc.lock_queue = dev_info_.lock_queue;
    desc.unlock_queue = dev_info_.unlock_queue;
    desc.enabled_features = dev_info_.enabled_feature_bits;
    desc.msaa = EffectiveNativeMsaa();
    desc.shadow_size = REXCVAR_GET(lavender_native_renderer_shadow_size);
    desc.shadow_cascades = REXCVAR_GET(lavender_native_renderer_shadow_cascades);
    desc.anisotropy = 16.0f;
    desc.rt_mode = uint8_t(REXCVAR_GET(lavender_native_renderer_rt));
    desc.quality_preset = uint8_t(REXCVAR_GET(lavender_native_renderer_quality));
    desc.reverse_z = 1u;
    std::string pcache_u8;
    const auto state_root = lavender_shift::diagnostics::LogsDir().parent_path();
    if (!state_root.empty()) {
      const auto cache_path = state_root / "cache" / "shift_forzatech_vk_cache.bin";
      pcache_u8 = cache_path.string();
      desc.pipeline_cache_path = pcache_u8.c_str();
    }

    char err[512]{};
    if (api_.create(&desc, &ctx_, err, sizeof(err)) != 0 || !ctx_) {
      REXLOG_ERROR("ForzaTech native renderer create failed: {}", err);
      ctx_ = nullptr;
      return false;
    }
    if (!mount_.game_root.empty()) {
      const std::string game_u8 = mount_.game_root.string();
      const std::string tu_u8 = mount_.tu_path.string();
      const std::string dlc_u8 = mount_.dlc_dir.string();
      std::vector<std::string> mod_u8;
      std::vector<const char*> mod_ptrs;
      for (const auto& m : mount_.mod_roots) {
        if (mod_u8.size() >= SHIFT_RENDER_MAX_EXTRA_ROOTS) break;
        mod_u8.push_back(m.string());
      }
      for (const auto& s : mod_u8) mod_ptrs.push_back(s.c_str());

      ShiftContentMountDesc mdesc{};
      mdesc.game_root = game_u8.c_str();
      mdesc.tu_path = tu_u8.empty() ? nullptr : tu_u8.c_str();
      mdesc.dlc_dir = dlc_u8.empty() ? nullptr : dlc_u8.c_str();
      mdesc.mod_root_count = uint32_t(mod_ptrs.size());
      for (uint32_t i = 0; i < mdesc.mod_root_count; ++i) mdesc.mod_roots[i] = mod_ptrs[i];
      mdesc.game_id = "fh2";
      mdesc.world_name = "anthem";
      mdesc.stream_radius_m = 0.0f;
      if (api_.mount_content(ctx_, &mdesc, err, sizeof(err)) != 0) {
        REXLOG_WARN("ForzaTech content mount warning ({}): {}", game_u8, err);
      } else {
        REXLOG_INFO("ForzaTech native renderer mounted FH2 content from {}", game_u8);
      }
    }
    return true;
  }

  void WaitDeviceIdleLocked() {
    auto dev = reinterpret_cast<VkDevice>(dev_info_.device);
    if (!dev || !vkDeviceWaitIdle_) return;
    if (dev_info_.lock_queue) dev_info_.lock_queue(dev_info_.queue_lock_user, 0u);
    vkDeviceWaitIdle_(dev);
    if (dev_info_.unlock_queue) dev_info_.unlock_queue(dev_info_.queue_lock_user, 0u);
  }

  void DestroyTargetsLocked() {
    auto dev = reinterpret_cast<VkDevice>(dev_info_.device);
    if (!dev) return;
    for (auto& t : targets_) {
      if (t.view && vkDestroyImageView_) vkDestroyImageView_(dev, t.view, nullptr);
      if (t.image && vkDestroyImage_) vkDestroyImage_(dev, t.image, nullptr);
      if (t.memory && vkFreeMemory_) vkFreeMemory_(dev, t.memory, nullptr);
      t = {};
    }
  }

  bool EnsureTargetLocked(TargetSlot& t, uint32_t w, uint32_t h) {
    if (t.image && t.width == w && t.height == h) return true;
    auto dev = reinterpret_cast<VkDevice>(dev_info_.device);
    auto phys = reinterpret_cast<VkPhysicalDevice>(dev_info_.physical_device);
    if (!dev || !phys || !vkCreateImage_ || !vkAllocateMemory_ || !vkBindImageMemory_ ||
        !vkCreateImageView_ || !vkGetImageMemoryRequirements_ ||
        !vkGetPhysicalDeviceMemoryProperties_) {
      return false;
    }
    if (t.image) WaitDeviceIdleLocked();
    if (t.view && vkDestroyImageView_) vkDestroyImageView_(dev, t.view, nullptr);
    if (t.image && vkDestroyImage_) vkDestroyImage_(dev, t.image, nullptr);
    if (t.memory && vkFreeMemory_) vkFreeMemory_(dev, t.memory, nullptr);
    t = {};

    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage_(dev, &ici, nullptr, &t.image) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements_(dev, t.image, &mr);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties_(phys, &mp);
    uint32_t mem_idx = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
      if ((mr.memoryTypeBits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        mem_idx = i;
        break;
      }
    }
    if (mem_idx == UINT32_MAX) return false;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mem_idx;
    if (vkAllocateMemory_(dev, &mai, nullptr, &t.memory) != VK_SUCCESS) return false;
    if (vkBindImageMemory_(dev, t.image, t.memory, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ivci.image = t.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView_(dev, &ivci, nullptr, &t.view) != VK_SUCCESS) return false;
    t.width = w;
    t.height = h;
    return true;
  }

  void ShutdownRendererLocked() {
    {
      std::lock_guard<std::mutex> flock(fmv_mutex_);
      CloseNativeFmvLocked();
      fmv_ctx_ = nullptr;
    }
    WaitDeviceIdleLocked();
    DestroyTargetsLocked();
    if (ctx_ && api_.destroy) {
      api_.destroy(ctx_);
      ctx_ = nullptr;
    }
    api_.Unload();
    last_depth_view_.store(0u, std::memory_order_relaxed);
    last_motion_view_.store(0u, std::memory_order_relaxed);
    last_depth_w_.store(0u, std::memory_order_relaxed);
    last_depth_h_.store(0u, std::memory_order_relaxed);
  }

  struct RecordPayload {
    BridgeState* self = nullptr;
    SceneSnapshot snap{};
    TargetSlot target{};
    bool want_motion = false;
    bool is_fmv = false;
    bool draw_native_hud = false;
    bool hud_only_diff = false;
    bool camera_cut = false;
    float jitter_x = 0.0f;
    float jitter_y = 0.0f;
  };

  static int ReadNativeFmvAudioThunk(void* user, float* lr, int frames) {
    auto* self = static_cast<BridgeState*>(user);
    if (!self || !self->fmv_ctx_ || !self->fmv_read_audio_stereo_) return 0;
    return self->fmv_read_audio_stereo_(self->fmv_ctx_, lr, frames);
  }

  void CloseNativeFmvLocked() {
    lavender_shift::guest_native::SetNativeFmvAudioSource(nullptr, nullptr);
    g_native_fmv_active.store(false, std::memory_order_release);
    g_native_fmv_finished.store(false, std::memory_order_release);
    pending_fmv_guest_path_.clear();
    if (fmv_ctx_ && fmv_close_) fmv_close_(fmv_ctx_);
    has_fmv_clock_ = false;
  }

  bool TryOpenNativeFmvLocked(std::string_view guest_path) {
    if (!fmv_ctx_ || !fmv_open_file_ || !fmv_update_ || !fmv_record_frame_) return false;
    if (mount_.game_root.empty()) return false;
    std::string rel(guest_path);
    const auto colon = rel.find(':');
    if (colon != std::string::npos) rel = rel.substr(colon + 1);
    while (!rel.empty() && (rel.front() == '\\' || rel.front() == '/')) rel.erase(rel.begin());
    std::replace(rel.begin(), rel.end(), '\\', '/');
    std::filesystem::path host_path = mount_.game_root / std::filesystem::path(rel);
    std::error_code ec;
    if (!std::filesystem::exists(host_path, ec)) return false;
    const std::string host_u8 = host_path.string();
    char err[256]{};
    if (fmv_open_file_(fmv_ctx_, host_u8.c_str(), "EN", 1280u, 720u, 0u, err, sizeof(err)) != 0) {
      REXLOG_WARN("ForzaTech native FMV open failed ({}): {}", host_u8, err);
      return false;
    }
    g_native_fmv_finished.store(false, std::memory_order_release);
    g_native_fmv_active.store(true, std::memory_order_release);
    has_fmv_clock_ = false;
    lavender_shift::guest_native::SetNativeFmvAudioSource(&ReadNativeFmvAudioThunk, this);
    REXLOG_INFO("ForzaTech native FMV started: {}", host_u8);
    return true;
  }

  static void RecordCallbackThunk(void* vk_cmd, void* user) {
    auto* p = static_cast<RecordPayload*>(user);
    if (!p || !p->self) return;
    if (p->is_fmv) {
      p->self->ExecuteRecordFmv(vk_cmd, *p);
      return;
    }
    p->self->ExecuteRecord(vk_cmd, *p);
  }

  void ExecuteRecordFmv(void* vk_cmd, const RecordPayload& p) {
    std::lock_guard<std::mutex> flock(fmv_mutex_);
    if (!fmv_ctx_ || !fmv_record_frame_) return;
    ShiftRenderTargetDesc td{};
    td.cmd = vk_cmd;
    td.color_image = reinterpret_cast<ShiftVkObject>(p.target.image);
    td.color_view = reinterpret_cast<ShiftVkObject>(p.target.view);
    td.color_format = uint32_t(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    td.color_final_layout = uint32_t(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    td.width = p.target.width;
    td.height = p.target.height;
    char err[256]{};
    if (fmv_record_frame_(fmv_ctx_, &td, err, sizeof(err)) != 0) {
      REXLOG_WARN("ForzaTech native FMV record_frame failed: {}", err);
    }
  }

  void ExecuteRecord(void* vk_cmd, const RecordPayload& p) {
    const auto t_lock0 = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> cl(ctx_mutex_);
    const auto t_lock1 = std::chrono::steady_clock::now();
    if (!ctx_ || !api_.record_frame) return;
    SyncHotReloadAndLiveryLocked(p.snap);
    const auto t_sync1 = std::chrono::steady_clock::now();
    if ((p.camera_cut || reset_exposure_on_reentry_.exchange(false, std::memory_order_acq_rel)) &&
        api_.reset_auto_exposure) {
      api_.reset_auto_exposure(ctx_);
    }
    ShiftFrameDesc fd{};
    fd.frame_seq = p.snap.seq;
    std::memcpy(fd.view_proj_d, p.snap.view_proj_d, sizeof(fd.view_proj_d));
    std::memcpy(fd.eye_d, p.snap.eye_d, sizeof(fd.eye_d));
    fd.near_plane = p.snap.near_plane;
    fd.far_plane = p.snap.far_plane;
    fd.proj00 = p.snap.proj00;
    fd.proj11 = p.snap.proj11;
    if (p.target.width > 0u && p.target.height > 0u) {
      fd.jitter_uv_x = p.jitter_x / float(p.target.width);
      fd.jitter_uv_y = p.jitter_y / float(p.target.height);
    }
    // Advance real_time_sec continuously on every presented host frame (144 Hz smooth)
    // when unpaused so animated props, flags, foliage, and crowds never step at 30 Hz.
    const auto anim_now = std::chrono::steady_clock::now();
    float smooth_dt = p.snap.dt_sec;
    if (has_host_anim_clock_ && !p.snap.is_paused) {
      const float host_dt = std::clamp(
          std::chrono::duration<float>(anim_now - last_host_anim_tp_).count(), 0.001f, 0.1f);
      host_anim_time_s_ += host_dt;
      smooth_dt = host_dt;
    } else if (!has_host_anim_clock_) {
      host_anim_time_s_ = p.snap.real_time_sec;
      has_host_anim_clock_ = true;
    }
    last_host_anim_tp_ = anim_now;
    fd.time_of_day_sec = p.snap.time_of_day_sec;
    fd.real_time_sec = host_anim_time_s_;
    fd.dt_sec = smooth_dt;
    fd.is_paused = p.snap.is_paused ? 1u : 0u;
    fd.is_showroom = p.snap.is_showroom ? 1u : 0u;
    fd.want_motion_vectors = p.want_motion ? 1u : 0u;
    fd.track_id = p.snap.track_id;
    fd.game_mode = p.snap.game_mode;
    fd.camera_mode = p.snap.camera_mode;
    fd.is_rewinding = p.snap.is_rewinding ? 1u : 0u;
    fd.race_started = p.snap.race_started ? 1u : 0u;
    uint8_t pfx = 0u;
    if (REXCVAR_GET(disable_motion_blur) || p.snap.suppress_motion_blur || p.snap.is_paused ||
        p.snap.is_rewinding || p.snap.is_showroom) {
      pfx |= SHIFT_POST_FX_DISABLE_MOTION_BLUR;
    }
    if (!REXCVAR_GET(lavender_native_bloom)) pfx |= SHIFT_POST_FX_DISABLE_BLOOM;
    if (!REXCVAR_GET(lavender_native_dof)) pfx |= SHIFT_POST_FX_DISABLE_DOF;
    if (p.want_motion) pfx |= SHIFT_POST_FX_TEMPORAL_UPSCALER;
    if (p.camera_cut) pfx |= SHIFT_POST_FX_CAMERA_CUT;
    fd.post_fx_flags = pfx;
    fd.hud_only_diff_mode = p.hud_only_diff ? 1u : 0u;
    fd.race_time_s = p.snap.race_time_s;
    fd.rearview_mirror_enabled = p.snap.rearview_mirror_enabled ? 1u : 0u;
    std::memcpy(fd.mirror_vp, p.snap.mirror_vp, sizeof(fd.mirror_vp));
    std::memcpy(fd.mirror_eye, p.snap.mirror_eye, sizeof(fd.mirror_eye));
    fd.car_count = p.snap.car_count;
    fd.cars = p.snap.cars;
    fd.checkpoint_count = p.snap.checkpoint_count;
    fd.checkpoints = p.snap.checkpoints;
    fd.driving_line_vertex_count = p.snap.driving_line_count;
    fd.driving_line_vertices = p.snap.driving_line;
    fd.animated_object_count = p.snap.animated_object_count;
    fd.animated_objects = p.snap.animated_objects;
    ShiftDrivingHudState hud_local{};
    if (p.draw_native_hud) {
      hud_local = p.snap.hud;
      hud_local.blips = p.snap.hud_blips;
      hud_local.leaderboard = p.snap.hud_leaderboard;
      hud_local.gps_route = p.snap.hud_gps_route;
      hud_local.gps_route_count = p.snap.hud_gps_route_count;
      fd.hud = &hud_local;
    }

    ShiftRenderTargetDesc td{};
    td.cmd = vk_cmd;
    td.color_image = reinterpret_cast<ShiftVkObject>(p.target.image);
    td.color_view = reinterpret_cast<ShiftVkObject>(p.target.view);
    td.color_format = uint32_t(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    td.color_final_layout = uint32_t(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    td.width = p.target.width;
    td.height = p.target.height;

    ShiftRenderFrameOutput info{};
    char err[256]{};
    if (api_.record_frame(ctx_, &fd, &td, &info, err, sizeof(err)) != 0) {
      REXLOG_WARN("ForzaTech record_frame failed: {}", err);
    } else {
      if (info.adapted_luminance > 0.0f) {
        last_adapted_lum_.store(info.adapted_luminance, std::memory_order_relaxed);
      }
      last_depth_view_.store(info.depth_view, std::memory_order_release);
      last_motion_view_.store(info.motion_view, std::memory_order_release);
      last_depth_w_.store(info.depth_width, std::memory_order_release);
      last_depth_h_.store(info.depth_height, std::memory_order_release);
      lavender_shift::diagnostics::NativeRecordSample ns{};
      ns.frame_seq = p.snap.seq;
      ns.capture_guest_ms = float(last_capture_ms_.load(std::memory_order_relaxed));
      ns.mutex_wait_ms = float(std::chrono::duration<double, std::milli>(t_lock1 - t_lock0).count());
      ns.livery_sync_ms = float(std::chrono::duration<double, std::milli>(t_sync1 - t_lock1).count());
      ns.tod_lut_ms = info.cpu_ms.tod_lut_ms;
      ns.stream_poll_ms = info.cpu_ms.stream_poll_ms;
      ns.car_drain_ms = info.cpu_ms.car_drain_ms;
      ns.world_life_ms = info.cpu_ms.world_life_ms;
      ns.hud_build_ms = info.cpu_ms.hud_build_ms;
      ns.vk_record_ms = info.cpu_ms.vk_record_ms;
      ns.total_native_cpu_ms = info.cpu_ms.total_ms;
      ns.native_gpu_ms = info.gpu_frame_ms;
      ns.gpu_pass_count = std::min<uint32_t>(info.gpu_pass_count, 16u);
      for (uint32_t pi = 0; pi < ns.gpu_pass_count; ++pi) {
        std::memcpy(ns.gpu_passes[pi].name, info.gpu_passes[pi].name,
                    sizeof(ns.gpu_passes[pi].name));
        ns.gpu_passes[pi].gpu_ms = info.gpu_passes[pi].gpu_ms;
      }
      lavender_shift::diagnostics::RecordNativeRenderSample(ns);
      if (api_.get_debug_stats) {
        const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        const uint64_t active_until = debug_overlay_active_until_ns_.load(std::memory_order_relaxed);
        const bool need_initial = !has_debug_stats_atomic_.load(std::memory_order_relaxed);
        const bool need_once = poll_stats_once_.exchange(false, std::memory_order_acq_rel);
        const bool overlay_vis = debug_overlay_visible_.load(std::memory_order_relaxed);
        if (need_initial || need_once ||
            ((overlay_vis || now_ns <= active_until) &&
             now_ns - last_debug_stats_poll_ns_ >= 100'000'000ull)) {
          ShiftRenderDebugStats ds{};
          if (api_.get_debug_stats(ctx_, &ds) == 0) {
            std::lock_guard<std::mutex> dlock(debug_stats_mutex_);
            last_debug_stats_ = ds;
            has_debug_stats_ = true;
            has_debug_stats_atomic_.store(true, std::memory_order_relaxed);
            last_debug_stats_poll_ns_ = now_ns;
          }
        }
      }
    }
  }

  void SyncHotReloadAndLiveryLocked(const SceneSnapshot& latest) {
    const ShiftNativeGraphicsDesc gfx = BuildNativeGraphicsDesc();
    if (api_.set_graphics &&
        (!has_applied_gfx_desc_ ||
         std::memcmp(&gfx, &applied_gfx_desc_, sizeof(gfx)) != 0)) {
      WaitDeviceIdleLocked();
      char err[256]{};
      if (api_.set_graphics(ctx_, &gfx, err, sizeof(err)) == 0) {
        applied_gfx_desc_ = gfx;
        has_applied_gfx_desc_ = true;
        applied_msaa_ = gfx.msaa;
        applied_shadow_size_ = gfx.shadow_size;
        applied_shadow_cascades_ = gfx.shadow_cascades;
        applied_rt_ = gfx.rt_mode;
        applied_quality_ = gfx.quality_preset;
        last_depth_view_.store(0u, std::memory_order_relaxed);
        last_motion_view_.store(0u, std::memory_order_relaxed);
      } else {
        REXLOG_WARN("ForzaTech set_graphics failed: {}", err);
      }
    } else if (!api_.set_graphics && api_.set_quality &&
               (gfx.msaa != applied_msaa_ || gfx.shadow_size != applied_shadow_size_ ||
                gfx.shadow_cascades != applied_shadow_cascades_ || gfx.rt_mode != applied_rt_ ||
                gfx.quality_preset != applied_quality_)) {
      WaitDeviceIdleLocked();
      char err[256]{};
      if (api_.set_quality(ctx_, gfx.msaa, gfx.shadow_size, gfx.shadow_cascades, gfx.rt_mode,
                           gfx.quality_preset, err, sizeof(err)) == 0) {
        applied_msaa_ = gfx.msaa;
        applied_shadow_size_ = gfx.shadow_size;
        applied_shadow_cascades_ = gfx.shadow_cascades;
        applied_rt_ = gfx.rt_mode;
        applied_quality_ = gfx.quality_preset;
        last_depth_view_.store(0u, std::memory_order_relaxed);
        last_motion_view_.store(0u, std::memory_order_relaxed);
      } else {
        REXLOG_WARN("ForzaTech set_quality failed: {}", err);
      }
    }

    if (api_.set_car_damage) {
      for (uint32_t ci = 0u; ci < latest.car_count; ++ci) {
        const DamageMirrorState& dmg = latest.car_damages[ci];
        if (!dmg.valid || !dmg.stable_id) continue;
        const auto it = last_damage_by_id_.find(dmg.stable_id);
        const DamageMirrorState prev = (it != last_damage_by_id_.end()) ? it->second : DamageMirrorState{};
        if (!prev.valid || std::fabs(dmg.overall_damage - prev.overall_damage) > 0.005f ||
            dmg.detached_mask != prev.detached_mask ||
            std::fabs(dmg.body_dirt - prev.body_dirt) > 0.02f ||
            std::fabs(dmg.tyre_dirt - prev.tyre_dirt) > 0.02f) {
          api_.set_car_damage(ctx_, dmg.stable_id, dmg.body_dirt, dmg.tyre_dirt,
                              dmg.overall_damage, dmg.detached_mask);
          last_damage_by_id_[dmg.stable_id] = dmg;
        }
      }
    }

    if ((api_.set_car_livery_blocks || api_.set_car_livery_rgba) && latest.car_count > 0u) {
      auto* ks = rex::system::kernel_state();
      auto* mem = ks ? ks->memory() : nullptr;
      uint32_t uploads_this_frame = 0u;
      for (uint32_t ci = 0; ci < latest.car_count && uploads_this_frame < 1u; ++ci) {
        const LiveryMirrorEntry& liv = latest.liveries[ci];
        if (!liv.stable_id) continue;
        const auto it = last_liveries_by_id_.find(liv.stable_id);
        const LiveryMirrorEntry prev = (it != last_liveries_by_id_.end()) ? it->second : LiveryMirrorEntry{};
        const bool changed = (liv.has_baked != prev.has_baked || liv.base_addr != prev.base_addr ||
                              liv.data_format != prev.data_format || liv.width != prev.width ||
                              liv.height != prev.height || liv.pitch_px != prev.pitch_px ||
                              liv.tiled != prev.tiled);
        if (!changed) continue;
        if (liv.has_baked) {
          // Skip expensive CPU Xenos untiling while this car's async .carbin bake is still in flight.
          if (api_.has_car_asset && api_.has_car_asset(ctx_, liv.stable_id) == 0) continue;
          char err[256]{};
          uint32_t fmt = SHIFT_LIVERY_FMT_RGBA8;
          if (api_.set_car_livery_blocks &&
              ExtractGuestLiveryBlocks(mem, liv, livery_scratch_, fmt)) {
            if (api_.set_car_livery_blocks(ctx_, liv.stable_id, livery_scratch_.data(),
                                           livery_scratch_.size(), liv.width, liv.height, fmt, err,
                                           sizeof(err)) == 0) {
              last_liveries_by_id_[liv.stable_id] = liv;
              ++uploads_this_frame;
            }
          } else if (api_.set_car_livery_rgba &&
                     DecodeGuestLiveryToRgba(mem, liv, livery_scratch_)) {
            if (api_.set_car_livery_rgba(ctx_, liv.stable_id, livery_scratch_.data(), liv.width,
                                         liv.height, err, sizeof(err)) == 0) {
              last_liveries_by_id_[liv.stable_id] = liv;
              ++uploads_this_frame;
            }
          }
        } else if (api_.clear_car_livery && prev.has_baked) {
          api_.clear_car_livery(ctx_, liv.stable_id);
          last_liveries_by_id_[liv.stable_id] = liv;
        }
      }
    }
  }

  bool OnPrepareSwap(const rex::system::NativePreSwapRequest& req,
                     rex::system::NativePreSwapResult& out) {
    if (g_native_fmv_active.load(std::memory_order_acquire)) {
      std::lock_guard<std::mutex> flock(fmv_mutex_);
      if (fmv_ctx_ && fmv_update_ && fmv_record_frame_) {
        const auto now = std::chrono::steady_clock::now();
        double dt = 1.0 / 60.0;
        if (has_fmv_clock_) {
          dt = std::clamp(std::chrono::duration<double>(now - last_fmv_time_).count(), 0.001, 0.1);
        }
        last_fmv_time_ = now;
        has_fmv_clock_ = true;
        uint8_t finished = 0u;
        (void)fmv_update_(fmv_ctx_, dt, 1u, &finished);
        if (finished != 0u) g_native_fmv_finished.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        const uint32_t slot = target_index_++ % kTargetSlots;
        if (EnsureTargetLocked(targets_[slot], req.width, req.height)) {
          RecordPayload& payload = payloads_[slot];
          payload.self = this;
          payload.target = targets_[slot];
          payload.is_fmv = true;
          out.active = true;
          out.record_callback = &RecordCallbackThunk;
          out.record_user = &payload;
          out.color_image = reinterpret_cast<uint64_t>(targets_[slot].image);
          out.color_view = reinterpret_cast<uint64_t>(targets_[slot].view);
          out.adapted_luminance = 0.5f;
          out.compare_mode = 0u;
          return true;
        }
      }
    }
    const uint32_t cap_st = dual_cap_state_.load(std::memory_order_acquire);
    const uint32_t cvar_compare = REXCVAR_GET(lavender_native_renderer_compare);
    const bool renderer_native = (REXCVAR_GET(lavender_native_renderer) == "native");
    const bool hold_exit = !renderer_native && cvar_compare == 0u && cap_st == 0u &&
                           (req.frame_sequence <= exit_hold_until_seq_.load(std::memory_order_acquire));
    if (!renderer_native && cvar_compare == 0u && cap_st == 0u && !hold_exit) return false;
    if (!g_renderer_ready.load(std::memory_order_acquire)) return false;
    if (!scene_primed_.load(std::memory_order_acquire)) return false;
    const uint32_t wr = ring_write_.load(std::memory_order_acquire);
    if (wr == 0u) return false;
    uint32_t compare_mode = cvar_compare;
    if (cap_st == 1u) {
      if (dual_cap_warmup_left_ > 1u) {
        --dual_cap_warmup_left_;
        return false;  // Let Xenos execute clean 3D + shadows + envmaps on warmup frames.
      }
      if (dual_cap_warmup_left_ == 1u) {
        --dual_cap_warmup_left_;
        compare_mode = 3u;  // Arms hud_snapshot_view for the next lockstep frame.
        poll_stats_once_.store(true, std::memory_order_release);
      } else {
        compare_mode = 3u;
        dual_cap_target_seq_.store(req.frame_sequence, std::memory_order_release);
        dual_cap_state_.store(2u, std::memory_order_release);
        poll_stats_once_.store(true, std::memory_order_release);
      }
    } else if (cap_st >= 2u) {
      compare_mode = 3u;
    }

    // Match req.frame_sequence in ring_ so CP never reads 1-2 frames ahead of the frame being swapped.
    const uint32_t avail = std::min(wr, kRingSize);
    const SceneSnapshot* chosen = nullptr;
    const SceneSnapshot* best_le = nullptr;
    for (uint32_t k = 0; k < avail; ++k) {
      const SceneSnapshot& s = ring_[(wr - 1u - k) & (kRingSize - 1u)];
      if (s.seq == req.frame_sequence) {
        chosen = &s;
        break;
      }
      if (s.seq <= req.frame_sequence && (!best_le || s.seq > best_le->seq)) {
        best_le = &s;
      }
    }
    const SceneSnapshot& latest =
        chosen ? *chosen : (best_le ? *best_le : ring_[(wr - 1u) & (kRingSize - 1u)]);
    const bool host_ui_open = rex::kernel::xam::xeXamIsUIActive();
    const bool holding_exit =
        ((req.frame_sequence <= exit_hold_until_seq_.load(std::memory_order_acquire)) ||
         host_ui_open) &&
        has_last_valid_snap_;
    SceneSnapshot use_snap = (!latest.valid_3d && holding_exit) ? last_valid_snap_ : latest;
    if (!use_snap.valid_3d) return false;
    if (host_ui_open) {
      use_snap.is_paused = true;
      use_snap.host_ui_open = true;
    }
    if (latest.valid_3d) {
      last_valid_snap_ = latest;
      has_last_valid_snap_ = true;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!ctx_) return false;

    const NativeFrameSizing sizing = ComputeNativeFrameSizing(req, compare_mode);
    g_native_live_render_w.store(sizing.render_w, std::memory_order_relaxed);
    g_native_live_render_h.store(sizing.render_h, std::memory_order_relaxed);
    g_native_live_output_w.store(sizing.display_w, std::memory_order_relaxed);
    g_native_live_output_h.store(sizing.display_h, std::memory_order_relaxed);
    g_native_active_aspect.store(
        compare_mode == 0u ? (float(sizing.display_w) / float(std::max(sizing.display_h, 1u)))
                           : 0.0f,
        std::memory_order_relaxed);

    const uint32_t slot = target_index_++ % kTargetSlots;
    if (!EnsureTargetLocked(targets_[slot], sizing.render_w, sizing.render_h)) return false;

    RecordPayload& payload = payloads_[slot];
    payload.self = this;
    payload.snap = use_snap;
    payload.target = targets_[slot];
    payload.want_motion = (compare_mode == 0u) && req.want_motion_vectors;
    payload.is_fmv = false;
    const bool holding_stage4_exit =
        (req.frame_sequence <= stage4_exit_hold_seq_.load(std::memory_order_acquire));
    payload.hud_only_diff = (compare_mode == 4u || compare_mode == 5u);
    payload.draw_native_hud =
        ((compare_mode == 4u || compare_mode == 5u) && use_snap.hud.enabled != 0u) ||
        ((compare_mode == 0u) &&
         (g_full_bypass_active.load(std::memory_order_acquire) || holding_stage4_exit) &&
         use_snap.pure_driving_stage4 && !req.has_hud && use_snap.hud.enabled != 0u);
    payload.jitter_x = req.jitter_x;
    payload.jitter_y = req.jitter_y;

    const double dx = use_snap.eye_d[0] - prev_eye_d_[0];
    const double dy = use_snap.eye_d[1] - prev_eye_d_[1];
    const double dz = use_snap.eye_d[2] - prev_eye_d_[2];
    const bool camera_cut = !has_prev_eye_ || (dx * dx + dy * dy + dz * dz > 100.0) ||
                            use_snap.camera_mode != prev_camera_mode_ ||
                            use_snap.is_rewinding != prev_rewinding_ ||
                            use_snap.is_showroom != prev_showroom_;
    payload.camera_cut = camera_cut;
    prev_eye_d_[0] = use_snap.eye_d[0];
    prev_eye_d_[1] = use_snap.eye_d[1];
    prev_eye_d_[2] = use_snap.eye_d[2];
    prev_camera_mode_ = use_snap.camera_mode;
    prev_rewinding_ = use_snap.is_rewinding;
    prev_showroom_ = use_snap.is_showroom;
    has_prev_eye_ = true;

    out.active = true;
    out.skip_hud_composite = host_ui_open;
    out.record_callback = &RecordCallbackThunk;
    out.record_user = &payload;
    out.color_image = reinterpret_cast<uint64_t>(targets_[slot].image);
    out.color_view = reinterpret_cast<uint64_t>(targets_[slot].view);
    out.render_width = sizing.render_w;
    out.render_height = sizing.render_h;
    out.display_width = sizing.display_w;
    out.display_height = sizing.display_h;
    out.pre_scaled_render = sizing.pre_scaled;
    out.suppress_swap_post_aa = IsTemporalUpscalerActive();
    out.adapted_luminance = last_adapted_lum_.load(std::memory_order_relaxed);
    out.near_plane = use_snap.near_plane;
    out.far_plane = use_snap.far_plane;
    out.fov_y = use_snap.fov_y;
    out.jitter_x = -req.jitter_x;
    out.jitter_y = -req.jitter_y;
    out.cut = camera_cut;
    out.compare_mode = compare_mode;
    out.compare_split =
        float(std::clamp(REXCVAR_GET(lavender_native_renderer_compare_split), 0.05, 0.95));
    if (compare_mode == 0u && req.want_motion_vectors &&
        last_depth_w_.load(std::memory_order_acquire) == sizing.render_w &&
        last_depth_h_.load(std::memory_order_acquire) == sizing.render_h) {
      out.depth_view = last_depth_view_.load(std::memory_order_acquire);
      out.motion_view = last_motion_view_.load(std::memory_order_acquire);
    }
    if (dual_cap_state_.load(std::memory_order_acquire) == 2u) {
      std::lock_guard<std::mutex> dlk(dual_cap_mutex_);
      dual_cap_meta_ = {};
      dual_cap_meta_.frame_seq = req.frame_sequence;
      dual_cap_meta_.track_id = use_snap.track_id;
      dual_cap_meta_.game_mode = use_snap.game_mode;
      dual_cap_meta_.camera_mode = use_snap.camera_mode;
      dual_cap_meta_.width = req.width;
      dual_cap_meta_.height = req.height;
      dual_cap_meta_.time_of_day_sec = use_snap.time_of_day_sec;
      dual_cap_meta_.is_paused = use_snap.is_paused;
      dual_cap_meta_.is_showroom = use_snap.is_showroom;
      dual_cap_meta_.valid = true;
      std::memcpy(dual_cap_meta_.eye_world, use_snap.eye_d, sizeof(dual_cap_meta_.eye_world));
      if (use_snap.car_count > 0u) {
        dual_cap_meta_.car_id = uint32_t(use_snap.cars[0].car_id);
        std::memcpy(dual_cap_meta_.car_world, use_snap.cars[0].position, sizeof(dual_cap_meta_.car_world));
        std::snprintf(dual_cap_meta_.car_media_name, sizeof(dual_cap_meta_.car_media_name), "%s",
                      use_snap.cars[0].media_name);
      }
      std::snprintf(dual_cap_meta_.world_name, sizeof(dual_cap_meta_.world_name), "%s",
                    active_world_name_.c_str());
      std::snprintf(dual_cap_meta_.prior_renderer, sizeof(dual_cap_meta_.prior_renderer), "%s",
                    dual_cap_prior_renderer_.c_str());
      {
        std::lock_guard<std::mutex> dslk(debug_stats_mutex_);
        if (has_debug_stats_) {
          dual_cap_meta_.resident_draws = last_debug_stats_.resident_draws;
          dual_cap_meta_.draws_drawn = last_debug_stats_.draws_drawn;
          dual_cap_meta_.draws_culled = last_debug_stats_.draws_culled;
          dual_cap_meta_.hiz_culled = last_debug_stats_.hiz_culled;
          dual_cap_meta_.shadow_draws = last_debug_stats_.shadow_draws;
          dual_cap_meta_.world_chunks = last_debug_stats_.world_chunks;
          dual_cap_meta_.world_tex_count = last_debug_stats_.world_tex_count;
          dual_cap_meta_.upload_queue = last_debug_stats_.upload_queue;
          dual_cap_meta_.loaded_cars = last_debug_stats_.loaded_cars;
          dual_cap_meta_.msaa = last_debug_stats_.msaa;
          dual_cap_meta_.vram_used_bytes = last_debug_stats_.vram_used_bytes;
          dual_cap_meta_.vram_budget_bytes = last_debug_stats_.vram_budget_bytes;
          dual_cap_meta_.adapted_luminance = last_debug_stats_.adapted_luminance;
          dual_cap_meta_.gpu_frame_ms = last_debug_stats_.gpu_frame_ms;
          std::snprintf(dual_cap_meta_.device_name, sizeof(dual_cap_meta_.device_name), "%s",
                        last_debug_stats_.device_name);
        }
      }
    }
    return true;
  }

  void OnFinishSwap(uint64_t seq) {
    if (dual_cap_state_.load(std::memory_order_acquire) == 2u &&
        seq >= dual_cap_target_seq_.load(std::memory_order_acquire)) {
      dual_cap_state_.store(3u, std::memory_order_release);
      dual_cap_cv_.notify_all();
    }
  }

 public:
  bool BeginDualCapture(std::string* reason_out) {
    if (!have_device_) {
      if (reason_out) *reason_out = "Vulkan device not initialized";
      return false;
    }
    if (IsNativeFmvActive()) {
      if (reason_out) *reason_out = "Cannot capture during video playback";
      return false;
    }
    if (g_map_view_active.load(std::memory_order_acquire)) {
      if (reason_out) *reason_out = "Close world map before capturing";
      return false;
    }
    uint32_t expected = 0u;
    if (!dual_cap_state_.compare_exchange_strong(expected, 1u, std::memory_order_acq_rel)) {
      if (reason_out) *reason_out = "Dual capture already in progress";
      return false;
    }
    {
      std::lock_guard<std::mutex> dlk(dual_cap_mutex_);
      dual_cap_prior_renderer_ = REXCVAR_GET(lavender_native_renderer);
      dual_cap_meta_ = {};
    }
    dual_cap_warmup_left_ = 3u;
    dual_cap_target_seq_.store(0u, std::memory_order_release);
    return true;
  }

  bool WaitForDualCaptureReady(DualCaptureMeta& out_meta, uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lk(dual_cap_mutex_);
    const bool ok = dual_cap_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this] {
      const uint32_t st = dual_cap_state_.load(std::memory_order_acquire);
      return st == 3u || st == 0u;
    });
    if (ok && dual_cap_state_.load(std::memory_order_acquire) == 3u && dual_cap_meta_.valid) {
      out_meta = dual_cap_meta_;
      return true;
    }
    return false;
  }

  void EndDualCapture() {
    dual_cap_state_.store(0u, std::memory_order_release);
    dual_cap_cv_.notify_all();
  }

  bool IsDualCaptureActive() const {
    return dual_cap_state_.load(std::memory_order_acquire) != 0u;
  }

  void GetUiSnapshot(NativeRenderUiSnapshot& out) {
    out = {};
    out.dll_loaded = g_renderer_ready.load(std::memory_order_acquire);
    out.renderer_ready = g_renderer_ready.load(std::memory_order_acquire);
    out.native_active = g_bypass_active.load(std::memory_order_acquire);
    out.full_bypass = g_full_bypass_active.load(std::memory_order_acquire);
    out.capture_ms = last_capture_ms_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> dlock(debug_stats_mutex_);
    out.has_stats = has_debug_stats_;
    if (has_debug_stats_) {
      out.streaming_active = last_debug_stats_.streaming_active != 0u;
      out.has_tod = last_debug_stats_.has_tod != 0u;
      out.has_lut = last_debug_stats_.has_lut != 0u;
      out.render_w = last_debug_stats_.render_w;
      out.render_h = last_debug_stats_.render_h;
      out.output_w = last_debug_stats_.output_w;
      out.output_h = last_debug_stats_.output_h;
      out.msaa = last_debug_stats_.msaa;
      out.resident_draws = last_debug_stats_.resident_draws;
      out.draws_drawn = last_debug_stats_.draws_drawn;
      out.draws_culled = last_debug_stats_.draws_culled;
      out.hiz_culled = last_debug_stats_.hiz_culled;
      out.shadow_draws = last_debug_stats_.shadow_draws;
      out.world_triangles = last_debug_stats_.world_triangles;
      out.world_chunks = last_debug_stats_.world_chunks;
      out.world_tex_count = last_debug_stats_.world_tex_count;
      out.upload_queue = last_debug_stats_.upload_queue;
      out.loaded_cars = last_debug_stats_.loaded_cars;
      out.live_particles = last_debug_stats_.live_particles;
      out.skid_segments = last_debug_stats_.skid_segments;
      out.crowd_spectators = last_debug_stats_.crowd_spectators;
      out.active_debris = last_debug_stats_.active_debris;
      out.broken_props = last_debug_stats_.broken_props;
      out.vram_used_bytes = last_debug_stats_.vram_used_bytes;
      out.vram_budget_bytes = last_debug_stats_.vram_budget_bytes;
      out.world_tex_bytes = last_debug_stats_.world_tex_bytes;
      out.tod_hours = last_debug_stats_.tod_hours;
      out.adapted_luminance = last_debug_stats_.adapted_luminance;
      out.gpu_frame_ms = last_debug_stats_.gpu_frame_ms;
      std::memcpy(out.world_pos, last_debug_stats_.world_pos, sizeof(out.world_pos));
      std::snprintf(out.device_name, sizeof(out.device_name), "%s", last_debug_stats_.device_name);
      std::snprintf(out.features, sizeof(out.features), "%s", last_debug_stats_.features);
    }
  }

  void SetDebugOverlayVisible(bool visible) {
    debug_overlay_visible_.store(visible, std::memory_order_relaxed);
  }

 public:
  void ObserveMovieOpened(std::string_view guest_path, bool skip_requested) {
    std::lock_guard<std::mutex> flock(fmv_mutex_);
    CloseNativeFmvLocked();
    if (skip_requested || !REXCVAR_GET(lavender_native_fmv)) return;
    const bool is_fullscreen = (guest_path.find("splash_intros") != std::string_view::npos) ||
                               (guest_path.find("fmv_") != std::string_view::npos);
    if (!is_fullscreen) return;
    if (!fmv_ctx_) {
      pending_fmv_guest_path_ = std::string(guest_path);
      return;
    }
    (void)TryOpenNativeFmvLocked(guest_path);
  }

  void CloseNativeFmv() {
    std::lock_guard<std::mutex> flock(fmv_mutex_);
    CloseNativeFmvLocked();
  }

  void DrawDebugOverlaySection() {
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    debug_overlay_active_until_ns_.store(now_ns + 500'000'000ull, std::memory_order_relaxed);
    ShiftRenderDebugStats ds{};
    bool valid = false;
    {
      std::lock_guard<std::mutex> dlock(debug_stats_mutex_);
      ds = last_debug_stats_;
      valid = has_debug_stats_;
    }
    const bool ready = g_renderer_ready.load(std::memory_order_acquire);
    const bool active = g_bypass_active.load(std::memory_order_acquire);
    const bool full_bypass = g_full_bypass_active.load(std::memory_order_acquire);
    const uint32_t cmp = REXCVAR_GET(lavender_native_renderer_compare);
    ImGui::Separator();
    ImGui::TextColored(active ? ImVec4(0.35f, 0.92f, 0.52f, 1.0f) : ImVec4(0.95f, 0.75f, 0.30f, 1.0f),
                       "Shift Engine Native 3D [%s%s]",
                       active ? (cmp == 1u ? "SPLIT"
                                           : (cmp == 2u ? "SBS"
                                                        : (full_bypass ? "STAGE4 ZERO-XENOS"
                                                                       : "ACTIVE")))
                              : (ready ? "STANDBY" : "UNLOADED"),
                       ds.streaming_active ? " STREAM" : "");
    if (!valid) {
      ImGui::TextUnformatted("  Waiting for native 3D frame...");
      return;
    }
    const double vram_used_mb = double(ds.vram_used_bytes) / (1024.0 * 1024.0);
    const double vram_bud_mb = double(ds.vram_budget_bytes) / (1024.0 * 1024.0);
    const double wtex_mb = double(ds.world_tex_bytes) / (1024.0 * 1024.0);
    const int tod_h = int(ds.tod_hours) % 24;
    const int tod_m = int((ds.tod_hours - float(int(ds.tod_hours))) * 60.0f) % 60;
    ImGui::Text("  %ux%u -> %ux%u  %s", ds.render_w, ds.render_h, ds.output_w, ds.output_h,
                ds.features[0] ? ds.features : "STD");
    if (ds.vram_budget_bytes > 0u) {
      ImGui::Text("  VRAM %.0f / %.0f MiB  Tex %u (%.0f MiB) Q:%u", vram_used_mb, vram_bud_mb,
                  ds.world_tex_count, wtex_mb, ds.upload_queue);
    } else {
      ImGui::Text("  VRAM %.0f MiB  Tex %u (%.0f MiB) Q:%u", vram_used_mb, ds.world_tex_count,
                  wtex_mb, ds.upload_queue);
    }
    ImGui::Text("  Draws %u / %u (Cull %u HiZ %u) Shdw %u", ds.draws_drawn, ds.resident_draws,
                ds.draws_culled, ds.hiz_culled, ds.shadow_draws);
    ImGui::Text("  Tris %.1fK  Chunks %u  Cars %u  Cap %.2fms",
                double(ds.world_triangles) * 0.001, ds.world_chunks, ds.loaded_cars,
                last_capture_ms_.load(std::memory_order_relaxed));
    ImGui::Text("  VFX:%u Skids:%u Crowds:%u Debris:%u Smashed:%u", ds.live_particles,
                ds.skid_segments, ds.crowd_spectators, ds.active_debris, ds.broken_props);
    ImGui::Text("  ToD %02d:%02d%s%s  Lum %.3f  XYZ %.0f, %.0f, %.0f", tod_h, tod_m,
                ds.has_tod ? " TOD" : "", ds.has_lut ? " LUT" : "", ds.adapted_luminance,
                ds.world_pos[0], ds.world_pos[1], ds.world_pos[2]);
    // 1-click quality preset switcher including Retail Pure (zero extra post-FX / zero VRS).
    const uint32_t cur_q = REXCVAR_GET(lavender_native_renderer_quality);
    static constexpr struct {
      uint32_t id;
      const char* label;
    } kPresets[] = {
        {4u, "Retail Pure"}, {0u, "Low"}, {1u, "Med"}, {2u, "High"}, {3u, "Ultra"},
    };
    ImGui::TextUnformatted("  Preset:");
    for (const auto& pr : kPresets) {
      ImGui::SameLine();
      const bool sel = (cur_q == pr.id);
      if (sel) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.56f, 0.34f, 1.0f));
      if (ImGui::SmallButton(pr.label)) {
        REXCVAR_SET(lavender_native_renderer_quality, pr.id);
      }
      if (sel) ImGui::PopStyleColor();
    }
  }

 private:
  std::mutex mutex_;
  std::mutex ctx_mutex_;
  std::mutex prime_mutex_;
  std::mutex fmv_mutex_;
  ShiftRenderContext* fmv_ctx_ = nullptr;
  decltype(&shift_fmv_open_file) fmv_open_file_ = nullptr;
  decltype(&shift_fmv_close) fmv_close_ = nullptr;
  decltype(&shift_fmv_update) fmv_update_ = nullptr;
  decltype(&shift_fmv_read_audio_stereo) fmv_read_audio_stereo_ = nullptr;
  decltype(&shift_fmv_record_frame) fmv_record_frame_ = nullptr;
  std::string pending_fmv_guest_path_;
  std::mutex debug_stats_mutex_;
  ShiftRenderDebugStats last_debug_stats_{};
  bool has_debug_stats_ = false;
  std::atomic<bool> has_debug_stats_atomic_{false};
  std::atomic<bool> debug_overlay_visible_{false};
  std::atomic<bool> poll_stats_once_{false};
  std::atomic<bool> reset_exposure_on_reentry_{false};
  std::atomic<uint32_t> dual_cap_state_{0u};
  std::atomic<uint64_t> dual_cap_target_seq_{0u};
  uint32_t dual_cap_warmup_left_ = 0u;
  std::mutex dual_cap_mutex_;
  std::condition_variable dual_cap_cv_;
  DualCaptureMeta dual_cap_meta_{};
  std::string dual_cap_prior_renderer_;
  std::atomic<uint64_t> debug_overlay_active_until_ns_{0};
  uint64_t last_debug_stats_poll_ns_ = 0;
  std::thread init_thread_;
  std::thread prime_thread_;
  std::atomic<bool> init_started_{false};
  std::atomic<bool> prime_running_{false};
  std::atomic<bool> reprime_needed_{false};
  std::atomic<bool> scene_primed_{false};
  std::atomic<bool> shutting_down_{false};
  std::atomic<bool> save_decrypted_{false};
  std::atomic<int32_t> pending_prewarm_car_id_{0};
  std::atomic<int32_t> prewarmed_car_id_{0};
  std::atomic<uint32_t> held_loading_renderer_{0u};
  std::atomic<uint64_t> held_loading_start_ns_{0ull};
  std::atomic<uint64_t> held_prime_start_ns_{0ull};
  uint32_t xenos_3d_frames_before_native_ = 0u;
  bool had_native_activation_yet_ = false;
  rex::system::IGraphicsSystem* graphics_system_ = nullptr;
  MountConfig mount_{};
  rex::system::NativeVulkanDeviceInfo dev_info_{};
  bool have_device_ = false;
  RenderApi api_{};
  ShiftRenderContext* ctx_ = nullptr;
  std::string active_world_name_;
  bool has_prev_focus_ = false;
  double prev_focus_x_ = 0.0;
  double prev_focus_z_ = 0.0;
  TargetSlot targets_[kTargetSlots]{};
  RecordPayload payloads_[kTargetSlots]{};
  uint32_t target_index_ = 0;

  SceneSnapshot ring_[kRingSize]{};
  std::atomic<uint32_t> ring_write_{0};
  SceneSnapshot last_valid_snap_{};
  bool has_last_valid_snap_ = false;
  std::atomic<uint64_t> exit_hold_until_seq_{0u};
  std::atomic<uint64_t> stage4_exit_hold_seq_{0u};
  uint32_t entry_stable_frames_ = 0u;
  uint32_t last_gate_sig_ = UINT32_MAX;
  std::atomic<float> last_adapted_lum_{0.5f};
  std::atomic<double> last_capture_ms_{0.0};
  std::atomic<uint64_t> last_depth_view_{0u};
  std::atomic<uint64_t> last_motion_view_{0u};
  std::atomic<uint32_t> last_depth_w_{0u};
  std::atomic<uint32_t> last_depth_h_{0u};
  uint32_t applied_msaa_ = 4u;
  uint32_t applied_shadow_size_ = 2048u;
  uint32_t applied_shadow_cascades_ = 2u;
  uint8_t applied_rt_ = 0u;
  uint8_t applied_quality_ = 4u;
  ShiftNativeGraphicsDesc applied_gfx_desc_{};
  bool has_applied_gfx_desc_ = false;
  std::unordered_map<uint64_t, LiveryMirrorEntry> last_liveries_by_id_;
  std::vector<uint8_t> livery_scratch_;
  std::unordered_map<uint64_t, DamageMirrorState> last_damage_by_id_;
  std::unordered_map<uint64_t, double> car_cg_height_;
  std::unordered_map<uint64_t, double> car_cg_fwd_;
  std::unordered_map<uint64_t, std::array<float, 4>> car_wheel_spin_;
  std::unordered_map<uint64_t, float> car_rotor_heat_;
  int8_t prev_player_gear_ = 0;
  float prev_player_throttle_ = 0.0f;
  float prev_player_boost_psi_ = 0.0f;
  float race_progress_hwm_ = 0.0f;
  uint64_t last_prompt_probe_seq_ = 0u;
  bool cached_prompt_active_ = false;
  ShiftDrivingHudState cached_prompt_hud_{};
  std::chrono::steady_clock::time_point last_host_anim_tp_{};
  float host_anim_time_s_ = 0.0f;
  bool has_host_anim_clock_ = false;
  float prev_wheel_pen_[4]{};
  double prev_eye_d_[3]{};
  uint32_t prev_camera_mode_ = 0u;
  bool prev_rewinding_ = false;
  bool prev_showroom_ = false;
  bool has_prev_eye_ = false;
  bool had_live_driving_frame_ = false;
  uint32_t stage4_stable_frames_ = 0u;
  bool has_clock_ = false;
  bool has_fmv_clock_ = false;
  std::chrono::steady_clock::time_point start_time_{};
  std::chrono::steady_clock::time_point last_time_{};
  std::chrono::steady_clock::time_point last_fmv_time_{};

  PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties_ = nullptr;
  PFN_vkCreateImage vkCreateImage_ = nullptr;
  PFN_vkDestroyImage vkDestroyImage_ = nullptr;
  PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements_ = nullptr;
  PFN_vkAllocateMemory vkAllocateMemory_ = nullptr;
  PFN_vkFreeMemory vkFreeMemory_ = nullptr;
  PFN_vkBindImageMemory vkBindImageMemory_ = nullptr;
  PFN_vkCreateImageView vkCreateImageView_ = nullptr;
  PFN_vkDestroyImageView vkDestroyImageView_ = nullptr;
  PFN_vkDeviceWaitIdle vkDeviceWaitIdle_ = nullptr;
};

BridgeState& State() {
  static BridgeState state;
  return state;
}

#endif  // LAVENDER_SHIFT_HAS_FORZATECH_RENDER

}  // namespace

void Install(rex::system::IGraphicsSystem* graphics_system, const MountConfig& mount) {
  lavender_shift::diagnostics::InstallFrameProfiler();
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().Install(graphics_system, mount);
  rex::ui::RegisterDebugOverlaySection("shift_engine", [] { State().DrawDebugOverlaySection(); });
#else
  (void)graphics_system;
  (void)mount;
#endif
}

void Uninstall(rex::system::IGraphicsSystem* graphics_system) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  rex::ui::UnregisterDebugOverlaySection("shift_engine");
  State().Uninstall(graphics_system);
#else
  (void)graphics_system;
#endif
  lavender_shift::diagnostics::UninstallFrameProfiler();
}

void ObserveVdSwap(uint64_t source_frame_seq) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().ObserveVdSwap(source_frame_seq);
#else
  (void)source_frame_seq;
#endif
}

bool ShouldBypassGuest3dDisplayLists() {
  if (REXCVAR_GET(lavender_native_renderer_compare) == 5u) return false;
  return g_bypass_active.load(std::memory_order_acquire) &&
         REXCVAR_GET(lavender_native_renderer_bypass_stage) >= 2u;
}

bool ShouldBypassGuestDirect3dDraws() {
  if (REXCVAR_GET(lavender_native_renderer_compare) == 5u) return false;
  return g_bypass_active.load(std::memory_order_acquire) &&
         REXCVAR_GET(lavender_native_renderer_bypass_stage) >= 3u;
}

void SetViewportAspectScale(float scale) {
  g_aspect_scale.store(std::clamp(scale, 0.5f, 4.0f), std::memory_order_relaxed);
}

void SetNarrowView(bool narrow) { g_narrow_view.store(narrow, std::memory_order_relaxed); }

void SetGameViewActive(bool active) {
  g_game_view_active.store(active, std::memory_order_relaxed);
}

void SetMapViewActive(bool active) { g_map_view_active.store(active, std::memory_order_relaxed); }

void SetPauseMenuOpen(bool open) { g_pause_menu_open.store(open, std::memory_order_relaxed); }

void ObserveMovieOpened(std::string_view guest_path, bool skip_requested) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().ObserveMovieOpened(guest_path, skip_requested);
#else
  (void)guest_path;
  (void)skip_requested;
#endif
}

bool IsNativeFmvActive() { return g_native_fmv_active.load(std::memory_order_acquire); }

bool ConsumeNativeFmvFinished() {
  if (!g_native_fmv_finished.exchange(false, std::memory_order_acq_rel)) return false;
  CloseNativeFmv();
  return true;
}

void CloseNativeFmv() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().CloseNativeFmv();
#endif
}

bool IsDllLoaded() { return g_renderer_ready.load(std::memory_order_acquire); }

bool IsNativeActive() { return g_bypass_active.load(std::memory_order_acquire); }

bool IsNativeFullBypassActive() { return g_full_bypass_active.load(std::memory_order_acquire); }

bool BeginDualCapture(std::string* reason_out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().BeginDualCapture(reason_out);
#else
  if (reason_out) *reason_out = "Native ForzaTech renderer not built";
  return false;
#endif
}

bool WaitForDualCaptureReady(DualCaptureMeta& out_meta, uint32_t timeout_ms) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().WaitForDualCaptureReady(out_meta, timeout_ms);
#else
  (void)out_meta;
  (void)timeout_ms;
  return false;
#endif
}

void EndDualCapture() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().EndDualCapture();
#endif
}

bool IsDualCaptureActive() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().IsDualCaptureActive();
#else
  return false;
#endif
}

void GetNativeRenderUiSnapshot(NativeRenderUiSnapshot& out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().GetUiSnapshot(out);
  const uint32_t rw = g_native_live_render_w.load(std::memory_order_relaxed);
  const uint32_t rh = g_native_live_render_h.load(std::memory_order_relaxed);
  const uint32_t ow = g_native_live_output_w.load(std::memory_order_relaxed);
  const uint32_t oh = g_native_live_output_h.load(std::memory_order_relaxed);
  if (rw > 0u && rh > 0u) {
    out.render_w = rw;
    out.render_h = rh;
  }
  if (ow > 0u && oh > 0u) {
    out.output_w = ow;
    out.output_h = oh;
  }
#else
  out = {};
#endif
}

void NotifyDebugOverlayVisible(bool visible) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().SetDebugOverlayVisible(visible);
#else
  (void)visible;
#endif
}

void NotifySaveDecrypted() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().NotifySaveDecrypted();
#endif
}

void PrewarmPlayerCar(int32_t car_id, const char* media_name, uint64_t stable_id) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().PrewarmPlayerCar(car_id, media_name, stable_id);
#else
  (void)car_id;
  (void)media_name;
  (void)stable_id;
#endif
}

bool ShouldHoldLoadingScreenForPriming() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().ShouldHoldLoadingScreenForPriming();
#else
  return false;
#endif
}

void RegisterLoadingScreenDeadline(uint32_t renderer_guest_addr) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().RegisterLoadingScreenDeadline(renderer_guest_addr);
#else
  (void)renderer_guest_addr;
#endif
}

void TriggerCollisionVfx(const double pos[3], const float normal[3], const float vel[3],
                         float rel_speed_mps, bool should_spark, bool glass_shatter) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().TriggerCollisionVfx(pos, normal, vel, rel_speed_mps, should_spark, glass_shatter);
#else
  (void)pos;
  (void)normal;
  (void)vel;
  (void)rel_speed_mps;
  (void)should_spark;
  (void)glass_shatter;
#endif
}

void PublishGuestRaceStats(const GuestRaceStatsSnapshot& stats) {
  std::lock_guard<std::mutex> lock(g_race_stats_mutex);
  g_race_stats_snapshot = stats;
}

void PublishGuestProfileSettings(const GuestProfileHudSettings& settings) {
  std::lock_guard<std::mutex> lock(g_race_stats_mutex);
  g_profile_hud_settings = settings;
}

namespace {

bool ShouldSkipDeviceDrawState(uint32_t device, const uint8_t* base) {
  if (!device || !base) return false;
  // Never skip while recording into a parent command buffer (bit 7) or during
  // an active occlusion query (bit 0).
  const uint8_t record_flags = base[device + 11068u];
  if ((record_flags & 0x81u) != 0u) return false;
  if (g_full_bypass_active.load(std::memory_order_acquire)) return true;
  auto load32 = [&](uint32_t off) -> uint32_t {
    uint32_t be = 0;
    std::memcpy(&be, base + device + off, sizeof(be));
    return rex::byte_swap(be);
  };
  // RB_MODECONTROL shadow (0x2208 -> device + 10580): only kColorDepth (4) or
  // depth-only stencil masks (kDepthOnly == 5 with stencil_enable) can draw HUD or UI4 RTTs.
  const uint32_t edram_mode = load32(10580u) & 0x7u;
  const uint32_t depth_ctrl = load32(10548u);
  const bool stencil_enable = (depth_ctrl & 0x1u) != 0u;
  const bool allow_mode = (edram_mode == 4u) || (edram_mode == 5u && stencil_enable);
  if (!allow_mode) return true;
  // RB_COLOR_INFO[0] shadow (0x2001 -> device + 10372).
  const uint32_t fmt = (load32(10372u) >> 16) & 0xFu;
  if (fmt == 10u) return false;  // Main HUD overlay (k_2_10_10_10_AS_10_10_10_10).
  if (fmt == 0u || fmt == 1u) {
    // Preserve UI4 custom renderer RTTs (circular minimap & badges) with color,
    // stencil, or depth writes enabled.
    const uint32_t rt0_mask = load32(10460u) & 0xFu;
    const bool stencil_or_zwrite = (depth_ctrl & 0x5u) != 0u;
    if (rt0_mask != 0u || stencil_or_zwrite) return false;
  }
  return true;
}

bool ShouldSkipRunCommandBuffer(uint32_t device, uint32_t cmdbuf, const uint8_t* base) {
  if (!ShouldBypassGuest3dDisplayLists() || !device || !cmdbuf || !base) return false;
  // Never skip asynchronous command-buffer calls (resource type 10).
  uint32_t cb_flags_be = 0;
  std::memcpy(&cb_flags_be, base + cmdbuf, sizeof(cb_flags_be));
  if ((rex::byte_swap(cb_flags_be) & 0xFu) == 10u) return false;
  if (!ShouldSkipDeviceDrawState(device, base)) return false;
  g_bypassed_cmdbufs.fetch_add(1u, std::memory_order_relaxed);
  return true;
}

}  // namespace

bool ShouldSkipDirect3dDraw(uint32_t device, const uint8_t* base) {
  if (!ShouldBypassGuestDirect3dDraws()) return false;
  return ShouldSkipDeviceDrawState(device, base);
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge

// Stage 2 PM4 bypass: strong override of FH2 TU v2 D3DDevice_RunCommandBuffer
// (0x824268E8) that elides non-HUD 3D display-list execution on the CPU when
// the native ForzaTech renderer owns the 3D scene.
extern "C" REX_FUNC(__imp__sub_824268E8);
extern "C" REX_FUNC(sub_824268E8) {
  if (lavender_shift::native_renderer::forzatech_bridge::ShouldSkipRunCommandBuffer(
          ctx.r3.u32, ctx.r4.u32, base)) {
    return;
  }
  __imp__sub_824268E8(ctx, base);
}

// Stage 3 direct D3D draw elision for verified FH2 TU v2 XDK D3D9 draw
// emitters (DrawIndexedVertices, DrawVertices). Note: 0x8241DB40
// (BeginVertices), 0x82418A70 (BeginIndexedVertices), and 0x82464680
// (SetDepthStencilSurface) mutate/return guest buffers/device state and
// must never be bypassed.
#define LAVENDER_BYPASS_DIRECT_DRAW(ADDR)                                                     \
  extern "C" REX_FUNC(__imp__sub_##ADDR);                                                     \
  extern "C" REX_FUNC(sub_##ADDR) {                                                           \
    if (lavender_shift::native_renderer::forzatech_bridge::ShouldSkipDirect3dDraw(ctx.r3.u32, \
                                                                                  base)) {    \
      return;                                                                                 \
    }                                                                                         \
    __imp__sub_##ADDR(ctx, base);                                                             \
  }
LAVENDER_BYPASS_DIRECT_DRAW(82426268)
LAVENDER_BYPASS_DIRECT_DRAW(82425E50)
#undef LAVENDER_BYPASS_DIRECT_DRAW
