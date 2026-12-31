#include "native_renderer/forzatech_bridge/forzatech_bridge.h"

#include "native_renderer/forzatech_bridge/async_livery_worker.h"
#include "native_renderer/forzatech_bridge/bridge_probe_throttle.h"
#include "native_renderer/forzatech_bridge/bridge_view_policy.h"
#include "native_renderer/forzatech_bridge/coherent_pose_snapshot.h"
#include "native_renderer/forzatech_bridge/fh2_world_markers.h"
#include "native_renderer/forzatech_bridge/nextgen_graphics_policy.h"
#include "native_renderer/forzatech_bridge/parity_bundle_writer.h"
#include "native_renderer/forzatech_bridge/presentation_showroom.h"
#include "native_renderer/forzatech_bridge/readable_page_cache.h"
#include "native_renderer/forzatech_bridge/ui4_stream_latch.h"

#include "audio_mix.h"
#include "diagnostics.h"
#include "diagnostics/cpu_profiler.h"
#include "diagnostics/frame_profiler.h"
#include "fh2_render_test.h"
#include "guest_native/guest_native.h"
#include "native_audio/fh2_audio_l7.h"
#include "native_audio/forzatech_audio_bridge.h"
#include "render_settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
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
static_assert(SHIFT_FORZATECH_RENDER_ABI_VERSION >= 30u,
              "lavender-shift native render bridge requires ForzaTech Render ABI v30+");
#include "native_audio/fh2_audio_l7.h"
#include "native_renderer/forzatech_bridge/fh2_auth_lighting.h"
#include "native_renderer/forzatech_bridge/fh2_car_l4.h"
#include "native_renderer/forzatech_bridge/fh2_hud_l6.h"
#include "native_renderer/forzatech_bridge/fh2_l8_promotion.h"
#include "native_renderer/forzatech_bridge/fh2_vfx_l5.h"
#include "native_renderer/forzatech_bridge/fh2_world_oids.h"
#include "native_renderer/ui4_bridge/ui4_passive_hooks.h"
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
    lavender_native_renderer, "native", "Graphics",
    "3D world/car renderer backend: 'native' (default Shift Engine Vulkan 1.3 ForzaTech "
    "renderer on the borrowed VkDevice) or 'xenos' (Xenos PM4 executor for bisecting)")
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
    "Native ForzaTech renderer quality preset (0=Low, 1=Medium, 2=High, 3=Ultra, 4=Retail Pure, "
    "5=Custom, 6=Next-Gen, 7=Retail Next-Gen)")
    .range(0, 7)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_renderer_rt, 0, "Graphics",
                      "Native ForzaTech hardware ray tracing (0=Off, 1=Hybrid, 2=PathTrace)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(
    lavender_native_renderer_bypass_stage, 4, "Graphics",
    "Native ForzaTech guest PM4 bypass stage (1=GPU skip only, 2=+RunCommandBuffer skip, "
    "3=+direct D3D draw elision with Xenos Transmittance-Alpha HUD, "
    "4=+native 1:1 UI4 HUD/minimap zero-Xenos driving bypass [default])")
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
REXCVAR_DEFINE_UINT32(
    lavender_native_ssao, 0, "Graphics",
    "Native ForzaTech GTAO/SSAO quality (0=Off, 1=Low, 2=Medium, 3=High, 4=Ultra, 5=VB-GTAO)")
    .range(0, 5)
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
#if defined(__ANDROID__)
constexpr uint32_t kDefaultNativeVelocityBlur = 0u;
#else
constexpr uint32_t kDefaultNativeVelocityBlur = 3u;
#endif
REXCVAR_DEFINE_UINT32(lavender_native_velocity_blur, kDefaultNativeVelocityBlur, "Graphics",
                      "Native ForzaTech motion blur (0=Off, 1=SOTA Low, 2=SOTA High, 3=Retail)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_vrs, false, "Graphics",
                    "Native ForzaTech variable rate shading (2x2 peripheral VRS)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_tonemapper, 0, "Graphics",
                      "Native ForzaTech tonemapper (0=Hable, 1=AgX, 2=GTFilmic, 3=PbrNeutral)")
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
REXCVAR_DEFINE_UINT32(lavender_native_weather, 0, "Graphics",
                      "Native ForzaTech dynamic weather (0=Off/Retail, 1=WetnessOnly, 2=DynamicPuddles, 3=Full)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_weather_preset, 1, "Graphics",
                      "Native ForzaTech weather preset (0=Dry, 1=Dynamic, 2=Overcast, 3=Rain, 4=Storm)")
    .range(0, 4)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(lavender_native_wetness_override, -1.0, "Graphics",
                      "Native ForzaTech manual wetness override (<0=weather-driven, 0..1=pinned)")
    .range(-1.0, 1.0)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_atmosphere, 0, "Graphics",
                      "Native ForzaTech atmosphere sky (0=Retail, 1=RayleighMie, 2=Full)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_cloud_shadows, 0, "Graphics",
                      "Native ForzaTech projected cloud shadows (0=Off, 1=SingleLayer, 2=DualLayer)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_pbr_ibl, 0, "Graphics",
                      "Native ForzaTech PBR/IBL tier (0=Retail, 1=ShadowClampFresnel, 2=Full)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_foliage, 0, "Graphics",
                      "Native ForzaTech foliage tier (0=Retail, 1=BacklitSSS, 2=SSS+Wind)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_hdr_aa, 0, "Graphics",
                      "Native ForzaTech HDR AA resolve (0=LinearMSAA, 1=TonemapMSAA, 2=TAA, 3=UpscalerNativeAA)")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_bloom_grading, 0, "Graphics",
                      "Native ForzaTech bloom & grading (0=Retail, 1=DualBandHueCap, 2=Full)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_headlight_shadows, 0, "Graphics",
                      "Native ForzaTech headlight spot shadows (0=Off, 1=PlayerOnly, 2=PlayerAndNearest)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_water, 0, "Graphics",
                      "Native ForzaTech water shading (0=Retail, 1=Enhanced 4-octave)")
    .range(0, 1)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_native_hd_cliffs, 0, "Graphics",
                      "Native ForzaTech HD cliffs & hillsides (0=Retail, 1=XB1 2K rock + extended normals)")
    .range(0, 1)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(
    lavender_native_xb1_sky_luts, true, "Graphics",
    "XB1 HD Asset Pack Tier 1: TimeOfDay/WeatherManager curves, 16^3 LUTs, 4K clouds, moons, lens")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(
    lavender_native_xb1_car_pbr_vfx, true, "Graphics",
    "XB1 HD Asset Pack Tiers 2/3A/3C: car PBR, glass/water cubemap, per-car HD textures, Particles")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(
    lavender_native_xb1_world_textures, true, "Graphics",
    "XB1 HD Asset Pack Tier 3B: PGZP 1K-2K BC7/BC5 world textures")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(
    lavender_native_xb1_car_models, true, "Graphics",
    "XB1 HD Asset Pack Tier 4: high-poly .modelbin/.materialbin car geometry")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(
    lavender_native_xb1_audio, true, "Graphics",
    "XB1 HD Asset Pack Audio: FSB5 XMA2 weather, tire roll/skid, and quad ambience")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(
    lavender_xb1_assets_root, "", "Graphics",
    "Optional mounted FH2 Xbox One assets root (sets SHIFT_XB1_ASSETS_ROOT at boot)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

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
std::atomic<bool> g_boot_zero_xenos_primed{false};
std::atomic<bool> g_pure_driving_active{false};
std::atomic<bool> g_host_ui_suppress_guest_ui4{false};
std::atomic<bool> g_host_ui_live_preview{false};
std::atomic<bool> g_renderer_ready{false};
std::atomic<bool> g_phase1_ready{false};
#ifdef SHIFT_VK_FEAT_DEFER_3D_INIT
constexpr uint32_t kShiftVkFeatDefer3dInit = SHIFT_VK_FEAT_DEFER_3D_INIT;
#else
constexpr uint32_t kShiftVkFeatDefer3dInit = (1u << 7);
#endif
std::atomic<bool> g_native_fmv_active{false};
std::atomic<bool> g_native_fmv_finished{false};
std::atomic<bool> g_guest_movie_poll_seen{false};
std::atomic<uint64_t> g_last_guest_movie_poll_ns{0u};
std::atomic<uint64_t> g_bypassed_cmdbufs{0};
std::mutex g_race_stats_mutex;
GuestRaceStatsSnapshot g_race_stats_snapshot{};
GuestProfileHudSettings g_profile_hud_settings{};
thread_local ReadablePageCache g_tl_page_cache;
CoherentPoseRing<> g_coherent_pose_ring;
std::atomic<uint64_t> g_coherent_sim_step_seq{0u};
std::atomic<uint64_t> g_observed_world_pass9_count{0u};
std::atomic<uint32_t> g_observed_particle_mgr{0u};
std::atomic<uint64_t> g_livery_bake_generation{0u};

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
Fh2AuthLightingStore g_auth_lighting_store;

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
  decltype(&shift_render_get_title_caps) get_title_caps = nullptr;
  decltype(&shift_render_set_car_livery_rgba) set_car_livery_rgba = nullptr;
  decltype(&shift_render_set_car_livery_blocks) set_car_livery_blocks = nullptr;
  decltype(&shift_render_compose_car_livery) compose_car_livery = nullptr;
  decltype(&shift_render_clear_car_livery) clear_car_livery = nullptr;
  decltype(&shift_render_set_car_digital_gauge_rgba) set_car_digital_gauge_rgba = nullptr;
  decltype(&shift_render_set_car_digital_gauge_blocks) set_car_digital_gauge_blocks = nullptr;
  decltype(&shift_render_clear_car_digital_gauge) clear_car_digital_gauge = nullptr;
  decltype(&shift_render_set_car_damage) set_car_damage = nullptr;
  decltype(&shift_render_set_car_damage_ex) set_car_damage_ex = nullptr;
  decltype(&shift_render_trigger_collision_vfx) trigger_collision_vfx = nullptr;
  decltype(&shift_render_trigger_collision_vfx_ex) trigger_collision_vfx_ex = nullptr;
  decltype(&shift_render_trigger_world_vfx) trigger_world_vfx = nullptr;
  decltype(&shift_render_record_frame) record_frame = nullptr;
  decltype(&shift_render_record_hud_overlay) record_hud_overlay = nullptr;
  decltype(&shift_render_submit_ui4_stream) submit_ui4_stream = nullptr;
  decltype(&shift_render_car_thumbnail_rgba) car_thumbnail_rgba = nullptr;
  decltype(&shift_render_set_quality) set_quality = nullptr;
  decltype(&shift_render_set_graphics) set_graphics = nullptr;
  decltype(&shift_render_trim_caches) trim_caches = nullptr;
  decltype(&shift_render_get_debug_stats) get_debug_stats = nullptr;
  decltype(&shift_render_get_parity_summary) get_parity_summary = nullptr;
  decltype(&shift_render_dump_frame_manifest) dump_frame_manifest = nullptr;
  decltype(&shift_render_set_session_recording) set_session_recording = nullptr;
  decltype(&shift_render_drain_missing_events) drain_missing_events = nullptr;
  decltype(&shift_fmv_open_file) fmv_open_file = nullptr;
  decltype(&shift_fmv_open_vfs) fmv_open_vfs = nullptr;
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
#if !defined(_WIN32)
        if (const char* err = dlerror()) {
          REXLOG_WARN("ForzaTech native renderer dlopen({}) failed: {}", path.string(), err);
        }
#endif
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
    get_title_caps =
        reinterpret_cast<decltype(get_title_caps)>(sym("shift_render_get_title_caps"));
    set_car_livery_rgba =
        reinterpret_cast<decltype(set_car_livery_rgba)>(sym("shift_render_set_car_livery_rgba"));
    set_car_livery_blocks = reinterpret_cast<decltype(set_car_livery_blocks)>(
        sym("shift_render_set_car_livery_blocks"));
    compose_car_livery =
        reinterpret_cast<decltype(compose_car_livery)>(sym("shift_render_compose_car_livery"));
    clear_car_livery =
        reinterpret_cast<decltype(clear_car_livery)>(sym("shift_render_clear_car_livery"));
    set_car_digital_gauge_rgba = reinterpret_cast<decltype(set_car_digital_gauge_rgba)>(
        sym("shift_render_set_car_digital_gauge_rgba"));
    set_car_digital_gauge_blocks = reinterpret_cast<decltype(set_car_digital_gauge_blocks)>(
        sym("shift_render_set_car_digital_gauge_blocks"));
    clear_car_digital_gauge = reinterpret_cast<decltype(clear_car_digital_gauge)>(
        sym("shift_render_clear_car_digital_gauge"));
    set_car_damage =
        reinterpret_cast<decltype(set_car_damage)>(sym("shift_render_set_car_damage"));
    set_car_damage_ex =
        reinterpret_cast<decltype(set_car_damage_ex)>(sym("shift_render_set_car_damage_ex"));
    trigger_collision_vfx = reinterpret_cast<decltype(trigger_collision_vfx)>(
        sym("shift_render_trigger_collision_vfx"));
    trigger_collision_vfx_ex = reinterpret_cast<decltype(trigger_collision_vfx_ex)>(
        sym("shift_render_trigger_collision_vfx_ex"));
    trigger_world_vfx =
        reinterpret_cast<decltype(trigger_world_vfx)>(sym("shift_render_trigger_world_vfx"));
    record_frame = reinterpret_cast<decltype(record_frame)>(sym("shift_render_record_frame"));
    record_hud_overlay =
        reinterpret_cast<decltype(record_hud_overlay)>(sym("shift_render_record_hud_overlay"));
    submit_ui4_stream =
        reinterpret_cast<decltype(submit_ui4_stream)>(sym("shift_render_submit_ui4_stream"));
    car_thumbnail_rgba =
        reinterpret_cast<decltype(car_thumbnail_rgba)>(sym("shift_render_car_thumbnail_rgba"));
    set_quality = reinterpret_cast<decltype(set_quality)>(sym("shift_render_set_quality"));
    set_graphics = reinterpret_cast<decltype(set_graphics)>(sym("shift_render_set_graphics"));
    trim_caches = reinterpret_cast<decltype(trim_caches)>(sym("shift_render_trim_caches"));
    get_debug_stats =
        reinterpret_cast<decltype(get_debug_stats)>(sym("shift_render_get_debug_stats"));
    get_parity_summary =
        reinterpret_cast<decltype(get_parity_summary)>(sym("shift_render_get_parity_summary"));
    dump_frame_manifest =
        reinterpret_cast<decltype(dump_frame_manifest)>(sym("shift_render_dump_frame_manifest"));
    set_session_recording = reinterpret_cast<decltype(set_session_recording)>(
        sym("shift_render_set_session_recording"));
    drain_missing_events =
        reinterpret_cast<decltype(drain_missing_events)>(sym("shift_render_drain_missing_events"));
    fmv_open_file = reinterpret_cast<decltype(fmv_open_file)>(sym("shift_fmv_open_file"));
    fmv_open_vfs = reinterpret_cast<decltype(fmv_open_vfs)>(sym("shift_fmv_open_vfs"));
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
    get_title_caps = nullptr;
    set_car_digital_gauge_rgba = nullptr;
    set_car_digital_gauge_blocks = nullptr;
    clear_car_digital_gauge = nullptr;
    set_car_damage_ex = nullptr;
    trigger_collision_vfx_ex = nullptr;
    trigger_world_vfx = nullptr;
    record_frame = nullptr;
    record_hud_overlay = nullptr;
    submit_ui4_stream = nullptr;
    car_thumbnail_rgba = nullptr;
    get_parity_summary = nullptr;
    dump_frame_manifest = nullptr;
    set_session_recording = nullptr;
    drain_missing_events = nullptr;
    fmv_open_vfs = nullptr;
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
  uint64_t generation = 0;
  int32_t car_id = 0;
  uint32_t track_id = 0;
  bool has_baked = false;
  uint32_t base_addr = 0;
  uint32_t data_format = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pitch_px = 0;
  uint32_t endian = 0;
  bool tiled = false;
  uint64_t content_hash = 0;
};

struct DamageMirrorState {
  uint64_t stable_id = 0;
  int32_t car_id = 0;
  float body_dirt = 0.0f;
  float tyre_dirt = 0.0f;
  float overall_damage = 0.0f;
  uint32_t detached_mask = 0;
  uint32_t detach_pending_mask = 0;
  uint32_t glass_broken_mask = 0;
  float glass_damage[5]{};
  uint32_t voxel_guest_addr = 0;
  uint64_t voxel_hash = 0;
  float bbox_min[3]{};
  float bbox_max[3]{};
  bool has_voxel_grid = false;
  bool valid = false;
};

struct SceneSnapshot {
  static constexpr uint32_t kMaxCars = 32;
  static constexpr uint32_t kMaxBlips = 64;
  static constexpr uint32_t kMaxGpsRoute = 512;
  static constexpr uint32_t kMaxCheckpoints = 8;
  static constexpr uint32_t kMaxDrivingLine = 128;
  static constexpr uint32_t kMaxAnimatedObjects = 1024;
  static constexpr uint32_t kMaxAnimBones = 16384;
  static constexpr uint32_t kMaxCrowdSpectators = 4096;
  static constexpr uint32_t kMaxSkidQuads = 4000;
  static constexpr uint32_t kMaxParticleEmitters = Fh2VfxL5Layout::kMaxParticleEmitters;
  static constexpr uint32_t kMaxParticles = Fh2VfxL5Layout::kMaxParticles;
  static constexpr uint32_t kMaxSmashables = 96;
  static constexpr uint32_t kMaxHiddenWorldOids = 4096;
  uint64_t seq = 0;
  uint32_t frame_flags = 0;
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
  double cam_fwd_d[3]{0.0, 0.0, 1.0};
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
  uint32_t raceline_total_nodes = 0;
  ShiftDrivingLineVertex driving_line[kMaxDrivingLine]{};
  uint32_t animated_object_count = 0;
  std::shared_ptr<const std::vector<ShiftAnimatedObjectState>> animated_objects_ptr;
  uint32_t anim_bone_count = 0;
  std::shared_ptr<const std::vector<ShiftAnimBone32>> anim_bones_ptr;
  uint32_t crowd_spectator_count = 0;
  uint64_t crowd_layout_hash = 0;
  std::shared_ptr<const std::vector<ShiftCrowdSpectatorState>> crowd_spectators_ptr;
  uint32_t skid_quad_count = 0;
  uint64_t skid_layout_hash = 0;
  std::shared_ptr<const std::vector<ShiftSkidQuadState>> skid_quads_ptr;
  uint32_t particle_emitter_count = 0;
  std::vector<ShiftParticleEmitterState> particle_emitters;
  uint32_t particle_count = 0;
  uint64_t particle_layout_hash = 0;
  std::vector<ShiftParticleState> particles;
  uint32_t smashable_body_count = 0;
  ShiftSmashableBodyState smashable_bodies[kMaxSmashables]{};
  bool guest_smashables_authoritative = false;
  uint32_t hidden_world_oid_count = 0;
  uint64_t hidden_world_oids_hash = 0;
  uint32_t hidden_world_oids[kMaxHiddenWorldOids]{};
  uint32_t pvs_oid_total = 0;
  uint32_t pvs_visible_count = 0;
  uint32_t pvs_route_tag_count = 0;
  ShiftDrivingHudState hud{};
  ShiftHorizonHudExt horizon_hud_ext{};
  ShiftMinimapBlip hud_blips[kMaxBlips]{};
  ShiftHudLeaderboardRow hud_leaderboard[kMaxCars]{};
  uint32_t hud_gps_route_count = 0;
  ShiftHudRoutePoint hud_gps_route[kMaxGpsRoute]{};
  std::shared_ptr<const std::vector<Fh2WorldMarker>> world_markers_ptr;
  ShiftAuthLightingState auth_lighting{};
  float auth_c216[4]{};
  float auth_c222[4]{};
  float auth_c223[4]{};
  float auth_c247[4]{};
  bool has_auth_constant_bank = false;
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
  if (!mem) return false;
  return g_tl_page_cache.CheckReadable(addr, size, [mem](uint32_t low, uint32_t high) {
    auto* heap = mem->LookupHeap(low);
    return heap && heap->QueryRangeAccess(low, high) != rex::memory::PageAccess::kNoAccess;
  });
}

uint32_t ReadBeU32(rex::memory::Memory* mem, uint32_t addr) {
  return rex::byte_swap(*mem->TranslateVirtual<uint32_t*>(addr));
}

uint16_t ReadBeU16(rex::memory::Memory* mem, uint32_t addr) {
  return rex::byte_swap(*mem->TranslateVirtual<uint16_t*>(addr));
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
  uint16_t units[96]{};
  const size_t max_chars = std::min<size_t>(sizeof(units) / sizeof(units[0]), 96u);
  size_t count = 0u;
  for (; count < max_chars; ++count) {
    const uint32_t a = waddr + uint32_t(count * 2u);
    if (!GuestReadable(mem, a, 2u)) break;
    uint16_t ch = 0u;
    std::memcpy(&ch, mem->TranslateVirtual<const uint8_t*>(a), 2u);
    ch = rex::byte_swap(ch);
    if (ch == 0u) break;
    units[count] = ch;
  }
  return SanitizeFh2WideStringToAscii(units, count, out, out_size);
}

bool ReadGuestStringHandle(rex::memory::Memory* mem, uint32_t handle, char* out, size_t out_size) {
  if (!handle || !out || out_size < 2u || !GuestReadable(mem, handle, 16u)) return false;
  out[0] = '\0';
  const uint32_t vt = ReadBeU32(mem, handle);
  if (vt == Fh2HudL6Layout::kVtLocString) {
    // Verified TU2 CLocString (0x8223EED8; sub_82E35290 -> sub_82E34E90 -> sub_82E310E8):
    // +4 u8 table_index, +8 u32 string_id, resolved via g_string_table_mgr (0x835DB86C).
    const uint8_t table_idx = ReadU8(mem, handle + Fh2HudL6Layout::kLocStringTableIdxOfs);
    const uint32_t string_id = ReadBeU32(mem, handle + Fh2HudL6Layout::kLocStringIdOfs);
    const uint32_t wptr = ResolveFh2LocStringWcharPtr(
        table_idx, string_id,
        [mem](uint32_t addr, uint32_t& val) -> bool {
          if (!addr || !GuestReadable(mem, addr, 4u)) return false;
          uint32_t raw = 0u;
          std::memcpy(&raw, mem->TranslateVirtual<const uint8_t*>(addr), 4u);
          val = rex::byte_swap(raw);
          return true;
        },
        [mem](uint32_t addr, uint16_t& val) -> bool {
          if (!addr || !GuestReadable(mem, addr, 2u)) return false;
          uint16_t raw = 0u;
          std::memcpy(&raw, mem->TranslateVirtual<const uint8_t*>(addr), 2u);
          val = rex::byte_swap(raw);
          return true;
        });
    return wptr != 0u && ReadGuestUtf16ToAscii(mem, wptr, out, out_size);
  }
  if (vt == Fh2HudL6Layout::kVtNumUnitString) {
    // Verified TU2 CNumUnitString (0x8223F044; sub_82E386A8): formatted embedded IDisplayString at
    // +40 when dirty byte +38 == 0.
    if (!GuestReadable(mem, handle, 56u)) return false;
    if (ReadU8(mem, handle + Fh2HudL6Layout::kNumUnitStringDirtyOfs) != 0u) return false;
    const uint32_t inner = handle + Fh2HudL6Layout::kNumUnitStringInnerOfs;
    const uint32_t inner_vt = ReadBeU32(mem, inner);
    if (inner_vt == Fh2HudL6Layout::kVtUserString ||
        inner_vt == Fh2HudL6Layout::kVtUserStringBuffer ||
        inner_vt == Fh2HudL6Layout::kVtTempBufferDisplayString) {
      const uint32_t wptr = ReadGuestPtr(mem, inner + 4u, 4u);
      return wptr != 0u && ReadGuestUtf16ToAscii(mem, wptr, out, out_size);
    }
    return false;
  }
  // Verified TU2 direct-buffer IDisplayString classes (CUserString 0x82001474,
  // CUserStringBuffer 0x82020578, CTempBufferDisplayString 0x8223EF08 -> sub_8289AC98):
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
  // Verified FH2 TU2 standings path (sub_82784628):
  //   CRaceStatRecord + 40 = driver display-name StringHandle
  //   CRaceStatRecord + 44 = car ModelShort StringHandle (copied from CCar + 12476).
  if (rec_addr) {
    for (uint32_t off : {40u, 44u}) {
      const uint32_t h = ReadGuestPtr(mem, rec_addr + off, 16u);
      if (h && ReadGuestStringHandle(mem, h, out, out_size)) return true;
    }
  }
  // Verified FH2 TU2 live CCar path: CCar + 12472 is NOT a driver name handle.
  // CCar + 11724 = CDriver* (driver->vt[+32]() returns driver StringHandle);
  // CCar + 12476 = ModelShort StringHandle fallback.
  if (car_addr) {
    const uint32_t h = ReadGuestPtr(mem, car_addr + 12476u, 16u);
    if (h && ReadGuestStringHandle(mem, h, out, out_size)) return true;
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

struct Fh2HudInterfaceProbeResult {
  bool component_valid = false;
  bool has_radio_status = false;
  bool has_feat_chain = false;
  bool has_activation_prompt = false;
  bool has_combined_notification = false;
  int32_t radio_station_id = -1;
  char radio_track[64]{};
  char radio_artist[64]{};
};

// Probe FH2 TU2 CHudInterfaceComponent (index global 0x834467B4 -> +0/+4 CHudStatus* vector)
// using verified RTTI vtables (zero substring guessing, zero FH1 fallback strings).
Fh2HudInterfaceProbeResult ProbeFh2HudInterfaceStatuses(rex::memory::Memory* mem,
                                                        ShiftDrivingHudState& hud,
                                                        ShiftHorizonHudExt& ext,
                                                        uint32_t& last_notify_ptr,
                                                        uint32_t& notify_seq,
                                                        float& notify_age_s,
                                                        float dt_sec) {
  Fh2HudInterfaceProbeResult res{};
  hud.prompt_icon_id = 0xFFu;
  hud.prompt_has_ring = 0u;
  hud.prompt_locked = 0u;
  hud.prompt_ring_rgba = 0u;
  hud.prompt_raw_icon_type = 0u;
  hud.countdown_digit = 0u;
  hud.autosave_active = 0u;
  hud.speed_trap_active = 0u;
  hud.instruction_active = 0u;
  hud.notify_active = 0u;
  const uint32_t comp =
      ResolveGameComponent(mem, Fh2HudL6Layout::kHudInterfaceIdxGlobal, 8u);
  if (!comp) return res;
  res.component_valid = true;
  const uint32_t beg = ReadBeU32(mem, comp + Fh2HudL6Layout::kHudIfaceBeginOfs);
  const uint32_t end = ReadBeU32(mem, comp + Fh2HudL6Layout::kHudIfaceEndOfs);
  if (end <= beg || ((end - beg) & 3u) != 0u || (end - beg) > 256u ||
      !GuestReadable(mem, beg, end - beg)) {
    return res;
  }
  const uint32_t n = (end - beg) / 4u;
  float best_feat_age = 1e9f;
  bool saw_notify = false;
  bool prompt_from_shown = false;
  for (uint32_t i = 0u; i < n; ++i) {
    // Read 16 B first to inspect vtable, then enforce exact verified TU2 per-status struct size
    // (36 B for CHudStatusActivationPrompt / CHudStatusRadio, NOT 68 B over-read!).
    const uint32_t st = ReadGuestPtr(mem, beg + i * 4u, 16u);
    if (!st) continue;
    const uint32_t vt = ReadBeU32(mem, st);
    const uint32_t min_sz = Fh2HudStatusMinSize(vt);
    if (min_sz == 0u || !GuestReadable(mem, st, min_sz)) continue;
    if (vt == Fh2HudL6Layout::kVtHudDrivingFeatChain) {
      const float mult = ReadBeF32(mem, st + 16u);
      const int32_t pts = int32_t(ReadBeU32(mem, st + 20u));
      if (pts > 0 && pts < 10000000) {
        hud.skill_active = 1u;
        hud.skill_points = pts;
        hud.skill_mult = (std::isfinite(mult) && mult >= 1.0f && mult <= 20.0f) ? mult : 1.0f;
        ext.skill_bank = pts;
        ext.skill_multiplier = hud.skill_mult;
        res.has_feat_chain = true;
      }
    } else if (vt == Fh2HudL6Layout::kVtHudDrivingFeat) {
      // Verified TU2 CHudStatusDrivingFeat (0x820A0E0C, 52 B; sub_82A4C848 / sub_82A4C868):
      // st+12 is set to 1 on completion/failure and st+48 is set to 1 on completion (ready for
      // Anark display, NOT chain-banked!). Preserves retail mixed-case skill name ("Near Miss").
      const uint8_t finalized = ReadU8(mem, st + 12u);
      const float feat_mult = ReadBeF32(mem, st + 20u);
      const int32_t pts = int32_t(ReadBeU32(mem, st + 24u));
      const int32_t chain_total = int32_t(ReadBeU32(mem, st + 28u));
      const uint32_t fcat = ReadBeU32(mem, st + 32u);
      const float age = ReadBeF32(mem, st + 40u);
      const uint32_t fstate = ReadBeU32(mem, st + 44u);
      const uint8_t completed = ReadU8(mem, st + 48u);
      if (!ShouldAcceptFh2DrivingFeatStatus(finalized, completed, fcat, fstate, pts, age)) {
        continue;
      }
      if (fstate == 3u) {
        hud.skill_failed = 1u;
        continue;
      }
      char nm[48]{};
      if (const uint32_t sh = ReadGuestPtr(mem, st + 16u, 16u)) {
        ReadGuestStringHandle(mem, sh, nm, sizeof(nm));
      }
      if (!nm[0] || ContainsForbiddenFh1HudString(nm)) continue;
      if (age <= best_feat_age) {
        if (hud.skill_label[0] != '\0' && std::strcmp(hud.skill_label, nm) != 0) {
          std::snprintf(hud.skill_prev_label, sizeof(hud.skill_prev_label), "%s", hud.skill_label);
          hud.skill_prev_pts =
              (hud.skill_label_2[0] != '\0') ? int32_t(std::atoi(hud.skill_label_2)) : 0;
          hud.skill_has_prev = 1u;
        }
        best_feat_age = age;
        std::snprintf(hud.skill_label, sizeof(hud.skill_label), "%s", nm);
        std::snprintf(hud.skill_label_2, sizeof(hud.skill_label_2), "%d", pts);
        hud.skill_is_combo = (fcat == 2u) ? 1u : 0u;
        hud.skill_failed = 0u;
        if (hud.skill_active == 0u) {
          const int32_t fallback_pts =
              (chain_total > 0 && chain_total < 10000000) ? chain_total : pts;
          hud.skill_active = 1u;
          hud.skill_points = fallback_pts;
          hud.skill_mult =
              (std::isfinite(feat_mult) && feat_mult >= 1.0f && feat_mult <= 20.0f) ? feat_mult
                                                                                    : 1.0f;
          ext.skill_bank = fallback_pts;
          ext.skill_multiplier = hud.skill_mult;
        }
      } else if (hud.skill_has_prev == 0u && std::strcmp(hud.skill_label, nm) != 0) {
        std::snprintf(hud.skill_prev_label, sizeof(hud.skill_prev_label), "%s", nm);
        hud.skill_prev_pts = pts;
        hud.skill_has_prev = 1u;
      }
    } else if (vt == Fh2HudL6Layout::kVtHudRadio) {
      // Verified TU2 Anark consumer (sub_827A4528 -> sub_8269B8B0 -> sub_825C02E0):
      // st+12 is set to 1 on the FIRST frame Anark shows the toast and remains 1 while on screen
      // until the widget hides and removes the status from CHudInterfaceComponent.
      if (!ShouldAcceptFh2RadioStatus(ReadU8(mem, st + 12u))) continue;
      res.has_radio_status = true;
      res.radio_station_id = int32_t(ReadBeU32(mem, st + 24u));
      if (const uint32_t tsh = ReadGuestPtr(mem, st + 16u, 16u)) {
        ReadGuestStringHandle(mem, tsh, res.radio_track, sizeof(res.radio_track));
      }
      if (const uint32_t ash = ReadGuestPtr(mem, st + 20u, 16u)) {
        ReadGuestStringHandle(mem, ash, res.radio_artist, sizeof(res.radio_artist));
      }
      if (res.radio_track[0] == '\0' && res.radio_artist[0] == '\0' &&
          GuestReadable(mem, Fh2HudL6Layout::kRadioHudInfoGlobal,
                        Fh2HudL6Layout::kRadioHudInfoMinSize)) {
        const int32_t info_st = int32_t(ReadBeU32(
            mem, Fh2HudL6Layout::kRadioHudInfoGlobal + Fh2HudL6Layout::kRadioHudInfoStationOfs));
        if (info_st == res.radio_station_id) {
          ReadGuestMsvcString(
              mem, Fh2HudL6Layout::kRadioHudInfoGlobal + Fh2HudL6Layout::kRadioHudInfoTrackOfs,
              res.radio_track, sizeof(res.radio_track));
          ReadGuestMsvcString(
              mem, Fh2HudL6Layout::kRadioHudInfoGlobal + Fh2HudL6Layout::kRadioHudInfoArtistOfs,
              res.radio_artist, sizeof(res.radio_artist));
        }
      }
    } else if (vt == Fh2HudL6Layout::kVtHudActivationPrompt) {
      const uint8_t dismiss_req = ReadU8(mem, st + 12u);
      const uint8_t is_locked = ReadU8(mem, st + 32u);
      const uint8_t flag33 = ReadU8(mem, st + 33u);
      const uint8_t is_shown = ReadU8(mem, st + 34u);
      char loc_title[64]{};
      char loc_sub[64]{};
      char loc_act[64]{};
      if (const uint32_t th = ReadGuestPtr(mem, st + 16u, 16u)) {
        ReadGuestStringHandle(mem, th, loc_title, sizeof(loc_title));
      }
      if (const uint32_t sh = ReadGuestPtr(mem, st + 20u, 16u)) {
        ReadGuestStringHandle(mem, sh, loc_sub, sizeof(loc_sub));
      }
      if (const uint32_t ah = ReadGuestPtr(mem, st + 24u, 16u)) {
        ReadGuestStringHandle(mem, ah, loc_act, sizeof(loc_act));
      }
      const bool has_text = (loc_title[0] != '\0' || loc_sub[0] != '\0') &&
                            !ContainsForbiddenFh1HudString(loc_title) &&
                            !ContainsForbiddenFh1HudString(loc_sub);
      if (ShouldShowFh2ActivationPrompt(dismiss_req, is_locked, flag33, is_shown, has_text) &&
          (!res.has_activation_prompt || (!prompt_from_shown && is_shown != 0u))) {
        char combined[64]{};
        if (loc_title[0] && loc_sub[0] && std::strcmp(loc_title, loc_sub) != 0) {
          std::snprintf(combined, sizeof(combined), "%s|%s", loc_title, loc_sub);
        } else {
          std::snprintf(combined, sizeof(combined), "%s", loc_title[0] ? loc_title : loc_sub);
        }
        std::snprintf(hud.prompt_title, sizeof(hud.prompt_title), "%s", combined);
        if (loc_act[0]) {
          std::snprintf(hud.prompt_action, sizeof(hud.prompt_action), "%s", loc_act);
        }
        hud.prompt_raw_icon_type = ReadBeU32(mem, st + 28u);
        hud.prompt_locked = is_locked;
        res.has_activation_prompt = true;
        prompt_from_shown = (is_shown != 0u);
      }
    } else if (vt == Fh2HudL6Layout::kVtHudCombinedNotification) {
      if (ReadU8(mem, st + 12u) == 0u) {
        char nt[96]{}, nm[96]{}, ntag[48]{}, ncr[32]{};
        if (const uint32_t th = ReadGuestPtr(mem, st + 20u, 16u)) {
          ReadGuestStringHandle(mem, th, nt, sizeof(nt));
        }
        if (const uint32_t mh = ReadGuestPtr(mem, st + 24u, 16u)) {
          ReadGuestStringHandle(mem, mh, nm, sizeof(nm));
        }
        if (const uint32_t gh = ReadGuestPtr(mem, st + 28u, 16u)) {
          ReadGuestStringHandle(mem, gh, ntag, sizeof(ntag));
        }
        if (const uint32_t ch = ReadGuestPtr(mem, st + 32u, 16u)) {
          ReadGuestStringHandle(mem, ch, ncr, sizeof(ncr));
        }
        if (nt[0] || nm[0] || ncr[0]) {
          const uint32_t ntype = ReadBeU32(mem, st + 16u);
          const float dur = ReadBeF32(mem, st + 36u);
          if (st != last_notify_ptr) {
            last_notify_ptr = st;
            ++notify_seq;
            notify_age_s = 0.0f;
          } else {
            notify_age_s += dt_sec;
          }
          saw_notify = true;
          res.has_combined_notification = true;
          hud.notify_active = 1u;
          hud.notify_icon = (ntype == 1u) ? 1u : ((ntype == 9u) ? 2u : 0u);
          hud.notify_seq = notify_seq;
          hud.notify_age_s = notify_age_s;
          hud.notify_life_s = (std::isfinite(dur) && dur >= 0.5f && dur <= 15.0f) ? dur : 4.5f;
          std::snprintf(hud.notify_title, sizeof(hud.notify_title), "%s", nt[0] ? nt : nm);
          if (nt[0] && nm[0] && ncr[0]) {
            std::snprintf(hud.notify_message, sizeof(hud.notify_message), "%s\n%s", nm, ncr);
          } else if (nt[0] && nm[0]) {
            std::snprintf(hud.notify_message, sizeof(hud.notify_message), "%s", nm);
          } else if (ncr[0]) {
            std::snprintf(hud.notify_message, sizeof(hud.notify_message), "%s", ncr);
          }
          std::snprintf(hud.notify_tag, sizeof(hud.notify_tag), "%s", ntag);
        }
      }
    } else if (vt == Fh2HudL6Layout::kVtHudCountdown) {
      hud.countdown_digit = DecodeFh2CountdownDigit(ReadBeF32(mem, st + 16u));
    } else if (vt == Fh2HudL6Layout::kVtHudAutosave) {
      if (ReadU8(mem, st + 12u) == 0u) hud.autosave_active = 1u;
    } else if (vt == Fh2HudL6Layout::kVtHudSpeedCamera) {
      if (ReadU8(mem, st + 12u) == 0u) {
        const float spd_v = ReadBeF32(mem, st + 28u);
        if (std::isfinite(spd_v) && spd_v > 0.0f && spd_v < 600.0f) {
          hud.speed_trap_active = 1u;
          hud.speed_trap_kmh = spd_v;
          hud.speed_trap_pb = (ReadU8(mem, st + 36u) != 0u) ? 1u : 0u;
          if (const uint32_t sh = ReadGuestPtr(mem, st + 20u, 16u)) {
            ReadGuestStringHandle(mem, sh, hud.speed_trap_name, sizeof(hud.speed_trap_name));
          }
        }
      }
    } else if (vt == Fh2HudL6Layout::kVtHudInstructionSmall ||
               vt == Fh2HudL6Layout::kVtHudInstructionLarge ||
               vt == Fh2HudL6Layout::kVtHudInstructionInputHint) {
      if (ReadU8(mem, st + 12u) == 0u) {
        char itxt[128]{};
        if (const uint32_t sh = ReadGuestPtr(mem, st + 32u, 16u)) {
          ReadGuestStringHandle(mem, sh, itxt, sizeof(itxt));
        }
        if (itxt[0] && !ContainsForbiddenFh1HudString(itxt)) {
          hud.instruction_active = 1u;
          hud.instruction_bottom = (vt == Fh2HudL6Layout::kVtHudInstructionSmall) ? 1u : 0u;
          std::snprintf(hud.instruction_text, sizeof(hud.instruction_text), "%s", itxt);
        }
      }
    } else if (vt == Fh2HudL6Layout::kVtHudSatNavCommands) {
      if (ReadU8(mem, st + 12u) == 0u) {
        char sn[128]{};
        if (const uint32_t sh = ReadGuestPtr(mem, st + 16u, 16u)) {
          ReadGuestStringHandle(mem, sh, sn, sizeof(sn));
        }
        if (sn[0] && !ContainsForbiddenFh1HudString(sn)) {
          std::snprintf(ext.satnav_prompt, sizeof(ext.satnav_prompt), "%s", sn);
        }
      }
    } else if (vt == Fh2HudL6Layout::kVtHudDestination) {
      // Verified TU2 CHudStatusDestination (0x82007538, 40 B; sub_824C1040):
      // Road Trip destination objective banner (+25 active, +24 done, +28 destination name handle).
      if (ShouldAcceptFh2DestinationStatus(ReadU8(mem, st + 12u), ReadU8(mem, st + 24u),
                                           ReadU8(mem, st + 25u))) {
        char dest_nm[64]{};
        if (const uint32_t dh = ReadGuestPtr(mem, st + 28u, 16u)) {
          ReadGuestStringHandle(mem, dh, dest_nm, sizeof(dest_nm));
        }
        if (dest_nm[0] && !ContainsForbiddenFh1HudString(dest_nm)) {
          std::snprintf(ext.road_trip_dest, sizeof(ext.road_trip_dest), "%s", dest_nm);
        }
      }
    }
  }
  if (!saw_notify) {
    last_notify_ptr = 0u;
    notify_age_s = 0.0f;
  }
  return res;
}

struct Fh2MapPoiProbeCache {
  bool valid = false;
  uint64_t last_ns = 0u;
  double last_x = 0.0;
  double last_z = 0.0;
  uint32_t last_track = 0u;
  uint32_t last_mode = 0u;
  uint8_t last_state_tag = 0u;
  std::vector<ShiftMinimapBlip> cached_poib;
  std::shared_ptr<const std::vector<Fh2WorldMarker>> cached_world_markers;
  char cached_road_trip_dest[64]{};
  uint8_t cached_prompt_has_world_pos = 0u;
  float cached_prompt_world_pos[3]{};
  uint8_t cached_prompt_icon_id = 0xFFu;
};

// Probe FH2 TU2 CActivityComponent (0x834467AC -> +36/+40) strictly by RTTI vtable
// for minimap POIs, 3D world event markers (Sumo_Marker*.fxobj), and Road Trip destination
// strings (ZERO substring classifiers!).
void ProbeFh2ActivitiesAndRoadTrip(rex::memory::Memory* mem, const double player_pos[3],
                                   bool in_race, ShiftDrivingHudState& hud,
                                   ShiftHorizonHudExt& ext, ShiftMinimapBlip* out_blips,
                                   uint32_t& blip_count, uint32_t max_blips,
                                   std::vector<Fh2WorldMarker>* out_world_markers) {
  if (out_world_markers) out_world_markers->clear();
  const uint32_t mgr =
      ResolveGameComponent(mem, Fh2HudL6Layout::kActivityMgrIdxGlobal, 64u);
  if (!mgr) return;
  const uint32_t beg = ReadBeU32(mem, mgr + Fh2HudL6Layout::kActivityMgrBeginOfs);
  const uint32_t end = ReadBeU32(mem, mgr + Fh2HudL6Layout::kActivityMgrEndOfs);
  if (end <= beg || ((end - beg) & 3u) != 0u || (end - beg) > 4096u * 4u ||
      !GuestReadable(mem, beg, end - beg)) {
    return;
  }
  const uint32_t count = (end - beg) / 4u;
  for (uint32_t i = 0u; i < count; ++i) {
    const uint32_t act = ReadGuestPtr(mem, beg + i * 4u, 368u);
    if (!act) continue;
    const uint32_t vt = ReadBeU32(mem, act);
    if (vt == Fh2HudL6Layout::kVtActRoadTripController) {
      char rt_dest[64]{};
      ReadGuestMsvcString(mem, act + Fh2HudL6Layout::kRoadTripDestStr0Ofs, rt_dest,
                          sizeof(rt_dest));
      if (!rt_dest[0]) {
        ReadGuestMsvcString(mem, act + Fh2HudL6Layout::kRoadTripDestStr1Ofs, rt_dest,
                            sizeof(rt_dest));
      }
      if (ext.road_trip_dest[0] == '\0' && rt_dest[0] && !ContainsForbiddenFh1HudString(rt_dest)) {
        std::snprintf(ext.road_trip_dest, sizeof(ext.road_trip_dest), "%s", rt_dest);
      }
      continue;
    }
    if (in_race) continue;
    uint8_t poi_icon = 0xFFu;
    uint32_t poi_col = 0u;
    bool skip_prompt = false;
    if (!ClassifyFh2ActivityVtable(vt, poi_icon, poi_col, skip_prompt)) continue;
    const float raw_pos[3] = {
        ReadBeF32(mem, act + Fh2WorldMarkerLayout::kActivityPosXOfs),
        ReadBeF32(mem, act + Fh2WorldMarkerLayout::kActivityPosYOfs),
        ReadBeF32(mem, act + Fh2WorldMarkerLayout::kActivityPosZOfs),
    };
    const float tx = raw_pos[0];
    const float ty = raw_pos[1];
    const float tz = raw_pos[2];
    if (!std::isfinite(tx) || !std::isfinite(ty) || !std::isfinite(tz)) continue;
    if (std::fabs(tx) < 1e-2f && std::fabs(tz) < 1e-2f) continue;
    const uint8_t act_visible = ReadU8(mem, act + Fh2WorldMarkerLayout::kActivityVisibleOfs);
    const uint8_t act_active = ReadU8(mem, act + Fh2WorldMarkerLayout::kActivityActiveOfs);
    const uint32_t act_state = ReadBeU32(mem, act + Fh2WorldMarkerLayout::kActivityStateOfs);
    const uint32_t marker_obj =
        ReadGuestPtr(mem, act + Fh2WorldMarkerLayout::kActivityMarkerObjOfs, 48u);
    const uint8_t marker_vis =
        marker_obj ? ReadU8(mem, marker_obj + Fh2WorldMarkerLayout::kMarkerObjVisibleOfs) : 1u;
    const uint8_t marker_done =
        marker_obj ? ReadU8(mem, marker_obj + Fh2WorldMarkerLayout::kMarkerObjCompletedOfs) : 0u;
    uint8_t eff_visible = act_visible;
    bool eff_has_marker_obj = (marker_obj != 0u);
    uint8_t eff_marker_vis = marker_vis;
    uint8_t eff_marker_done = marker_done;
    if (vt == Fh2HudL6Layout::kVtActBarnFind) {
      if (!GuestReadable(mem, act, 530u)) continue;
      const uint32_t bf_state = ReadGuestPtr(mem, act + 440u, 60u);
      if (!bf_state) continue;
      const uint32_t bf_status = ReadBeU32(mem, bf_state + 56u);
      if (bf_status == 3u || bf_status == 4u) continue;
      const bool bf_discovered = ReadU8(mem, bf_state + 44u) != 0u;
      const bool bf_collected =
          (ReadU8(mem, act + 529u) != 0u) || (ReadU8(mem, bf_state + 45u) != 0u);
      const uint32_t unfound_entity = ReadGuestPtr(mem, act + 340u, 56u);
      const bool unfound_on_map =
          unfound_entity != 0u && ReadU8(mem, unfound_entity + 52u) != 0u;
      const bool show_unfound = (bf_status == 5u) && (act_active == 0u) && !bf_discovered &&
                                !bf_collected && unfound_on_map;
      eff_visible = show_unfound ? 1u : 0u;
      eff_has_marker_obj = false;
      eff_marker_vis = show_unfound ? 1u : 0u;
      eff_marker_done = (bf_discovered || bf_collected) ? 1u : 0u;
    }
    if (out_world_markers && out_world_markers->size() < 64u) {
      Fh2WorldMarker wm{};
      if (DecodeFh2WorldMarker(vt, raw_pos, eff_visible, act_active, act_state,
                               eff_has_marker_obj, eff_marker_vis, eff_marker_done, player_pos,
                               Fh2WorldMarkerLayout::kDefaultMaxDistMeters, wm)) {
        out_world_markers->push_back(wm);
      }
    }
    const double dx = double(tx) - player_pos[0];
    const double dz = double(tz) - player_pos[2];
    const double d2 = dx * dx + dz * dz;
    if (out_blips && blip_count < max_blips && d2 <= 1000.0 * 1000.0 && eff_visible != 0u &&
        (!eff_has_marker_obj || eff_marker_vis != 0u)) {
      ShiftMinimapBlip& pb = out_blips[blip_count++];
      pb = {};
      pb.world_x = double(tx);
      pb.world_z = double(tz);
      pb.world_y = ty;
      pb.kind = 3u;
      pb.poi_icon_id = poi_icon;
      pb.color_rgba = poi_col;
      pb.is_completed = (eff_marker_done != 0u) ? 1u : 0u;
    }
    // Anchor prompt world position when CHudStatusActivationPrompt is live nearby.
    if (!skip_prompt && hud.prompt_title[0] != '\0' && hud.prompt_has_world_pos == 0u &&
        d2 <= 45.0 * 45.0) {
      hud.prompt_world_pos[0] = tx;
      hud.prompt_world_pos[1] = ty + 2.5f;
      hud.prompt_world_pos[2] = tz;
      hud.prompt_has_world_pos = 1u;
      if (hud.prompt_icon_id == 0xFFu) hud.prompt_icon_id = poi_icon;
    }
  }
}

// Probe FH2 TU2 CFameManager (world + 224), CRaceFeatComponent (0x834467D8),
// Bucket List mode (g_game_state 0x8344DA70 -> +436 -> +4 == 14), and Road Trip progress.
void ProbeFh2FameSkillsAndState(rex::memory::Memory* mem, uint32_t world,
                                bool has_feat_chain_status, ShiftDrivingHudState& hud,
                                ShiftHorizonHudExt& ext) {
  if (world) {
    const uint32_t fame_mgr =
        ReadGuestPtr(mem, world + Fh2HudL6Layout::kWorldFameMgrOfs, Fh2HudL6Layout::kFameMgrMinSize);
    if (fame_mgr && ReadBeU32(mem, fame_mgr) == Fh2HudL6Layout::kFameMgrVtable) {
      const uint32_t pts = ReadBeU32(mem, fame_mgr + Fh2HudL6Layout::kFameMgrPointsOfs);
      uint32_t thresholds[251]{};
      for (uint32_t r = 1u; r <= 250u; ++r) {
        thresholds[r] = ReadBeU32(mem, fame_mgr + Fh2HudL6Layout::kFameMgrThresholdsOfs + r * 4u);
      }
      int32_t rank = 250;
      uint32_t driver_level = 1u;
      uint32_t next_pts = 0u;
      float prog = 0.0f;
      if (DecodeFh2FameAndDriverLevel(pts, thresholds, rank, driver_level, next_pts, prog)) {
        hud.popularity_rank = rank;
        hud.popularity_points = pts;
        hud.popularity_next_pts = next_pts;
        hud.popularity_progress_01 = prog;
        ext.xp_total = pts;
        ext.driver_level = driver_level;
        ext.xp_next_level = next_pts;
      }
    }
  }
  if (!has_feat_chain_status) {
    const uint32_t feat_comp =
        ReadGuestPtr(mem, Fh2HudL6Layout::kRaceFeatCompGlobal, 0x570u);
    if (feat_comp && ReadBeU32(mem, feat_comp + 4u) == Fh2HudL6Layout::kRaceFeatCompVtable) {
      const float cmult = ReadBeF32(mem, feat_comp + Fh2HudL6Layout::kRaceFeatChainMultOfs);
      const int32_t cpts = int32_t(ReadBeU32(mem, feat_comp + Fh2HudL6Layout::kRaceFeatChainPtsOfs));
      if (cpts > 0 && cpts < 10000000) {
        hud.skill_active = 1u;
        hud.skill_points = cpts;
        hud.skill_mult = (std::isfinite(cmult) && cmult >= 1.0f && cmult <= 20.0f) ? cmult : 1.0f;
        ext.skill_bank = cpts;
        ext.skill_multiplier = hud.skill_mult;
      }
    }
  }
  const uint32_t gs = ReadGuestPtr(mem, Fh2HudL6Layout::kGameStateGlobal, 448u);
  if (gs) {
    const uint8_t gs_mode =
        ReadU8(mem, gs + Fh2HudL6Layout::kGameStateModeStructOfs + Fh2HudL6Layout::kGameStateModeByteOfs);
    if (gs_mode == Fh2HudL6Layout::kGameStateModeBucketList) {
      ext.bucket_list_active = 1u;
    }
  }
  if (GuestReadable(mem, Fh2HudL6Layout::kInRoadTripProgressGlobal, 1u) &&
      ReadU8(mem, Fh2HudL6Layout::kInRoadTripProgressGlobal) == 0u) {
    ext.road_trip_dest[0] = '\0';
  }
}

void ReadCarPaint(rex::memory::Memory* mem, uint32_t car, ShiftCarState& cs) {
  // Verified FH2 TU2 chain: car+12292 (CCarLiveryResource*) -> +148 (livery_data*)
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

// Read live verified TU2 camera near plane from controller+20 active_cam->vtable[+32]()
// (sub_829BB418 / sub_82B24790), honoring retail CarAttribs <CockpitNearPlane> (0.10 m) in
// cockpit view (camera_mode == 2) so headliner/sun-visor geometry is never near-clipped at 0.30 m.
float ReadGuestCameraNearPlane(rex::memory::Memory* mem, uint32_t controller,
                               uint32_t camera_mode) {
  const float fallback = (camera_mode == 2u) ? Fh2CarL4Layout::kCamCockpitNearPlane
                                             : Fh2CarL4Layout::kCamDefaultNearPlane;
  if (!mem || !controller) return fallback;
  const uint32_t active_cam =
      ReadGuestPtr(mem, controller + Fh2CarL4Layout::kCamControllerActiveCamOfs, 4u);
  if (!active_cam) return fallback;
  const uint32_t vt = ReadBeU32(mem, active_cam);
  const Fh2CamNearSpec spec = ClassifyFh2CameraNearPlane(vt);
  float raw = 0.0f;
  switch (spec.source) {
    case Fh2CamNearSource::kConstDefault:
      raw = spec.const_value;
      break;
    case Fh2CamNearSource::kGlobalFloat:
      if (!GuestReadable(mem, spec.addr_or_ofs, 4u)) return fallback;
      raw = ReadBeF32(mem, spec.addr_or_ofs);
      break;
    case Fh2CamNearSource::kFollowParamPtr: {
      if (!GuestReadable(mem, active_cam + spec.addr_or_ofs, 4u)) return fallback;
      const uint32_t params =
          ReadGuestPtr(mem, active_cam + spec.addr_or_ofs, Fh2CarL4Layout::kCamFollowNearOfs + 4u);
      if (!params) return fallback;
      raw = ReadBeF32(mem, params + Fh2CarL4Layout::kCamFollowNearOfs);
      break;
    }
    case Fh2CamNearSource::kCameraField:
      if (!GuestReadable(mem, active_cam + spec.addr_or_ofs, 4u)) return fallback;
      raw = ReadBeF32(mem, active_cam + spec.addr_or_ofs);
      break;
    case Fh2CamNearSource::kUnknown:
      return fallback;
  }
  float valid = fallback;
  return ResolveFh2CameraNearPlane(camera_mode, raw, valid) ? valid : fallback;
}

// Read live verified TU2 per-car headlight state (sub_824FA850 / recomp.16.cpp:10355-10370):
// (CCar + 15606 != 0) && (CCar + 15605 == 0). Falls back cleanly only if unreadable/corrupt.
bool ReadGuestCarHeadlights(rex::memory::Memory* mem, uint32_t car, bool fallback) {
  if (!mem || !car || !GuestReadable(mem, car + Fh2CarL4Layout::kCarAutoHeadlightsEnabledOfs, 4u)) {
    return fallback;
  }
  const uint8_t suppressed = ReadU8(mem, car + Fh2CarL4Layout::kCarHeadlightsSuppressedOfs);
  const uint8_t on_flag = ReadU8(mem, car + Fh2CarL4Layout::kCarHeadlightsOnOfs);
  bool headlights_on = fallback;
  return DecodeFh2GuestHeadlights(on_flag, suppressed, headlights_on) ? headlights_on : fallback;
}

float ReadGuestActiveAeroDeploy(rex::memory::Memory* mem, uint32_t car,
                                Fh2ActiveAeroDiag* out_diag = nullptr) {
  if (!mem || !car) return 0.0f;
  float cont_deploy = 0.0f;
  float disc_deploy = 0.0f;
  auto valid = [mem](uint32_t addr, size_t n) { return GuestReadable(mem, addr, n); };
  auto rd32 = [mem](uint32_t addr) { return ReadBeU32(mem, addr); };
  auto rd8 = [mem](uint32_t addr) { return ReadU8(mem, addr); };
  auto rdf32 = [mem](uint32_t addr) { return ReadBeF32(mem, addr); };
  auto rdbytes = [mem](uint32_t addr, void* dst, size_t n) {
    if (!GuestReadable(mem, addr, n)) return false;
    std::memcpy(dst, mem->TranslateVirtual(addr), n);
    return true;
  };
  const bool has_cont =
      ReadFh2ActiveAeroDeploy(valid, rd32, rdf32, car, cont_deploy, out_diag);
  const bool has_disc = ReadFh2DiscreteWingDeploy(valid, rd32, rd8, rdf32, rdbytes, car,
                                                  disc_deploy, out_diag);
  const float best = std::max(has_cont ? cont_deploy : 0.0f, has_disc ? disc_deploy : 0.0f);
  if (out_diag) out_diag->max_deploy = best;
  return (has_cont || has_disc) ? best : 0.0f;
}

float ReadGuestRaceSteerWheelRad(rex::memory::Memory* mem, uint32_t car, uint32_t pres,
                                 float steer_in_fallback,
                                 Fh2RaceSteerWheelSource* out_source = nullptr) {
  if (!mem) return 0.0f;
  auto valid = [mem](uint32_t addr, size_t n) { return GuestReadable(mem, addr, n); };
  auto rdf32 = [mem](uint32_t addr) { return ReadBeF32(mem, addr); };
  return ReadFh2RaceSteerWheelRad(car, pres, steer_in_fallback, valid, rdf32, out_source);
}

// Read live verified TU2 CCarPresentation exhaust backfire state (sub_8247ACB0 / sub_82F64DC0):
//   - pres + 5652 (u8 CBackfireTimer active), pres + 5656 (f32 remaining_ms)
//   - pres + 5520 (CParticleEmitter* "Backfire%d" -> +104 active, +56 live count)
bool ReadGuestCarBackfire(rex::memory::Memory* mem, uint32_t pres) {
  if (!mem || !pres ||
      !GuestReadable(mem, pres + Fh2CarL4Layout::kPresBackfireEmitterOfs,
                     Fh2CarL4Layout::kPresBackfireTimerRemMsOfs + 4u -
                         Fh2CarL4Layout::kPresBackfireEmitterOfs)) {
    return false;
  }
  const uint8_t timer_active = ReadU8(mem, pres + Fh2CarL4Layout::kPresBackfireTimerActiveOfs);
  const float timer_rem_ms = ReadBeF32(mem, pres + Fh2CarL4Layout::kPresBackfireTimerRemMsOfs);
  uint32_t em_active = 0u;
  uint32_t em_count = 0u;
  if (const uint32_t em =
          ReadGuestPtr(mem, pres + Fh2CarL4Layout::kPresBackfireEmitterOfs,
                       Fh2VfxL5Layout::kParticleEmitterActiveOfs + 4u)) {
    em_active = ReadBeU32(mem, em + Fh2VfxL5Layout::kParticleEmitterActiveOfs);
    em_count = ReadBeU32(mem, em + Fh2VfxL5Layout::kParticleEmitterCountOfs);
  }
  return EvaluateFh2GuestBackfire(timer_active, timer_rem_ms, em_active, em_count);
}

uint32_t ResolveCarModel(rex::memory::Memory* mem, uint32_t pres) {
  if (!pres) return 0u;
  constexpr uint32_t kModelOfs = 5676u;
  return ReadGuestPtr(mem, pres + kModelOfs, 33000u);
}

void ReadCarLiveryDescriptor(rex::memory::Memory* mem, uint32_t car_model, uint64_t stable_id,
                             int32_t car_id, uint32_t track_id, bool compute_content_hash,
                             LiveryMirrorEntry& out) {
  out = {};
  out.stable_id = stable_id;
  out.car_id = car_id;
  out.track_id = track_id;
  if (!car_model) return;
  auto try_tex_res = [&](uint8_t baked_flag, uint8_t slot_valid, uint32_t tex_ptr_ofs) -> bool {
    if (baked_flag == 0u || slot_valid == 0u) return false;
    const uint32_t tex_res = ReadGuestPtr(mem, car_model + tex_ptr_ofs, 176u);
    if (!tex_res) return false;
    const uint8_t st0 = ReadU8(mem, tex_res + Fh2CarL4Layout::kTexResState0Ofs);
    const uint8_t st1 = ReadU8(mem, tex_res + Fh2CarL4Layout::kTexResState1Ofs);
    const uint32_t ctex = ReadGuestPtr(mem, tex_res + Fh2CarL4Layout::kTexResCTextureOfs, 16u);
    if (!ctex) return false;
    const uint32_t d3dtex = ReadGuestPtr(mem, ctex + Fh2CarL4Layout::kCTextureD3dTexOfs, 56u);
    if (!d3dtex) return false;
    const uint32_t w0 = ReadBeU32(mem, d3dtex + 28u);
    const uint32_t w2 = ReadBeU32(mem, d3dtex + 36u);
    const uint32_t w3 = ReadBeU32(mem, d3dtex + 40u);
    Fh2ValidatedLiveryTexture val{};
    if (ValidateFh2LiveryTextureResource(baked_flag, slot_valid, st0, st1, w0, w2, w3, val) !=
        Fh2LiveryRejectReason::kOk) {
      return false;
    }
    out.has_baked = true;
    out.base_addr = val.base_addr;
    out.data_format = val.data_format;
    out.width = val.width;
    out.height = val.height;
    out.pitch_px = val.pitch_px;
    out.endian = val.endian;
    out.tiled = val.tiled;
    if (compute_content_hash) {
      const uint32_t byte_size = ComputeFh2LiveryByteSize(val);
      if (byte_size >= 8u && GuestReadable(mem, val.base_addr, byte_size)) {
        const auto* raw = mem->TranslateVirtual<const uint8_t*>(val.base_addr);
        out.content_hash = ComputeFh2LiverySampleHash(raw, byte_size);
      }
    }
    return true;
  };

  // Primary TU2 SBakedLiveryTextures path (sub_82F26018): +985 active, +929/+936 LOD0, +928/+932 LOD1.
  const uint8_t baked_primary = ReadU8(mem, car_model + Fh2CarL4Layout::kModelBakedActiveOfs);
  if (baked_primary != 0u) {
    const uint8_t has_lod0 = ReadU8(mem, car_model + Fh2CarL4Layout::kModelHasLiveryLod0Ofs);
    const uint8_t has_lod1 = ReadU8(mem, car_model + Fh2CarL4Layout::kModelHasLiveryLod1Ofs);
    if (try_tex_res(baked_primary, has_lod0, Fh2CarL4Layout::kModelLiveryLod0Ofs)) return;
    if (try_tex_res(baked_primary, has_lod1, Fh2CarL4Layout::kModelLiveryLod1Ofs)) return;
    // Some cars populate LOD0/LOD1 pointers with +985 active before updating +928/+929 flags;
    // still enforce strict CTextureResource::IsLoaded ([tex_res+40/41]==4).
    if (try_tex_res(baked_primary, 1u, Fh2CarL4Layout::kModelLiveryLod0Ofs)) return;
    if (try_tex_res(baked_primary, 1u, Fh2CarL4Layout::kModelLiveryLod1Ofs)) return;
  }
  // Secondary TU2 car livery path (sub_8245B330): +1001 active, +13272 / +13276 handles.
  const uint8_t baked_alt = ReadU8(mem, car_model + Fh2CarL4Layout::kModelBakedAltActiveOfs);
  if (baked_alt != 0u) {
    if (try_tex_res(baked_alt, 1u, Fh2CarL4Layout::kModelLiveryAlt0Ofs)) return;
    (void)try_tex_res(baked_alt, 1u, Fh2CarL4Layout::kModelLiveryAlt1Ofs);
  }
}

void ReadPlayerDamageState(rex::memory::Memory* mem, uint32_t car, uint32_t pres,
                           uint32_t car_model, uint64_t stable_id, int32_t car_id,
                           DamageMirrorState& out) {
  out = {};
  out.stable_id = stable_id;
  out.car_id = car_id;
  if (!car_model) return;
  // Verified FH2 TU2 body dirt: car_model + 988 (clamped render dirt) with
  // shifted CCar + 15432 fallback (sub_82508E00; +160 vs FH1 15272).
  float dirt = ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelBodyDirtOfs);
  if (!std::isfinite(dirt) || dirt < 0.0f || dirt > 4.0f) {
    dirt = (car && GuestReadable(mem, car + Fh2CarL4Layout::kCarDirtFallbackOfs, 4u))
               ? ReadBeF32(mem, car + Fh2CarL4Layout::kCarDirtFallbackOfs)
               : 0.0f;
  }
  out.body_dirt = (std::isfinite(dirt) && dirt > 0.0f) ? std::clamp(dirt, 0.0f, 1.0f) : 0.0f;
  out.tyre_dirt = out.body_dirt;
  float max_dmg = 0.0f;
  uint32_t detached_mask = 0u;
  uint32_t detach_pending_mask = 0u;
  uint32_t glass_broken_mask = 0u;
  const uint32_t begin = ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelPartsBeginOfs);
  const uint32_t end = ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelPartsEndOfs);
  if (end > begin && end - begin <= 8u * 256u && GuestReadable(mem, begin, end - begin)) {
    for (uint32_t p = begin, idx = 0u; p + 8u <= end && idx < 256u; p += 8u, ++idx) {
      const uint32_t part = ReadGuestPtr(mem, p, 268u);
      if (!part) continue;
      char pname_buf[64]{};
      ReadGuestMsvcString(mem, part, pname_buf, sizeof(pname_buf));
      std::string pname(pname_buf);
      for (char& ch : pname) ch = char(std::tolower(static_cast<unsigned char>(ch)));
      // Verified FH2 TU2 offsets (sub_82F23820 / sub_82F23878):
      //   part + 28 = u8 detached (NOT +30!), part + 29 = u8 detach_pending,
      //   part + 30 = u8 glass_broken, part + 256 = f32 part_dmg.
      const uint8_t det = ReadU8(mem, part + Fh2CarL4Layout::kPartDetachedOfs);
      const uint8_t det_pend = ReadU8(mem, part + Fh2CarL4Layout::kPartDetachPendingOfs);
      const uint8_t gb = ReadU8(mem, part + Fh2CarL4Layout::kPartGlassBrokenOfs);
      const float raw_dmg = ReadBeF32(mem, part + Fh2CarL4Layout::kPartDamageOfs);
      Fh2PartDamageResult pr{};
      if (!DecodeFh2CarPartDamage(pname, det, det_pend, gb, raw_dmg, pr)) continue;
      detached_mask |= pr.detached_bit;
      detach_pending_mask |= pr.detach_pending_bit;
      if (pr.clamped_damage > 0.0f) max_dmg = std::max(max_dmg, pr.clamped_damage);
      if (pr.glass_pane >= 0 && pr.glass_pane < 5) {
        out.glass_damage[pr.glass_pane] = std::max(out.glass_damage[pr.glass_pane], pr.glass_damage);
        glass_broken_mask |= pr.glass_broken_bit;
      }
    }
  }
  // Verified FH2 TU2 10x10x10 damage voxel grid ([pres + 5228], 32000 B) + AABB (car_model + 32672/32688).
  if (pres && GuestReadable(mem, car_model + Fh2CarL4Layout::kModelAabbMinOfs, 32u)) {
    const uint32_t vox = ReadGuestPtr(mem, pres + Fh2CarL4Layout::kPresDamageVoxelsOfs, 32000u);
    const float bmin[3] = {ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelAabbMinOfs),
                           ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelAabbMinOfs + 4u),
                           ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelAabbMinOfs + 8u)};
    const float bmax[3] = {ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelAabbMaxOfs),
                           ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelAabbMaxOfs + 4u),
                           ReadBeF32(mem, car_model + Fh2CarL4Layout::kModelAabbMaxOfs + 8u)};
    if (vox && ValidateFh2DamageAabb(bmin, bmax)) {
      const uint32_t* raw_words = reinterpret_cast<const uint32_t*>(mem->TranslateVirtual(vox));
      if (raw_words) {
        uint64_t h = 14695981039346656037ull;
        bool any_nz = false;
        for (size_t i = 0; i < 8000u; ++i) {
          const uint32_t w = raw_words[i];
          if ((w & 0xFFFF7FFFu) != 0u) any_nz = true;
          h ^= uint64_t(w);
          h *= 1099511628211ull;
        }
        out.voxel_guest_addr = vox;
        out.voxel_hash = h ? h : 1ull;
        for (int k = 0; k < 3; ++k) {
          out.bbox_min[k] = bmin[k];
          out.bbox_max[k] = bmax[k];
        }
        out.has_voxel_grid = true;
        if (any_nz && max_dmg < 0.05f) max_dmg = 0.05f;
      }
    }
  }
  out.overall_damage = max_dmg;
  out.detached_mask = detached_mask;
  out.detach_pending_mask = detach_pending_mask;
  out.glass_broken_mask = glass_broken_mask;
  out.valid = true;
}

// Read guest-authoritative visual upgrade flags (e.g. SHIFT_CAR_UPGRADE_ROLL_CAGE) from the 3
// TU2 CCarModel geometry slots (+68/+72/+76 -> CModel* -> +124 parts_ptr, +128 u16 parts_count ->
// CCarPart* +4 MSVC std::string name, +280 u8 enabled set by sub_82F3BAE8 -> sub_82F211F8 and
// checked by draw gate sub_82F2A350).
uint8_t ReadGuestCarUpgradeFlags(rex::memory::Memory* mem, uint32_t car_model) {
  static_assert(Fh2CarL4Layout::kUpgradeFlagRollCage == SHIFT_CAR_UPGRADE_ROLL_CAGE,
                "Fh2CarL4Layout::kUpgradeFlagRollCage must match SHIFT_CAR_UPGRADE_ROLL_CAGE");
  if (!car_model || !GuestReadable(mem, car_model + Fh2CarL4Layout::kModelGeomSlot0Ofs, 12u)) {
    return 0u;
  }
  const uint32_t slots[3] = {
      ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelGeomSlot0Ofs),
      ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelGeomSlot1Ofs),
      ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelGeomSlot2Ofs),
  };
  uint8_t flags = 0u;
  for (int s = 0; s < 3; ++s) {
    const uint32_t gm = slots[s];
    if (!gm || (gm & 3u) != 0u) continue;
    bool dup = false;
    for (int prev = 0; prev < s; ++prev) {
      if (slots[prev] == gm) {
        dup = true;
        break;
      }
    }
    if (dup) continue;
    if (!GuestReadable(mem, gm + Fh2CarL4Layout::kGeomModelPartsPtrOfs, 8u)) continue;
    const uint32_t parts_ptr = ReadBeU32(mem, gm + Fh2CarL4Layout::kGeomModelPartsPtrOfs);
    const uint16_t part_count = ReadBeU16(mem, gm + Fh2CarL4Layout::kGeomModelPartsCountOfs);
    if (!parts_ptr || (parts_ptr & 3u) != 0u || part_count == 0u || part_count > 512u) continue;
    if (!GuestReadable(mem, parts_ptr, uint32_t(part_count) * 4u)) continue;
    for (uint32_t i = 0u; i < uint32_t(part_count); ++i) {
      const uint32_t part_obj = ReadGuestPtr(mem, parts_ptr + i * 4u, 284u);
      if (!part_obj) continue;
      const uint8_t enabled = ReadU8(mem, part_obj + Fh2CarL4Layout::kGeomPartEnabledOfs);
      if (enabled == 0u || enabled > 1u) continue;
      char pname_buf[64]{};
      ReadGuestMsvcString(mem, part_obj + Fh2CarL4Layout::kGeomPartNameOfs, pname_buf,
                          sizeof(pname_buf));
      if (!pname_buf[0]) continue;
      std::string pname(pname_buf);
      for (char& ch : pname) ch = char(std::tolower(static_cast<unsigned char>(ch)));
      uint8_t part_flags = 0u;
      if (DecodeFh2CarUpgradePartFlag(pname, enabled, part_flags)) {
        flags |= part_flags;
      }
    }
  }
  return flags;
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

bool BuildRearviewMirrorVp(const float rx[3], const float ry[3], const float rz[3],
                           const double car_pos[3], float out_vp[16], float out_eye[3]) {
  return BuildFh2RearviewMirrorVp(rx, ry, rz, car_pos, out_vp, out_eye);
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
  const uint32_t tracker = ReadGuestPtr(
      mem, player_car + Fh2CheckpointLayout::kCarCheckpointTrackerOfs,
      Fh2CheckpointLayout::kTrackerMinReadSize);
  if (!tracker) return;
  const uint32_t begin = ReadBeU32(mem, tracker + Fh2CheckpointLayout::kTrackerGatesBeginOfs);
  const uint32_t end = ReadBeU32(mem, tracker + Fh2CheckpointLayout::kTrackerGatesEndOfs);
  if (end <= begin || (end - begin) % Fh2CheckpointLayout::kGateStride != 0u) return;
  const uint32_t total = (end - begin) / Fh2CheckpointLayout::kGateStride;
  if (total == 0u || total > 256u || !GuestReadable(mem, begin, end - begin)) return;
  const int32_t next_gate =
      int32_t(ReadBeU32(mem, tracker + Fh2CheckpointLayout::kTrackerNextGateOfs));
  if (next_gate < 0 || uint32_t(next_gate) >= total) return;
  const uint32_t raw_ind_mode =
      ReadBeU32(mem, tracker + Fh2CheckpointLayout::kTrackerIndicatorModeOfs);
  const bool final_lap =
      (!out.hud.circuit || out.hud.total_laps <= 1 || out.hud.lap >= out.hud.total_laps);
  const uint32_t emit_gates = std::min<uint32_t>(2u, total - uint32_t(next_gate));
  for (uint32_t gi = 0u; gi < emit_gates && out.checkpoint_count < SceneSnapshot::kMaxCheckpoints;
       ++gi) {
    const uint32_t gate_idx = uint32_t(next_gate) + gi;
    const uint32_t cp = begin + gate_idx * Fh2CheckpointLayout::kGateStride;
    const auto* gate_bytes = mem->TranslateVirtual<const uint8_t*>(cp);
    ShiftCheckpointState dst{};
    if (!DecodeFh2CheckpointGate(gate_bytes, raw_ind_mode, gi == 0u,
                                 final_lap && gate_idx + 1u == total, dst)) {
      continue;
    }
    out.checkpoints[out.checkpoint_count++] = dst;
  }
}

void ReadDrivingLine(rex::memory::Memory* mem, const double player_pos[3],
                     Fh2RaceLineAnchorState& anchor, SceneSnapshot& out) {
  out.driving_line_count = 0u;
  out.raceline_total_nodes = 0u;
  if (!mem || !player_pos || out.is_showroom) return;
  // FH2 TU2 CRaceLineRenderer singleton (0x8342BF68, 60 B, vt 0x8202DEF8, sub_825F3C48):
  // rl + 36 = vector.begin, rl + 40 = vector.end (80 B/SRaceLineNode, sub_8261AF70 / sub_8261D390).
  const uint32_t rl =
      ReadGuestPtr(mem, Fh2WorldOidsLayout::kRaceLineGlobal, Fh2WorldOidsLayout::kRaceLineStructSize);
  if (!rl) return;
  const uint32_t begin = ReadBeU32(mem, rl + Fh2WorldOidsLayout::kRaceLineNodesBeginOfs);
  const uint32_t end = ReadBeU32(mem, rl + Fh2WorldOidsLayout::kRaceLineNodesEndOfs);
  if (end <= begin || (end - begin) % Fh2WorldOidsLayout::kRaceLineNodeStride != 0u) return;
  const uint32_t total = (end - begin) / Fh2WorldOidsLayout::kRaceLineNodeStride;
  out.raceline_total_nodes = total;
  if (total < 2u || total > Fh2WorldOidsLayout::kRaceLineMaxNodes ||
      !GuestReadable(mem, begin, end - begin)) {
    return;
  }
  const auto* raw_nodes = mem->TranslateVirtual<const uint8_t*>(begin);
  uint32_t emitted = 0u;
  if (ExtractFh2RaceLineVertices(raw_nodes, total, player_pos, anchor, out.driving_line,
                                 SceneSnapshot::kMaxDrivingLine, emitted)) {
    out.driving_line_count = emitted;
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

struct GuestSmashableTracker {
  uint32_t prev_mask[12]{};
  uint32_t prev_def_id[384]{};
  float origin_pos[384][3]{};
  float origin_up[384][3]{};
  uint8_t broken_confirmed[384]{};
  std::vector<uint32_t> active_broken_oids;
  uint64_t active_broken_oids_hash = 0u;
};

struct GuestHiddenWorldOidCache {
  uint64_t last_scan_seq = 0u;
  uint64_t last_broken_oids_hash = 0u;
  Fh2WorldOidsSnapshot snap{};
};

// Reads active Havok smashable rigid bodies from FH2 TU2 CWorldCollObjMan
// (phys_root = [0x83445714], coll_mgr = [phys_root + 72], 384-slot 128 B pool).
void ReadGuestSmashables(rex::memory::Memory* mem, GuestSmashableTracker& tracker,
                         SceneSnapshot& out) {
  out.smashable_body_count = 0u;
  out.guest_smashables_authoritative = false;
  tracker.active_broken_oids.clear();
  tracker.active_broken_oids_hash = 14695981039346656037ull;
  if (!mem || out.is_showroom) return;
  const uint32_t phys_root = ReadGuestPtr(mem, Fh2WorldOidsLayout::kPhysRootGlobal, 80u);
  if (!phys_root) return;
  const uint32_t coll_mgr = ReadGuestPtr(mem, phys_root + Fh2WorldOidsLayout::kCollObjManOfsInPhysRoot,
                                         Fh2WorldOidsLayout::kCollObjManMinSize);
  if (!coll_mgr) return;
  const uint32_t active_count = ReadBeU32(mem, coll_mgr + Fh2WorldOidsLayout::kCollObjActiveCountOfs);
  const uint32_t defs_ptr = ReadGuestPtr(mem, coll_mgr + Fh2WorldOidsLayout::kCollObjDefsPtrOfs, 24u);
  if (active_count > Fh2WorldOidsLayout::kCollObjMaxSlots || !defs_ptr) return;

  out.guest_smashables_authoritative = true;
  bool fired_break_audio = false;
  for (uint32_t w = 0u; w < 12u; ++w) {
    const uint32_t bits = ReadBeU32(mem, coll_mgr + Fh2WorldOidsLayout::kCollObjActiveMaskOfs + w * 4u);
    uint32_t rem = bits;
    while (rem != 0u && out.smashable_body_count < SceneSnapshot::kMaxSmashables) {
      const uint32_t bit_idx = uint32_t(std::countr_zero(rem));
      rem &= (rem - 1u);
      const uint32_t slot = w * 32u + bit_idx;
      const uint32_t obj = coll_mgr + Fh2WorldOidsLayout::kCollObjSlotsOfs +
                           slot * Fh2WorldOidsLayout::kCollObjStride;
      const auto* raw_obj = mem->TranslateVirtual<const uint8_t*>(obj);
      Fh2SmashableSlotDecoded dec{};
      if (!ExtractFh2SmashableSlot(slot, raw_obj, dec)) continue;

      const bool was_active = ((tracker.prev_mask[w] >> bit_idx) & 1u) != 0u;
      const bool slot_reset = (!was_active || tracker.prev_def_id[slot] != dec.def_id);
      bool newly_broken = false;
      if (slot_reset) {
        tracker.origin_pos[slot][0] = dec.pos[0];
        tracker.origin_pos[slot][1] = dec.pos[1];
        tracker.origin_pos[slot][2] = dec.pos[2];
        tracker.origin_up[slot][0] = dec.have_basis ? dec.ry[0] : 0.0f;
        tracker.origin_up[slot][1] = dec.have_basis ? dec.ry[1] : 1.0f;
        tracker.origin_up[slot][2] = dec.have_basis ? dec.ry[2] : 0.0f;
        tracker.prev_def_id[slot] = dec.def_id;
        tracker.broken_confirmed[slot] = dec.is_child_shard ? 1u : 0u;
        newly_broken = dec.is_child_shard;
      } else if (!tracker.broken_confirmed[slot]) {
        const float dx = dec.pos[0] - tracker.origin_pos[slot][0];
        const float dy = dec.pos[1] - tracker.origin_pos[slot][1];
        const float dz = dec.pos[2] - tracker.origin_pos[slot][2];
        const float disp2 = dx * dx + dy * dy + dz * dz;
        const float up_dot =
            dec.have_basis
                ? (dec.ry[0] * tracker.origin_up[slot][0] + dec.ry[1] * tracker.origin_up[slot][1] +
                   dec.ry[2] * tracker.origin_up[slot][2])
                : 1.0f;
        if (disp2 > 0.04f || up_dot < 0.985f) {
          tracker.broken_confirmed[slot] = 1u;
          newly_broken = true;
        }
      }
      if (!tracker.broken_confirmed[slot]) continue;

      if (dec.static_oid < Fh2WorldOidsLayout::kMaxOids) {
        tracker.active_broken_oids.push_back(dec.static_oid);
        tracker.active_broken_oids_hash ^= uint64_t(dec.static_oid);
        tracker.active_broken_oids_hash *= 1099511628211ull;
      }
      if (newly_broken && !fired_break_audio) {
        fired_break_audio = true;
        lavender_shift::native_audio::forzatech_audio_bridge::TriggerCollision(
            16.0f, dec.pos, false, true, -1, nullptr);
      }

      float quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      if (dec.have_basis) BasisRowsToQuat(dec.rx, dec.ry, dec.rz, quat);
      ShiftSmashableBodyState& sb = out.smashable_bodies[out.smashable_body_count++];
      BuildAuthoritativeSmashableBody(dec, quat, tracker.origin_pos[slot], sb);
    }
    tracker.prev_mask[w] = bits;
  }
}

// Reads FH2 TU2 CPVSManager ([0x83598610]) -> CTrackPresentation (g_pvs_manager - 55384,
// self-checked via [scene + 44124] == g_pvs_manager) + Route-Tag Filter (scene + 3088, 9461 slots)
// to collect every hidden OID (([oid_rec + 0] & 1) || (zone_refcount != 0 && ([inst + 8] & 1))),
// merged with live broken CWorldCollObjMan static OIDs, and sets SHIFT_FRAME_FLAG_AUTH_WORLD_OIDS.
void ProbeGuestHiddenWorldOids(rex::memory::Memory* mem, uint64_t seq, uint32_t game_mode,
                               uint32_t track_id, const GuestSmashableTracker& smash_tracker,
                               GuestHiddenWorldOidCache& cache, SceneSnapshot& out) {
  out.hidden_world_oid_count = 0u;
  out.hidden_world_oids_hash = 0u;
  out.pvs_oid_total = 0u;
  out.pvs_visible_count = 0u;
  out.pvs_route_tag_count = 0u;
  if (!mem || out.is_showroom) return;
  if (!GuestReadable(mem, Fh2WorldOidsLayout::kPvsManagerGlobal, 4u)) return;
  const uint32_t g_pvs_manager = ReadBeU32(mem, Fh2WorldOidsLayout::kPvsManagerGlobal);
  if (g_pvs_manager < 0x10000u + Fh2WorldOidsLayout::kPvsManagerOfsInScene) return;
  const uint32_t scene = g_pvs_manager - Fh2WorldOidsLayout::kPvsManagerOfsInScene;

  const bool cache_matches =
      ValidateFh2WorldOidsForFrame(cache.snap, scene, track_id, game_mode, out.is_showroom);
  const bool need_scan = !cache_matches ||
                         smash_tracker.active_broken_oids_hash != cache.last_broken_oids_hash ||
                         (seq - cache.last_scan_seq) >= 60u;
  if (need_scan) {
    cache.snap = {};
    if (GuestReadable(mem, scene + Fh2WorldOidsLayout::kScenePvsBackPtrOfs, 4u) &&
        GuestReadable(mem, scene + Fh2WorldOidsLayout::kSceneInstArrayData, 8u) &&
        GuestReadable(mem, scene + Fh2WorldOidsLayout::kSceneRouteTagFilterOfs +
                               Fh2WorldOidsLayout::kRouteTagOidCountOfs,
                      4u) &&
        GuestReadable(mem, g_pvs_manager + Fh2WorldOidsLayout::kPvsOidRecordsOfs, 4u)) {
      const uint32_t back_ptr = ReadBeU32(mem, scene + Fh2WorldOidsLayout::kScenePvsBackPtrOfs);
      const uint32_t inst_data = ReadBeU32(mem, scene + Fh2WorldOidsLayout::kSceneInstArrayData);
      const uint32_t inst_count = ReadBeU32(mem, scene + Fh2WorldOidsLayout::kSceneInstArrayCount);
      const uint32_t route_tag_count = ReadBeU32(
          mem,
          scene + Fh2WorldOidsLayout::kSceneRouteTagFilterOfs + Fh2WorldOidsLayout::kRouteTagOidCountOfs);
      uint32_t oid_count = 0u;
      if (ValidateScenePvsHeader(g_pvs_manager, back_ptr, inst_data, inst_count, route_tag_count,
                                 oid_count)) {
        const uint32_t oid_arr =
            ReadGuestPtr(mem, g_pvs_manager + Fh2WorldOidsLayout::kPvsOidRecordsOfs,
                         oid_count * Fh2WorldOidsLayout::kPvsOidRecordStride);
        if (oid_arr != 0u && GuestReadable(mem, inst_data, oid_count * 4u)) {
          const auto* oid_base = mem->TranslateVirtual<const uint8_t*>(oid_arr);
          const auto* inst_base = mem->TranslateVirtual<const uint8_t*>(inst_data);
          auto read_inst_flags = [mem](uint32_t inst, uint32_t& out_flags) -> bool {
            if (!GuestReadable(mem, inst + Fh2WorldOidsLayout::kRenderInstFlagsOfs, 4u)) {
              return false;
            }
            out_flags = ReadBeU32(mem, inst + Fh2WorldOidsLayout::kRenderInstFlagsOfs);
            return true;
          };
          if (ExtractFh2PvsHiddenOids(oid_base, inst_base, oid_count,
                                      smash_tracker.active_broken_oids,
                                      SceneSnapshot::kMaxHiddenWorldOids, read_inst_flags,
                                      cache.snap.hidden_oids, cache.snap.hash)) {
            cache.snap.valid = true;
            cache.snap.scene_addr = scene;
            cache.snap.track_id = track_id;
            cache.snap.game_mode = game_mode;
            cache.snap.oid_total = oid_count;
            cache.snap.route_tag_count = route_tag_count;
            if (GuestReadable(mem, g_pvs_manager + Fh2WorldOidsLayout::kPvsVisibleOidCountOfs, 2u)) {
              const auto* vp = mem->TranslateVirtual<const uint8_t*>(
                  g_pvs_manager + Fh2WorldOidsLayout::kPvsVisibleOidCountOfs);
              cache.snap.visible_count = world_oids_detail::ReadBeU16Bytes(vp);
            }
            static uint32_t s_logged_scene = 0u;
            static uint32_t s_logged_hidden = UINT32_MAX;
            const uint32_t cur_hidden = uint32_t(cache.snap.hidden_oids.size());
            if (s_logged_scene != scene || s_logged_hidden != cur_hidden) {
              s_logged_scene = scene;
              s_logged_hidden = cur_hidden;
              REXLOG_INFO(
                  "forzatech_bridge: ProbeGuestHiddenWorldOids scene=0x{:08X} pvs=0x{:08X} "
                  "oids={} vis={} route_tags={} hidden={} broken={} hash=0x{:016X}",
                  scene, g_pvs_manager, oid_count, cache.snap.visible_count, route_tag_count,
                  cur_hidden, smash_tracker.active_broken_oids.size(), cache.snap.hash);
            }
          }
        }
      } else {
        static uint32_t s_last_reject_scene = 0u;
        if (s_last_reject_scene != scene) {
          s_last_reject_scene = scene;
          REXLOG_WARN(
              "forzatech_bridge: ProbeGuestHiddenWorldOids rejected scene=0x{:08X} pvs=0x{:08X} "
              "back=0x{:08X} inst_data=0x{:08X} inst_count={} route_tags={}",
              scene, g_pvs_manager, back_ptr, inst_data, inst_count, route_tag_count);
        }
      }
    }
    cache.last_scan_seq = seq;
    cache.last_broken_oids_hash = smash_tracker.active_broken_oids_hash;
  }
  if (!ValidateFh2WorldOidsForFrame(cache.snap, scene, track_id, game_mode, out.is_showroom)) {
    return;
  }
  out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_WORLD_OIDS;
  out.pvs_oid_total = cache.snap.oid_total;
  out.pvs_visible_count = cache.snap.visible_count;
  out.pvs_route_tag_count = cache.snap.route_tag_count;
  out.hidden_world_oids_hash = cache.snap.hash;
  out.hidden_world_oid_count = std::min<uint32_t>(uint32_t(cache.snap.hidden_oids.size()),
                                                  SceneSnapshot::kMaxHiddenWorldOids);
  if (out.hidden_world_oid_count > 0u) {
    std::memcpy(out.hidden_world_oids, cache.snap.hidden_oids.data(),
                out.hidden_world_oid_count * sizeof(uint32_t));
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

void ReadBeMat4(rex::memory::Memory* mem, uint32_t addr, float out[16]) {
  for (uint32_t i = 0u; i < 16u; ++i) {
    out[i] = ReadBeF32(mem, addr + i * 4u);
  }
}

void MulRowMat4(const float a[16], const float b[16], float out[16]) {
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] +
                       a[r * 4 + 2] * b[2 * 4 + c] + a[r * 4 + 3] * b[3 * 4 + c];
    }
  }
}

bool ReadPgeoStemFromRuntimeObj(rex::memory::Memory* mem, uint32_t pgeo, char* out_stem,
                                size_t out_size) {
  if (!out_stem || out_size < 2u) return false;
  out_stem[0] = '\0';
  const uint32_t hdr = ReadGuestPtr(mem, pgeo + Fh2VfxL5Layout::kPgeoHdrOfs, 0x60u);
  if (!hdr) return false;
  const uint32_t magic = ReadBeU32(mem, hdr);
  if (magic != Fh2VfxL5Layout::kOegpMagicBe && magic != Fh2VfxL5Layout::kOegpMagicSwapped) {
    return false;
  }
  const uint32_t name_field = ReadBeU32(mem, hdr + Fh2VfxL5Layout::kOegpNameFieldOfs);
  uint32_t str_addr = 0u;
  uint32_t max_len = uint32_t(std::min<size_t>(out_size - 1u, 127u));
  if (name_field >= 0x10000u && GuestReadable(mem, name_field, 1u)) {
    str_addr = name_field;
  } else if (name_field > 0u && name_field < 128u) {
    const uint32_t off = (ReadBeU32(mem, hdr + 0x58u) != 0u) ? 0x98u : 0x60u;
    if (GuestReadable(mem, hdr + off, name_field)) {
      str_addr = hdr + off;
      max_len = std::min(max_len, name_field);
    }
  }
  if (!str_addr) return false;
  const auto* src = mem->TranslateVirtual<const char*>(str_addr);
  size_t n = 0u;
  for (; n < max_len; ++n) {
    if (!GuestReadable(mem, str_addr + uint32_t(n), 1u)) break;
    const unsigned char c = static_cast<unsigned char>(src[n]);
    if (c == 0u) break;
    if (c < 0x20u || c > 0x7Eu) {
      out_stem[0] = '\0';
      return false;
    }
    out_stem[n] = static_cast<char>(c);
  }
  out_stem[n] = '\0';
  return n > 0u;
}

struct CachedBonePalette {
  uint64_t last_seq = 0u;
  std::vector<ShiftAnimBone32> bones;
};

using AnimBoneFallbackMap = std::unordered_map<uint64_t, CachedBonePalette>;

uint32_t EmitRuntimeAnimSceneMeshes(rex::memory::Memory* mem, uint32_t rt_obj,
                                    const float m_scene[16], const char* obj_name, float anim_t,
                                    uint64_t frame_seq,
                                    std::vector<ShiftAnimatedObjectState>& out_anims,
                                    std::vector<ShiftAnimBone32>& out_bones,
                                    AnimBoneFallbackMap* bone_fallback = nullptr) {
  if (!mem || !rt_obj || !obj_name || !*obj_name) return 0u;
  const uint32_t slot = ReadBeU32(mem, rt_obj + 44u);
  if (slot >= 3u) return 0u;
  const uint32_t model_hdr = ReadGuestPtr(mem, rt_obj + 0u, 72u);
  if (!model_hdr) return 0u;
  const uint32_t n_objs = ReadBeU32(mem, model_hdr + 60u);
  if (n_objs == 0u || n_objs > 256u) return 0u;
  const uint32_t obj_arr = ReadGuestPtr(mem, model_hdr + 64u, n_objs * 60u);
  const uint32_t rt_obj_arr = ReadGuestPtr(mem, rt_obj + 8u, n_objs * 100u);
  if (!obj_arr || !rt_obj_arr) return 0u;

  bool bucket_has_meshes[3] = {false, false, false};
  for (uint32_t oi = 0u; oi < n_objs; ++oi) {
    for (uint32_t bi = 0u; bi < 3u; ++bi) {
      const uint32_t nm = ReadBeU32(mem, obj_arr + oi * 60u + bi * 16u + 20u);
      if (nm > 0u && nm <= 256u) bucket_has_meshes[bi] = true;
    }
  }
  const uint32_t emit_bi = bucket_has_meshes[0] ? 0u : (bucket_has_meshes[1] ? 1u : 2u);

  uint32_t group_idx = 0u;
  uint32_t emitted = 0u;
  const uint32_t render_slot = ReadBeU32(mem, rt_obj + 48u);
  for (uint32_t oi = 0u; oi < n_objs; ++oi) {
    uint32_t obj_bone_off = 0u;
    uint32_t obj_bone_count = 0u;
    const uint32_t rt_entry = rt_obj_arr + oi * 100u;
    const uint32_t wrapper = ReadGuestPtr(mem, rt_entry + 0u, 88u);
    if (wrapper && ReadU8(mem, wrapper + 84u) != 0u) {
      const uint32_t try_slots[2] = {(render_slot < 3u) ? render_slot : slot, slot};
      for (uint32_t si = 0u; si < 2u && obj_bone_count == 0u; ++si) {
        const uint32_t bs = try_slots[si];
        if (bs >= 3u) continue;
        const uint32_t bc = ReadBeU32(mem, rt_entry + 24u + bs * 8u);
        if (bc == 0u) continue;
        if (bc > 512u || out_bones.size() + bc > SceneSnapshot::kMaxAnimBones) {
          static uint32_t s_bone_cap_warns = 0u;
          if (s_bone_cap_warns < 8u) {
            ++s_bone_cap_warns;
            REXLOG_WARN("ForzaTech skinned pgeo '{}' bone budget exceeded (bc={}, used={}/{})",
                        obj_name ? obj_name : "?", bc, out_bones.size(),
                        SceneSnapshot::kMaxAnimBones);
          }
          continue;
        }
        const uint32_t bptr = ReadGuestPtr(mem, rt_entry + 28u + bs * 8u, bc * 32u);
        if (!bptr) continue;
        const uint8_t* raw_bones = mem->TranslateVirtual<const uint8_t*>(bptr);
        const uint32_t dst_off = uint32_t(out_bones.size());
        bool bones_ok = true;
        std::vector<ShiftAnimBone32> tmp_bones(bc);
        for (uint32_t bi = 0u; bi < bc; ++bi) {
          const uint8_t* sb = raw_bones + size_t(bi) * 32u;
          ShiftAnimBone32& db = tmp_bones[bi];
          for (int k = 0; k < 3; ++k) {
            db.trans[k] = Fh2ReadBeF32(sb + size_t(k) * 4u);
            if (!std::isfinite(db.trans[k])) bones_ok = false;
          }
          for (int k = 0; k < 9; ++k) {
            db.rot_f16[k] = Fh2ReadBeU16(sb + 12u + size_t(k) * 2u);
          }
          db.pad = 0u;
        }
        if (bones_ok) {
          out_bones.insert(out_bones.end(), tmp_bones.begin(), tmp_bones.end());
          obj_bone_off = dst_off;
          obj_bone_count = bc;
          if (bone_fallback) {
            const uint64_t bkey = (uint64_t(rt_obj) << 16u) | uint64_t(oi & 0xFFFFu);
            auto& ent = (*bone_fallback)[bkey];
            ent.last_seq = frame_seq;
            ent.bones = std::move(tmp_bones);
          }
        }
      }
      // 2-frame last-valid bone palette fallback during guest ring-slot flips (bc == 0)
      // so skinned rigs never flash invisible or drop to bind-pose.
      if (obj_bone_count == 0u && bone_fallback) {
        const uint64_t bkey = (uint64_t(rt_obj) << 16u) | uint64_t(oi & 0xFFFFu);
        if (const auto it = bone_fallback->find(bkey); it != bone_fallback->end()) {
          const uint32_t bc = uint32_t(it->second.bones.size());
          if (bc > 0u && frame_seq >= it->second.last_seq &&
              (frame_seq - it->second.last_seq) <= 2u &&
              out_bones.size() + bc <= SceneSnapshot::kMaxAnimBones) {
            const uint32_t dst_off = uint32_t(out_bones.size());
            out_bones.insert(out_bones.end(), it->second.bones.begin(), it->second.bones.end());
            obj_bone_off = dst_off;
            obj_bone_count = bc;
          }
        }
      }
    }

    for (uint32_t bi = 0u; bi < 3u; ++bi) {
      const uint32_t n_meshes = ReadBeU32(mem, obj_arr + oi * 60u + bi * 16u + 20u);
      if (n_meshes == 0u || n_meshes > 256u) continue;
      const uint32_t mesh_desc_arr =
          ReadGuestPtr(mem, obj_arr + oi * 60u + bi * 16u + 24u, n_meshes * 68u);
      const uint32_t mesh_rt_arr =
          ReadGuestPtr(mem, rt_obj_arr + oi * 100u + 12u + bi * 4u, n_meshes * 416u);
      if (!mesh_desc_arr || !mesh_rt_arr) continue;

      for (uint32_t m = 0u; m < n_meshes; ++m) {
        const uint32_t nv = ReadBeU32(mem, mesh_desc_arr + m * 68u + 4u);
        const uint32_t ni = ReadBeU32(mem, mesh_desc_arr + m * 68u + 8u);
        if (nv == 0u || ni == 0u) continue;
        const uint32_t cur_group = group_idx++;
        if (bi != emit_bi) continue;
        if (out_anims.size() >= SceneSnapshot::kMaxAnimatedObjects) continue;

        const uint32_t vfmt = ReadBeU32(mem, mesh_desc_arr + m * 68u + 64u);
        const bool mesh_is_skinned = (vfmt <= 3u);
        float m_world[16]{};
        if (mesh_is_skinned) {
          if (obj_bone_count == 0u) continue;  // Never downgrade skinned pgeo to static T-pose.
          std::memcpy(m_world, m_scene, sizeof(m_world));
        } else {
          float m_comp[16]{};
          ReadBeMat4(mem, mesh_rt_arr + m * 416u + 16u + slot * 64u, m_comp);
          MulRowMat4(m_comp, m_scene, m_world);
        }
        ShiftAnimatedObjectState ao{};
        if (!BuildFh2AnimObjectState(rt_obj, m_world, obj_name, uint16_t(cur_group), anim_t,
                                     mesh_is_skinned, obj_bone_off, uint16_t(obj_bone_count), ao)) {
          continue;
        }
        float rx[3] = {ao.basis_3x3[0], ao.basis_3x3[1], ao.basis_3x3[2]};
        float ry[3] = {ao.basis_3x3[3], ao.basis_3x3[4], ao.basis_3x3[5]};
        float rz[3] = {ao.basis_3x3[6], ao.basis_3x3[7], ao.basis_3x3[8]};
        const float sx = std::sqrt(rx[0] * rx[0] + rx[1] * rx[1] + rx[2] * rx[2]);
        const float sy = std::sqrt(ry[0] * ry[0] + ry[1] * ry[1] + ry[2] * ry[2]);
        const float sz = std::sqrt(rz[0] * rz[0] + rz[1] * rz[1] + rz[2] * rz[2]);
        if (sx > 1e-4f) { rx[0] /= sx; rx[1] /= sx; rx[2] /= sx; }
        if (sy > 1e-4f) { ry[0] /= sy; ry[1] /= sy; ry[2] /= sy; }
        if (sz > 1e-4f) { rz[0] /= sz; rz[1] /= sz; rz[2] /= sz; }
        BasisRowsToQuat(rx, ry, rz, ao.quat);
        out_anims.push_back(ao);
        ++emitted;
      }
    }
  }
  return emitted;
}

struct WorldAnimProbeCache {
  bool crowd_valid = false;
  uint64_t last_crowd_ns = 0u;
  double last_crowd_x = 0.0;
  double last_crowd_z = 0.0;
  uint32_t last_crowd_track = 0u;
  uint32_t last_crowd_mode = 0u;
  uint8_t last_show_extra_crowds = 0u;
  uint64_t cached_crowd_hash = 0u;
  std::shared_ptr<const std::vector<ShiftCrowdSpectatorState>> cached_crowds;

  bool anim_valid = false;
  uint64_t last_anim_ns = 0u;
  double last_anim_x = 0.0;
  double last_anim_z = 0.0;
  uint32_t last_anim_track = 0u;
  uint32_t last_anim_mode = 0u;
  uint32_t last_skip_airborne = 0u;
  std::shared_ptr<const std::vector<ShiftAnimatedObjectState>> cached_anims;
  std::shared_ptr<const std::vector<ShiftAnimBone32>> cached_anim_bones;
  AnimBoneFallbackMap bone_fallbacks;
};

// Verified TU2 CSceneManager (0x83422218) -> view_head (+416) -> CTrackPresentation (scene_ctx):
//   +2956/+2960 static .pgeo tile vector (20 B stride, +80 vs FH1)
//   +2996       dynamic animated-object handle std::list sentinel (+80 vs FH1)
// Emits 100% guest-authoritative kind-3 crowds, kind-4 animated objects, and kind-5 animated scenes
// (including real guest Air Display Team / Fighter Jet showcases — zero fabricated actors).
void ProbeWorldAnimatedScenes(rex::memory::Memory* mem, double focus_x, double focus_z,
                              WorldAnimProbeCache& cache, SceneSnapshot& out) {
  out.animated_objects_ptr.reset();
  out.animated_object_count = 0u;
  out.anim_bones_ptr.reset();
  out.anim_bone_count = 0u;
  out.crowd_spectators_ptr.reset();
  out.crowd_spectator_count = 0u;
  out.crowd_layout_hash = 0u;
  if (!mem) return;
  const uint32_t mgr = ReadGuestPtr(mem, Fh2VfxL5Layout::kSceneManagerGlobal, 464u);
  if (!mgr) return;
  const uint32_t view_head = ReadGuestPtr(mem, mgr + Fh2VfxL5Layout::kSceneMgrViewHeadOfs, 20u);
  if (!view_head) return;

  out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_ANIM_PGEO | SHIFT_FRAME_FLAG_AUTH_CROWDS;

  const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count());
  const bool show_extra_crowds = (out.game_mode == 3u || out.game_mode == 18u);
  const uint8_t show_extra_byte = show_extra_crowds ? 1u : 0u;
  const bool refresh_crowds = ShouldRefreshCrowdProbe(
      cache.crowd_valid, now_ns, cache.last_crowd_ns, focus_x, focus_z, cache.last_crowd_x,
      cache.last_crowd_z, out.track_id, cache.last_crowd_track, out.game_mode,
      cache.last_crowd_mode, show_extra_byte, cache.last_show_extra_crowds, out.is_showroom);
  const bool refresh_anims = ShouldRefreshAnimSceneProbe(
      cache.anim_valid, now_ns, cache.last_anim_ns, focus_x, focus_z, cache.last_anim_x,
      cache.last_anim_z, out.track_id, cache.last_anim_track, out.game_mode, cache.last_anim_mode,
      0u, cache.last_skip_airborne, out.is_showroom);

  // Fast path: on intermediate 144 Hz frames where both 33 Hz crowds and 71 Hz
  // animated scenes are still fresh, reuse immutable shared_ptr snapshots (0 B copied).
  if (!refresh_crowds && !refresh_anims) {
    out.crowd_spectators_ptr = cache.cached_crowds;
    out.crowd_spectator_count = cache.cached_crowds ? uint32_t(cache.cached_crowds->size()) : 0u;
    out.crowd_layout_hash = cache.cached_crowd_hash;
    out.animated_objects_ptr = cache.cached_anims;
    out.animated_object_count = cache.cached_anims ? uint32_t(cache.cached_anims->size()) : 0u;
    out.anim_bones_ptr = cache.cached_anim_bones;
    out.anim_bone_count = cache.cached_anim_bones ? uint32_t(cache.cached_anim_bones->size()) : 0u;
    return;
  }

  auto built_crowds = refresh_crowds ? std::make_shared<std::vector<ShiftCrowdSpectatorState>>() : nullptr;
  auto built_anims = refresh_anims ? std::make_shared<std::vector<ShiftAnimatedObjectState>>() : nullptr;
  auto built_bones = refresh_anims ? std::make_shared<std::vector<ShiftAnimBone32>>() : nullptr;
  if (built_crowds && cache.cached_crowds) built_crowds->reserve(cache.cached_crowds->size());
  if (built_anims && cache.cached_anims) built_anims->reserve(cache.cached_anims->size());
  if (built_bones && cache.cached_anim_bones) built_bones->reserve(cache.cached_anim_bones->size());

  constexpr double kMaxDist2 = 1100.0 * 1100.0;
  constexpr double kCrowdMaxDist = 420.0;
  constexpr double kCrowdMaxDist2 = kCrowdMaxDist * kCrowdMaxDist;
  uint64_t crowd_hash = 14695981039346656037ull;
  auto hash_mix = [&](uint64_t v) {
    crowd_hash ^= v;
    crowd_hash *= 1099511628211ull;
  };

  std::array<uint32_t, 2048> seen_scenes{};
  auto mark_seen = [&](uint32_t ptr) -> bool {
    if (!ptr) return false;
    size_t idx =
        (size_t(ptr) ^ (size_t(ptr) >> 11) ^ (size_t(ptr) >> 20)) & (seen_scenes.size() - 1u);
    for (size_t probe = 0u; probe < 16u; ++probe) {
      uint32_t& slot = seen_scenes[(idx + probe) & (seen_scenes.size() - 1u)];
      if (slot == ptr) return false;
      if (slot == 0u) {
        slot = ptr;
        return true;
      }
    }
    return false;
  };

  auto emit_kind3_crowd = [&](uint32_t crowd_pgeo, uint32_t hdr) {
    if (!built_crowds || !mark_seen(crowd_pgeo) ||
        built_crowds->size() >= SceneSnapshot::kMaxCrowdSpectators) {
      return;
    }
    const uint32_t route_tagged = hdr ? ReadBeU32(mem, hdr + Fh2VfxL5Layout::kOegpRouteTaggedOfs) : 0u;
    if (!IsFh2CrowdTileVisible(
            ReadBeU32(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoStateOfs),
            ReadU8(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoActiveOfs),
            ReadBeU32(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoRefCountOfs),
            ReadU8(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoVisibleOfs),
            ReadU8(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoEnabledOfs),
            ReadU8(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoHiddenOfs),
            ReadU8(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoForceHiddenOfs), route_tagged,
            ReadU8(mem, crowd_pgeo + Fh2VfxL5Layout::kPgeoRouteVisibleOfs))) {
      return;
    }
    const uint32_t data = ReadGuestPtr(mem, crowd_pgeo + Fh2VfxL5Layout::kCrowdDataOfs, 48u);
    if (!data) return;
    const float bmin[3] = {ReadBeF32(mem, data + 0u), ReadBeF32(mem, data + 4u),
                           ReadBeF32(mem, data + 8u)};
    const float bmax[3] = {ReadBeF32(mem, data + 16u), ReadBeF32(mem, data + 20u),
                           ReadBeF32(mem, data + 24u)};
    if (!std::isfinite(bmin[0]) || !std::isfinite(bmax[0]) || !std::isfinite(bmin[2]) ||
        !std::isfinite(bmax[2])) {
      return;
    }
    const double tdx = std::max({0.0, double(std::min(bmin[0], bmax[0])) - focus_x,
                                 focus_x - double(std::max(bmin[0], bmax[0]))});
    const double tdz = std::max({0.0, double(std::min(bmin[2], bmax[2])) - focus_z,
                                 focus_z - double(std::max(bmin[2], bmax[2]))});
    if (tdx * tdx + tdz * tdz > kCrowdMaxDist2) return;

    const uint32_t count = ReadBeU32(mem, data + 32u);
    if (count > 0u && count <= 4096u) {
      const uint32_t rec_ptr = ReadGuestPtr(mem, data + 36u, count * 12u);
      const uint32_t rt_arr = ReadGuestPtr(mem, crowd_pgeo + Fh2VfxL5Layout::kCrowdRtArrOfs, count * 12u);
      const uint8_t* rec_base = rec_ptr ? mem->TranslateVirtual<const uint8_t*>(rec_ptr) : nullptr;
      const uint8_t* rt_base = rt_arr ? mem->TranslateVirtual<const uint8_t*>(rt_arr) : nullptr;
      for (uint32_t j = 0u;
           rec_base && rt_base && j < count &&
           built_crowds->size() < SceneSnapshot::kMaxCrowdSpectators;
           ++j) {
        ShiftCrowdSpectatorState dst{};
        if (!DecodeFh2CrowdSpectator(bmin, bmax, rec_base + size_t(j) * 12u,
                                     rt_base + size_t(j) * 12u, focus_x, focus_z, show_extra_crowds,
                                     kCrowdMaxDist2, dst)) {
          continue;
        }
        built_crowds->push_back(dst);
        hash_mix(uint64_t(std::llround(double(dst.pos[0]) * 16.0)) ^
                 (uint64_t(std::llround(double(dst.pos[2]) * 16.0)) << 24u) ^
                 (uint64_t(dst.crowd_class) << 48u) ^ (uint64_t(dst.model_seed) << 56u));
      }
    }

    const uint32_t walker_count = ReadBeU32(mem, data + 40u);
    if (walker_count > 0u && walker_count <= 256u) {
      const uint32_t walkers =
          ReadGuestPtr(mem, crowd_pgeo + Fh2VfxL5Layout::kCrowdWalkersOfs, walker_count * 80u);
      for (uint32_t w = 0u;
           walkers && w < walker_count &&
           built_crowds->size() < SceneSnapshot::kMaxCrowdSpectators;
           ++w) {
        const uint32_t wp = walkers + w * 80u;
        const float wx = ReadBeF32(mem, wp + 0u);
        const float wy = ReadBeF32(mem, wp + 4u);
        const float wz = ReadBeF32(mem, wp + 8u);
        const float fx = ReadBeF32(mem, wp + 16u);
        const float fz = ReadBeF32(mem, wp + 24u);
        if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz)) continue;
        const double dx = double(wx) - focus_x;
        const double dz = double(wz) - focus_z;
        if (dx * dx + dz * dz > kCrowdMaxDist2) continue;
        ShiftCrowdSpectatorState dst{};
        dst.pos[0] = wx;
        dst.pos[1] = wy;
        dst.pos[2] = wz;
        dst.yaw_rad =
            (std::isfinite(fx) && std::isfinite(fz) && (fx * fx + fz * fz) > 1e-6f)
                ? std::atan2(fx, fz)
                : 0.0f;
        dst.scale = 1.0f;
        dst.crowd_class = 3u;
        dst.model_seed = uint8_t(w & 0xFFu);
        dst.flags = SHIFT_CROWD_FLAG_WALKER;
        built_crowds->push_back(dst);
        hash_mix(uint64_t(std::llround(double(wx) * 16.0)) ^
                 (uint64_t(std::llround(double(wz) * 16.0)) << 24u) ^ (uint64_t(w) << 48u) ^
                 0x57414C4Bull);
      }
    }
  };

  auto emit_kind5_scene = [&](uint32_t scene) {
    if (!built_anims || !built_bones || !mark_seen(scene)) return;
    if (ReadBeU32(mem, scene + Fh2VfxL5Layout::kPgeoStateOfs) != 1u ||
        ReadU8(mem, scene + Fh2VfxL5Layout::kPgeoActiveOfs) == 0u) {
      return;
    }
    if (ReadU8(mem, scene + Fh2VfxL5Layout::kPgeoHiddenOfs) != 0u ||
        ReadU8(mem, scene + Fh2VfxL5Layout::kPgeoForceHiddenOfs) != 0u) {
      return;
    }
    const uint32_t inst_tbl = ReadGuestPtr(mem, scene + Fh2VfxL5Layout::kKind5InstTblOfs, 24u);
    if (!inst_tbl) return;
    const uint32_t dep_arr = ReadGuestPtr(mem, scene + Fh2VfxL5Layout::kPgeoDepsOfs, 4u);
    const uint32_t n_prim = std::min(ReadBeU32(mem, inst_tbl + 0u), 256u);
    const uint32_t prim_desc = (n_prim > 0u) ? ReadGuestPtr(mem, inst_tbl + 16u, n_prim * 128u) : 0u;
    const uint32_t rt_arr =
        (n_prim > 0u) ? ReadGuestPtr(mem, scene + Fh2VfxL5Layout::kKind5RtArrOfs,
                                     n_prim * Fh2VfxL5Layout::kKind5RtArrStride)
                      : 0u;
    for (uint32_t i = 0u; prim_desc && rt_arr && i < n_prim; ++i) {
      if (built_anims->size() >= SceneSnapshot::kMaxAnimatedObjects) return;
      float m_scene[16]{};
      ReadBeMat4(mem, prim_desc + i * 128u, m_scene);
      if (!std::isfinite(m_scene[12]) || !std::isfinite(m_scene[14])) continue;
      const double dx = double(m_scene[12]) - focus_x;
      const double dz = double(m_scene[14]) - focus_z;
      if (dx * dx + dz * dz > kMaxDist2) continue;
      const uint32_t rt_obj =
          ReadGuestPtr(mem, rt_arr + i * Fh2VfxL5Layout::kKind5RtArrStride + 32u, 112u);
      if (!rt_obj) continue;
      const uint32_t dep_idx = ReadBeU32(mem, prim_desc + i * 128u + 64u);
      char stem[96]{};
      if (dep_arr && dep_idx < 256u) {
        const uint32_t dep_pgeo = ReadGuestPtr(mem, dep_arr + dep_idx * 4u, 128u);
        if (dep_pgeo) {
          // Mark kind-4 dependency pgeo as owned by this kind-5 scene so emit_kind4_object
          // never re-emits it a second time with m_ident at world origin [0, 0, 0].
          (void)mark_seen(dep_pgeo);
          ReadPgeoStemFromRuntimeObj(mem, dep_pgeo, stem, sizeof(stem));
        }
      }
      if (stem[0] == '\0') ReadPgeoStemFromRuntimeObj(mem, scene, stem, sizeof(stem));
      if (stem[0] == '\0') continue;
      (void)EmitRuntimeAnimSceneMeshes(mem, rt_obj, m_scene, stem, out.real_time_sec, out.seq,
                                       *built_anims, *built_bones, &cache.bone_fallbacks);
    }

    const uint32_t n_sec = std::min(ReadBeU32(mem, inst_tbl + 4u), 256u);
    const uint32_t sec_desc = (n_sec > 0u) ? ReadGuestPtr(mem, inst_tbl + 20u, n_sec * 64u) : 0u;
    const uint32_t rt_arr2 =
        (n_sec > 0u) ? ReadGuestPtr(mem, scene + Fh2VfxL5Layout::kKind5RtArr2Ofs,
                                    n_sec * Fh2VfxL5Layout::kKind5RtArr2Stride)
                     : 0u;
    for (uint32_t i = 0u; sec_desc && rt_arr2 && i < n_sec; ++i) {
      if (built_anims->size() >= SceneSnapshot::kMaxAnimatedObjects) return;
      const uint32_t rt_obj =
          ReadGuestPtr(mem, rt_arr2 + i * Fh2VfxL5Layout::kKind5RtArr2Stride + 292u, 112u);
      if (!rt_obj) continue;
      const uint32_t slot = ReadBeU32(mem, rt_obj + 44u);
      if (slot >= 3u) continue;
      float m_scene[16]{};
      ReadBeMat4(mem, rt_arr2 + i * Fh2VfxL5Layout::kKind5RtArr2Stride + slot * 112u, m_scene);
      if (!std::isfinite(m_scene[12]) || !std::isfinite(m_scene[14])) continue;
      const double dx = double(m_scene[12]) - focus_x;
      const double dz = double(m_scene[14]) - focus_z;
      if (dx * dx + dz * dz > kMaxDist2) continue;
      const uint32_t dep_idx = ReadBeU32(mem, sec_desc + i * 64u + 8u);
      char stem[96]{};
      if (dep_arr && dep_idx < 256u) {
        const uint32_t dep_pgeo = ReadGuestPtr(mem, dep_arr + dep_idx * 4u, 128u);
        if (dep_pgeo) {
          (void)mark_seen(dep_pgeo);
          ReadPgeoStemFromRuntimeObj(mem, dep_pgeo, stem, sizeof(stem));
        }
      }
      if (stem[0] == '\0') continue;
      (void)EmitRuntimeAnimSceneMeshes(mem, rt_obj, m_scene, stem, out.real_time_sec, out.seq,
                                       *built_anims, *built_bones, &cache.bone_fallbacks);
    }
  };

  auto emit_kind4_object = [&](uint32_t obj_pgeo) {
    if (!built_anims || !built_bones || !mark_seen(obj_pgeo) ||
        built_anims->size() >= SceneSnapshot::kMaxAnimatedObjects) {
      return;
    }
    if (ReadBeU32(mem, obj_pgeo + Fh2VfxL5Layout::kPgeoStateOfs) != 1u ||
        ReadU8(mem, obj_pgeo + Fh2VfxL5Layout::kPgeoActiveOfs) == 0u) {
      return;
    }
    if (ReadU8(mem, obj_pgeo + Fh2VfxL5Layout::kPgeoHiddenOfs) != 0u ||
        ReadU8(mem, obj_pgeo + Fh2VfxL5Layout::kPgeoForceHiddenOfs) != 0u) {
      return;
    }
    char stem[96]{};
    if (!ReadPgeoStemFromRuntimeObj(mem, obj_pgeo, stem, sizeof(stem))) return;
    const uint32_t rt_obj = ReadGuestPtr(mem, obj_pgeo + Fh2VfxL5Layout::kKind4RtObjOfs, 112u);
    if (!rt_obj) return;
    const size_t before_n = built_anims->size();
    float m_ident[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                         0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    (void)EmitRuntimeAnimSceneMeshes(mem, rt_obj, m_ident, stem, out.real_time_sec, out.seq,
                                     *built_anims, *built_bones, &cache.bone_fallbacks);
    // Reject unplaced kind-4 template sub-meshes whose local transforms evaluate near [0,0,0]
    // far outside the active world focus radius.
    if (built_anims->size() > before_n) {
      size_t write_idx = before_n;
      for (size_t k = before_n; k < built_anims->size(); ++k) {
        const double dx = (*built_anims)[k].pos[0] - focus_x;
        const double dz = (*built_anims)[k].pos[2] - focus_z;
        if (dx * dx + dz * dz <= kMaxDist2) {
          if (write_idx != k) (*built_anims)[write_idx] = (*built_anims)[k];
          ++write_idx;
        }
      }
      built_anims->resize(write_idx);
    }
  };

  uint32_t vnode = ReadGuestPtr(mem, view_head + Fh2VfxL5Layout::kViewNodeNextOfs, 20u);
  for (uint32_t vguard = 0u; vnode && vnode != view_head && vguard < 8u; ++vguard) {
    const uint32_t scene_ctx =
        ReadGuestPtr(mem, vnode + Fh2VfxL5Layout::kViewNodeSceneCtxOfs,
                     Fh2VfxL5Layout::kSceneCtxMinReadSize);
    if (scene_ctx) {
      const uint32_t beg = ReadGuestPtr(mem, scene_ctx + Fh2VfxL5Layout::kSceneCtxPgeoTilesBeginOfs,
                                        Fh2VfxL5Layout::kSceneCtxPgeoTileStride);
      const uint32_t end = ReadBeU32(mem, scene_ctx + Fh2VfxL5Layout::kSceneCtxPgeoTilesEndOfs);
      if (beg && end > beg && (end - beg) <= 4096u * Fh2VfxL5Layout::kSceneCtxPgeoTileStride &&
          GuestReadable(mem, beg, end - beg)) {
        const uint32_t count = (end - beg) / Fh2VfxL5Layout::kSceneCtxPgeoTileStride;
        const uint8_t* ent_base = mem->TranslateVirtual<const uint8_t*>(beg);
        for (uint32_t i = 0u; i < count; ++i) {
          const uint8_t* ent = ent_base + size_t(i) * Fh2VfxL5Layout::kSceneCtxPgeoTileStride;
          if (ent[10] == 0u) continue;
          const uint32_t pgeo = Fh2ReadBeU32(ent + 16u);
          if ((pgeo & 3u) != 0u || !pgeo || !GuestReadable(mem, pgeo, 156u)) continue;
          const uint32_t hdr = ReadGuestPtr(mem, pgeo + Fh2VfxL5Layout::kPgeoHdrOfs, 96u);
          if (!hdr) continue;
          const uint32_t kind = ReadBeU32(mem, hdr + Fh2VfxL5Layout::kOegpKindOfs);
          if (refresh_anims && kind == 5u) emit_kind5_scene(pgeo);
          else if (refresh_anims && kind == 4u) emit_kind4_object(pgeo);
          else if (refresh_crowds && kind == 3u) emit_kind3_crowd(pgeo, hdr);
        }
      }
      const uint32_t dhead = ReadGuestPtr(mem, scene_ctx + Fh2VfxL5Layout::kSceneCtxDynAnimHeadOfs, 12u);
      uint32_t dnode = dhead ? ReadGuestPtr(mem, dhead + 0u, 12u) : 0u;
      for (uint32_t dguard = 0u; dnode && dnode != dhead && dguard < 512u; ++dguard) {
        const uint32_t ao_h = ReadGuestPtr(mem, dnode + 8u, 100u);
        const uint32_t ao_kind = ao_h ? ReadBeU32(mem, ao_h + 84u) : 0u;
        if (ao_h && (ao_kind == 5u || ao_kind == 4u || ao_kind == 3u) &&
            ReadU8(mem, ao_h + 92u) == 0u) {
          const uint32_t hwrap = ReadGuestPtr(mem, ao_h + 88u, 12u);
          const uint32_t pgeo = hwrap ? ReadGuestPtr(mem, hwrap + 8u, 156u) : 0u;
          const uint32_t hdr = pgeo ? ReadGuestPtr(mem, pgeo + Fh2VfxL5Layout::kPgeoHdrOfs, 96u) : 0u;
          const uint32_t kind = hdr ? ReadBeU32(mem, hdr + Fh2VfxL5Layout::kOegpKindOfs) : 0u;
          if (refresh_anims && kind == 5u) emit_kind5_scene(pgeo);
          else if (refresh_anims && kind == 4u) emit_kind4_object(pgeo);
          else if (refresh_crowds && kind == 3u) emit_kind3_crowd(pgeo, hdr);
        }
        dnode = ReadGuestPtr(mem, dnode + 0u, 12u);
      }
    }
    vnode = ReadGuestPtr(mem, vnode + Fh2VfxL5Layout::kViewNodeNextOfs, 20u);
  }
  if (refresh_crowds) {
    out.crowd_spectator_count = uint32_t(built_crowds->size());
    out.crowd_layout_hash = crowd_hash ^ (uint64_t(out.crowd_spectator_count) << 32u);
    out.crowd_spectators_ptr = built_crowds;
    cache.crowd_valid = true;
    cache.last_crowd_ns = now_ns;
    cache.last_crowd_x = focus_x;
    cache.last_crowd_z = focus_z;
    cache.last_crowd_track = out.track_id;
    cache.last_crowd_mode = out.game_mode;
    cache.last_show_extra_crowds = show_extra_byte;
    cache.cached_crowd_hash = out.crowd_layout_hash;
    cache.cached_crowds = std::move(built_crowds);
  } else {
    out.crowd_spectators_ptr = cache.cached_crowds;
    out.crowd_spectator_count = cache.cached_crowds ? uint32_t(cache.cached_crowds->size()) : 0u;
    out.crowd_layout_hash = cache.cached_crowd_hash;
  }
  if (refresh_anims) {
    out.animated_object_count = uint32_t(built_anims->size());
    out.anim_bone_count = uint32_t(built_bones->size());
    out.animated_objects_ptr = built_anims;
    out.anim_bones_ptr = built_bones;
    cache.anim_valid = true;
    cache.last_anim_ns = now_ns;
    cache.last_anim_x = focus_x;
    cache.last_anim_z = focus_z;
    cache.last_anim_track = out.track_id;
    cache.last_anim_mode = out.game_mode;
    cache.last_skip_airborne = 0u;
    cache.cached_anims = std::move(built_anims);
    cache.cached_anim_bones = std::move(built_bones);
  } else {
    out.animated_objects_ptr = cache.cached_anims;
    out.animated_object_count = cache.cached_anims ? uint32_t(cache.cached_anims->size()) : 0u;
    out.anim_bones_ptr = cache.cached_anim_bones;
    out.anim_bone_count = cache.cached_anim_bones ? uint32_t(cache.cached_anim_bones->size()) : 0u;
  }
}

struct SkidmarkRingCache {
  bool valid = false;
  uint32_t vb_ptr = 0u;
  uint32_t ib_ptr = 0u;
  uint32_t used_quads = 0u;
  uint32_t ib_read = 0u;
  uint32_t ib_write = 0u;
  uint32_t quad_count = 0u;
  uint64_t layout_hash = 0u;
  std::shared_ptr<const std::vector<ShiftSkidQuadState>> quads;
};

// Verified TU2 CSkidMarks static global at 0x8342D760 (sub_823FB970 / sub_82626570 / sub_82625A40).
void ProbeWorldSkidmarks(rex::memory::Memory* mem, SkidmarkRingCache& cache, SceneSnapshot& out) {
  out.skid_quads_ptr.reset();
  out.skid_quad_count = 0u;
  out.skid_layout_hash = 0u;
  if (!mem) return;
  constexpr uint32_t kSkidBase = Fh2VfxL5Layout::kSkidMarksGlobal;
  if (!GuestReadable(mem, kSkidBase, Fh2VfxL5Layout::kSkidMinReadSize)) return;
  const uint32_t vb_ptr = ReadGuestPtr(
      mem, kSkidBase + Fh2VfxL5Layout::kSkidVbPtrOfs,
      Fh2VfxL5Layout::kSkidMaxVbVerts * Fh2VfxL5Layout::kSkidVbStride);
  const uint32_t ib_ptr = ReadGuestPtr(mem, kSkidBase + Fh2VfxL5Layout::kSkidIbPtrOfs,
                                       Fh2VfxL5Layout::kSkidMaxIbIndices * 2u);
  if (!vb_ptr || !ib_ptr) return;

  out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_SKIDMARKS;
  const uint32_t used_quads = ReadBeU32(mem, kSkidBase + Fh2VfxL5Layout::kSkidUsedQuadsOfs);
  const uint32_t ib_read = ReadBeU32(mem, kSkidBase + Fh2VfxL5Layout::kSkidIbReadOfs);
  const uint32_t ib_write = ReadBeU32(mem, kSkidBase + Fh2VfxL5Layout::kSkidIbWriteOfs);
  if (!ValidateFh2SkidmarkRingHeader(vb_ptr, ib_ptr, used_quads, ib_read, ib_write)) {
    cache.valid = false;
    cache.quads.reset();
    return;
  }
  if (cache.valid && cache.vb_ptr == vb_ptr && cache.ib_ptr == ib_ptr &&
      cache.used_quads == used_quads && cache.ib_read == ib_read && cache.ib_write == ib_write) {
    out.skid_quads_ptr = cache.quads;
    out.skid_quad_count = cache.quad_count;
    out.skid_layout_hash = cache.layout_hash;
    return;
  }

  const uint8_t* vb_host = mem->TranslateVirtual<const uint8_t*>(vb_ptr);
  const uint8_t* ib_host = mem->TranslateVirtual<const uint8_t*>(ib_ptr);
  auto built = std::make_shared<std::vector<ShiftSkidQuadState>>();
  const uint32_t est_quads = (ib_read < ib_write)
                                 ? ((ib_write - ib_read) >> 2u)
                                 : (((Fh2VfxL5Layout::kSkidMaxIbIndices - ib_read) + ib_write) >> 2u);
  built->reserve(std::min(est_quads, SceneSnapshot::kMaxSkidQuads));
  uint64_t h = 14695981039346656037ull;
  auto mix_u32 = [&](uint32_t v) {
    h ^= uint64_t(v);
    h *= 1099511628211ull;
  };
  auto emit_range = [&](uint32_t start_idx, uint32_t end_idx) {
    for (uint32_t idx = start_idx;
         idx + 4u <= end_idx && built->size() < SceneSnapshot::kMaxSkidQuads; idx += 4u) {
      const uint8_t* ib_p = ib_host + size_t(idx) * 2u;
      const uint16_t vi[4] = {
          Fh2ReadBeU16(ib_p + 0u),
          Fh2ReadBeU16(ib_p + 2u),
          Fh2ReadBeU16(ib_p + 4u),
          Fh2ReadBeU16(ib_p + 6u),
      };
      ShiftSkidQuadState q{};
      uint32_t pos0_xor_bits = 0u;
      if (!DecodeFh2SkidQuad(vb_host, vi, q, &pos0_xor_bits)) continue;
      built->push_back(q);
      mix_u32(uint32_t(vi[0]) | (uint32_t(vi[2]) << 16u));
      mix_u32(q.v[0].argb ^ q.v[2].argb);
      mix_u32(pos0_xor_bits);
    }
  };
  if (ib_read < ib_write) {
    emit_range(ib_read, ib_write);
  } else {
    emit_range(ib_read, Fh2VfxL5Layout::kSkidMaxIbIndices);
    if (ib_write > 0u) emit_range(0u, ib_write);
  }
  const uint32_t qcount = uint32_t(built->size());
  out.skid_quad_count = qcount;
  out.skid_layout_hash =
      h ^ (uint64_t(qcount) << 32u) ^ (uint64_t(ib_read) << 16u) ^ uint64_t(ib_write);
  out.skid_quads_ptr = built;
  cache.valid = true;
  cache.vb_ptr = vb_ptr;
  cache.ib_ptr = ib_ptr;
  cache.used_quads = used_quads;
  cache.ib_read = ib_read;
  cache.ib_write = ib_write;
  cache.quad_count = qcount;
  cache.layout_hash = out.skid_layout_hash;
  cache.quads = std::move(built);
}

// Verified TU2 CParticleManagerComponent -> embedded CParticleSystemManagerNew (+16) ->
// emitter map (+8036) -> CParticleEmitter -> 64 B CParticle ring buffer.
// Observed live from sub_82E97368 (r4 = comp + 16) and sub_82F76C00 (r30 = comp),
// cleared on sub_82F768E8 (~CParticleManagerComponent).
void ProbeWorldParticles(rex::memory::Memory* mem, SceneSnapshot& out) {
  out.particle_emitters.clear();
  out.particle_emitter_count = 0u;
  out.particles.clear();
  out.particle_count = 0u;
  out.particle_layout_hash = 0u;
  if (!mem) return;

  const uint32_t observed_pmgr = g_observed_particle_mgr.load(std::memory_order_acquire);
  if (observed_pmgr < 0x10010u ||
      !GuestReadable(mem, observed_pmgr - Fh2VfxL5Layout::kParticleMgrEmbeddedOfs,
                     Fh2VfxL5Layout::kParticleCompSize)) {
    return;
  }
  const uint32_t cand_vt =
      ReadBeU32(mem, observed_pmgr - Fh2VfxL5Layout::kParticleMgrEmbeddedOfs);
  uint32_t comp = 0u;
  if (!ValidateFh2ObservedParticleMgr(observed_pmgr, cand_vt, comp)) {
    uint32_t expected = observed_pmgr;
    g_observed_particle_mgr.compare_exchange_strong(expected, 0u, std::memory_order_acq_rel);
    return;
  }
  const uint32_t pmgr = comp + Fh2VfxL5Layout::kParticleMgrEmbeddedOfs;
  out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_PARTICLES;

  const uint32_t em_head = ReadGuestPtr(mem, pmgr + Fh2VfxL5Layout::kParticleEmitterMapHeadOfs, 48u);
  if (!em_head) return;
  const uint32_t em_root = ReadGuestPtr(mem, em_head + 4u, 48u);
  if (!em_root || em_root == em_head) return;

  uint64_t h = 14695981039346656037ull;
  auto mix = [&](uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
  };

  uint32_t stack[128]{};
  uint32_t sp = 0u;
  stack[sp++] = em_root;
  for (uint32_t guard = 0u; sp > 0u && guard < 512u; ++guard) {
    const uint32_t node = stack[--sp];
    if (!node || node == em_head || ReadU8(mem, node + 45u) != 0u) continue;
    const uint32_t r = ReadGuestPtr(mem, node + 8u, 48u);
    const uint32_t l = ReadGuestPtr(mem, node + 0u, 48u);
    if (r && r != em_head && sp < 128u) stack[sp++] = r;
    if (l && l != em_head && sp < 128u) stack[sp++] = l;

    if (out.particle_emitters.size() >= SceneSnapshot::kMaxParticleEmitters ||
        out.particles.size() >= SceneSnapshot::kMaxParticles) {
      continue;
    }
    const uint32_t em = ReadGuestPtr(mem, node + 40u, 624u);
    if (!em) continue;
    const uint32_t def_ptr = ReadGuestPtr(mem, em + Fh2VfxL5Layout::kParticleEmitterDefOfs, 4u);
    const uint32_t data_ptr = ReadBeU32(mem, em + Fh2VfxL5Layout::kParticleEmitterDataOfs);
    const uint32_t rb_head = ReadBeU32(mem, em + Fh2VfxL5Layout::kParticleEmitterHeadOfs);
    const uint32_t rb_cap = ReadBeU32(mem, em + Fh2VfxL5Layout::kParticleEmitterCapOfs);
    const uint32_t rb_count = ReadBeU32(mem, em + Fh2VfxL5Layout::kParticleEmitterCountOfs);
    if (!ShouldProbeFh2ParticleEmitter(def_ptr, data_ptr, rb_cap, rb_count)) continue;
    if (!GuestReadable(mem, data_ptr, rb_cap * Fh2VfxL5Layout::kParticleStride)) continue;

    char raw_name[48]{};
    ReadGuestMsvcString(mem, node + 12u, raw_name, sizeof(raw_name));
    char eff_name[48]{};
    if (!NormalizeFh2ParticleEffectName(raw_name, eff_name, sizeof(eff_name))) continue;

    const uint32_t first_p = uint32_t(out.particles.size());
    const uint32_t n_check = std::min(rb_count, rb_cap);
    const uint8_t* p_base = mem->TranslateVirtual<const uint8_t*>(data_ptr);
    for (uint32_t i = 0u; i < n_check && out.particles.size() < SceneSnapshot::kMaxParticles; ++i) {
      const uint32_t slot = (rb_head + i) % rb_cap;
      ShiftParticleState ps{};
      if (!DecodeFh2Particle(p_base + size_t(slot) * Fh2VfxL5Layout::kParticleStride, ps)) continue;
      out.particles.push_back(ps);
      mix(uint64_t(std::llround(double(ps.pos[0]) * 16.0)));
      mix(uint64_t(std::llround(double(ps.age_sec) * 256.0)));
    }
    const uint32_t emitted = uint32_t(out.particles.size()) - first_p;
    if (emitted > 0u) {
      ShiftParticleEmitterState es{};
      std::memcpy(es.effect_name, eff_name, sizeof(es.effect_name));
      es.first_particle = first_p;
      es.particle_count = emitted;
      float world_mat[16]{};
      ReadBeMat4(mem, em + Fh2VfxL5Layout::kParticleEmitterWorldMatOfs, world_mat);
      if (IsFh2EmitterLocalSpaceMat4(world_mat)) {
        es.flags |= SHIFT_PARTICLE_EMITTER_LOCAL_SPACE;
        std::memcpy(es.world_mat, world_mat, sizeof(es.world_mat));
      }
      out.particle_emitters.push_back(es);
      mix(uint64_t(emitted) | (uint64_t(first_p) << 16u));
    }
  }
  out.particle_emitter_count = uint32_t(out.particle_emitters.size());
  out.particle_count = uint32_t(out.particles.size());
  out.particle_layout_hash = h ^ (uint64_t(out.particle_count) << 32u) ^
                             (uint64_t(out.particle_emitter_count) << 16u);
}

bool IsTemporalUpscalerActive() {
  const std::string eff = rex::cvar::GetFlagByName("present_effect");
  return eff == "dlss" || eff == "fsr2" || eff == "fsr3" || eff == "fsr4" || eff == "xess" ||
         eff == "sgsr2" || eff == "taa";
}

bool IsAnyFrameGenActive() {
  const std::string fg = rex::cvar::GetFlagByName("present_frame_gen");
  return !fg.empty() && fg != "off" && fg != "none" && fg != "0";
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

NativeFrameSizing ComputeInitialPrewarmSizing() {
  const uint32_t tw = REXCVAR_GET(lavender_native_target_width);
  const uint32_t th = REXCVAR_GET(lavender_native_target_height);
  const auto sx_str = rex::cvar::GetFlagByName("draw_resolution_scale_x");
  const auto sy_str = rex::cvar::GetFlagByName("draw_resolution_scale_y");
  const uint32_t sx = std::clamp(sx_str.empty() ? 1u : uint32_t(std::atoi(sx_str.c_str())), 1u, 3u);
  const uint32_t sy = std::clamp(sy_str.empty() ? 1u : uint32_t(std::atoi(sy_str.c_str())), 1u, 3u);
  rex::system::NativePreSwapRequest fake_req{};
  fake_req.width = (tw >= 640u && th >= 360u) ? tw : (1280u * sx);
  fake_req.height = (tw >= 640u && th >= 360u) ? th : (720u * sy);
  fake_req.display_surface_width = fake_req.width;
  fake_req.display_surface_height = fake_req.height;
  return ComputeNativeFrameSizing(fake_req, REXCVAR_GET(lavender_native_renderer_compare));
}

uint32_t EffectiveNativeMsaa() {
  if (IsTemporalUpscalerActive()) {
    return 1u;  // Temporal upscaler (DLSS / FSR 2 / FSR 3 / TAA) owns anti-aliasing.
  }
  const uint32_t raw_msaa = REXCVAR_GET(lavender_native_renderer_msaa);
  const uint32_t live_h = g_native_live_render_h.load(std::memory_order_relaxed);
  uint32_t est_h = live_h;
  if (est_h == 0u) {
    const uint32_t target_h = REXCVAR_GET(lavender_native_target_height);
    const double scale =
        std::clamp(double(REXCVAR_GET(lavender_native_render_scale_pct)) / 100.0, 0.33, 2.0);
    est_h = (target_h >= 360u) ? uint32_t(double(target_h) * scale + 0.5) : 0u;
  }
  if (est_h >= 2160u && raw_msaa > 2u) {
    return 2u;
  }
  const auto sy_str = rex::cvar::GetFlagByName("draw_resolution_scale_y");
  uint32_t scale_y = 1u;
  if (!sy_str.empty()) {
    try {
      scale_y = std::max(1u, uint32_t(std::stoul(sy_str)));
    } catch (...) {}
  }
  return (est_h == 0u && scale_y >= 3u && raw_msaa > 2u) ? 2u : raw_msaa;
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
  d.tonemapper =
      ResolveNativeTonemapperForPreset(q, uint8_t(REXCVAR_GET(lavender_native_tonemapper)));
  d.car_detail = REXCVAR_GET(lavender_native_car_detail) ? 1u : 0u;
  d.hex_tiling = REXCVAR_GET(lavender_native_hex_tiling) ? 1u : 0u;
  d.model_lod = uint8_t(REXCVAR_GET(lavender_native_model_lod));
  d.draw_distance = uint8_t(REXCVAR_GET(lavender_native_draw_distance));
  d.max_lod = ResolveNativeMaxLodForPreset(q, REXCVAR_GET(lavender_native_max_lod));
  d.rt_mode = uint8_t(REXCVAR_GET(lavender_native_renderer_rt));
  d.rt_bounces = uint8_t(REXCVAR_GET(lavender_native_rt_bounces));
  d.rt_spp = uint8_t(REXCVAR_GET(lavender_native_rt_spp));
  d.rt_denoise = REXCVAR_GET(lavender_native_rt_denoise) ? 1u : 0u;
  if (q == SHIFT_RENDER_QUALITY_RETAIL) {
    // Strict Retail Pure isolation: never pass Next-Gen tiers, weather overrides, tonemapper/max_lod,
    // or XB1 asset bits.
    d.tonemapper = 0u;
    d.max_lod = 0u;
    d.weather_quality = 0u;
    d.weather_preset = 0u;
    d.atmosphere_quality = 0u;
    d.cloud_shadows = 0u;
    d.pbr_ibl_quality = 0u;
    d.foliage_quality = 0u;
    d.hdr_aa_mode = 0u;
    d.bloom_grading_mode = 0u;
    d.headlight_shadows = 0u;
    d.water_quality = 0u;
    d.wetness_override = -1.0f;
    SetDescXb1AssetMask(d, 0u);
    SetDescTerrainCliffsQuality(d, 0u);
  } else {
    d.weather_quality = uint8_t(REXCVAR_GET(lavender_native_weather));
    d.weather_preset = uint8_t(REXCVAR_GET(lavender_native_weather_preset));
    d.atmosphere_quality = uint8_t(REXCVAR_GET(lavender_native_atmosphere));
    d.cloud_shadows = uint8_t(REXCVAR_GET(lavender_native_cloud_shadows));
    d.pbr_ibl_quality = uint8_t(REXCVAR_GET(lavender_native_pbr_ibl));
    d.foliage_quality = uint8_t(REXCVAR_GET(lavender_native_foliage));
    d.hdr_aa_mode = uint8_t(REXCVAR_GET(lavender_native_hdr_aa));
    d.bloom_grading_mode = uint8_t(REXCVAR_GET(lavender_native_bloom_grading));
    d.headlight_shadows = uint8_t(REXCVAR_GET(lavender_native_headlight_shadows));
    d.water_quality = uint8_t(REXCVAR_GET(lavender_native_water));
    SetDescTerrainCliffsQuality(d, uint8_t(REXCVAR_GET(lavender_native_hd_cliffs)));
    d.wetness_override = float(REXCVAR_GET(lavender_native_wetness_override));
    SetDescXb1AssetMask(
        d, BuildXb1AssetMaskForPreset(q, REXCVAR_GET(lavender_native_xb1_sky_luts),
                                      REXCVAR_GET(lavender_native_xb1_car_pbr_vfx),
                                      REXCVAR_GET(lavender_native_xb1_world_textures),
                                      REXCVAR_GET(lavender_native_xb1_car_models),
                                      REXCVAR_GET(lavender_native_xb1_audio)));
  }
  if (IsParityStrictRetailEnabled()) {
    ApplyStrictRetailGraphics(d);
  }
  return d;
}

class BridgeState {
 public:
  static constexpr uint32_t kRingSize = 16;
  static constexpr uint32_t kSnapPoolCapacity = 24;
  static constexpr uint32_t kTargetSlots = 4;

  void Install(rex::system::IGraphicsSystem* gs, const MountConfig& mount) {
    if (const std::string xb1_root = REXCVAR_GET(lavender_xb1_assets_root); !xb1_root.empty()) {
#if defined(_WIN32)
      _putenv_s("SHIFT_XB1_ASSETS_ROOT", xb1_root.c_str());
#else
      setenv("SHIFT_XB1_ASSETS_ROOT", xb1_root.c_str(), 1);
#endif
    }
    g_boot_zero_xenos_primed.store(false, std::memory_order_release);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      mount_ = mount;
      graphics_system_ = gs;
    }
    if (!mount.cache_dir.empty() &&
        ui4_bridge::Ui4PassiveBridge::Instance().UserDataRoot().empty()) {
      const auto cache_parent = mount.cache_dir.parent_path();
      if (cache_parent.filename() == "cache" && cache_parent.has_parent_path()) {
        ui4_bridge::Ui4PassiveBridge::Instance().SetUserDataRoot(cache_parent.parent_path());
      }
    }
    const bool want_zero_xenos_boot =
        (REXCVAR_GET(lavender_native_renderer) == "native") &&
        (REXCVAR_GET(lavender_native_renderer_compare) == 0u) &&
        !IsParityBundleConfigured() &&
        ui4_bridge::Ui4PassiveBridge::Instance().IsNativeElideEnabled();
    SyncReadbackTargetsForZeroXenos(want_zero_xenos_boot);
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
    g_phase1_ready.store(false, std::memory_order_release);
    g_bypass_active.store(false, std::memory_order_release);
    g_full_bypass_active.store(false, std::memory_order_release);
    g_boot_zero_xenos_primed.store(false, std::memory_order_release);
    g_pure_driving_active.store(false, std::memory_order_release);
    ui4_bridge::Ui4PassiveBridge::Instance().SetNativeExecutorReady(false);
    SyncReadbackTargetsForZeroXenos(false);
    if (gs) {
      gs->SetNativeFullBypassActive(false);
      gs->SetNative3dBypassActive(false);
      gs->SetNativeSceneBridge(nullptr);
    }
    JoinInitThread();
    JoinPrimeThread();
    livery_worker_.Stop();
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
    {
      auto& ui4_bridge = ui4_bridge::Ui4PassiveBridge::Instance();
      ui4_bridge.SetNativeExecutorReady(IsNativeUi4ExecutorReady());
      ui4_bridge.MaybeLogElideStats(static_cast<uint32_t>(seq));
    }
    const bool cap_active = (dual_cap_state_.load(std::memory_order_acquire) != 0u);
    const bool parity_lockstep = ShouldForceLockstepForParity(seq);
    const uint32_t compare_mode =
        (cap_active || parity_lockstep) ? 3u : REXCVAR_GET(lavender_native_renderer_compare);
    const bool want_native =
        cap_active || parity_lockstep || (REXCVAR_GET(lavender_native_renderer) == "native") ||
        compare_mode != 0u;
    const bool want_audio = REXCVAR_GET(lavender_native_audio);
    const bool render_test_active = lavender_shift::fh2_render_test::Enabled();
    if (!want_native && !want_audio && !render_test_active) {
      if (g_bypass_active.load(std::memory_order_acquire) && HasLastValidSnap()) {
        exit_hold_until_seq_.store(seq, std::memory_order_release);
        if (g_full_bypass_active.load(std::memory_order_acquire)) {
          stage4_exit_hold_seq_.store(seq, std::memory_order_release);
        }
      }
      SyncReadbackTargetsForZeroXenos(false);
      SetBypassState(false, false);
      g_pure_driving_active.store(false, std::memory_order_release);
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
    // BF-3: Acquire an unreferenced recycled SceneSnapshot slot so Guest NEVER
    // overwrites a snapshot still read by PrepareNativePreSwap or ExecuteRecord.
    std::shared_ptr<SceneSnapshot> snap_sp = AcquireSnapshotSlot();
    SceneSnapshot& snap = *snap_sp;
    {
      auto pe = std::move(snap.particle_emitters);
      auto pt = std::move(snap.particles);
      pe.clear();
      pt.clear();
      snap = {};
      snap.particle_emitters = std::move(pe);
      snap.particles = std::move(pt);
    }
    snap.seq = seq;
    const auto ct0 = std::chrono::steady_clock::now();
    CaptureGuestScene(snap);
    const double cap_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ct0).count();
    last_capture_ms_.store(cap_ms, std::memory_order_relaxed);
    // Always publish game_mode and player vehicle pose to scripted render tests
    // before the !want_native early return so --lavender_native_renderer=xenos
    // (xenos_bisect_nc) properly satisfies `wait ... freeroam` / `vehicle` gates.
    lavender_shift::fh2_render_test::ObserveGameMode(snap.game_mode);
    if (snap.car_count > 0u) {
      lavender_shift::fh2_render_test::ObserveVehiclePose(
          float(snap.cars[0].position[0]), float(snap.cars[0].position[1]),
          float(snap.cars[0].position[2]));
    }
    if (IsParityBundleConfigured()) {
      OnVdSwapParity(seq, snap.valid_3d, compare_mode != 0u);
    }
    if (!want_native) {
      if (g_bypass_active.load(std::memory_order_acquire) && HasLastValidSnap()) {
        exit_hold_until_seq_.store(seq, std::memory_order_release);
        if (g_full_bypass_active.load(std::memory_order_acquire)) {
          stage4_exit_hold_seq_.store(seq, std::memory_order_release);
        }
      }
      SyncReadbackTargetsForZeroXenos(false);
      SetBypassState(false, false);
      g_pure_driving_active.store(false, std::memory_order_release);
      lavender_shift::diagnostics::RecordProfilerFrame(seq, float(cap_ms), false);
      return;
    }
    {
      std::shared_ptr<const SceneSnapshot> published = snap_sp;
      std::lock_guard<std::mutex> slk(snap_ring_mutex_);
      snap_ring_[ring_write_ & (kRingSize - 1u)] = published;
      ++ring_write_;
      if (published->valid_3d) {
        last_valid_snap_ = published;
      }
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
        // NC-1: Only prewarm the player car (is_player != 0) via PrewarmPlayerCar.
        // AI/traffic/drivatar cars must NEVER be enqueued with for_player=true (which
        // evicts primary_asset_idx_ and triggers a double synchronous reload on GPU Submission);
        // resolve_car_asset already streams them asynchronously with for_player=false and
        // prefer_slod=(driver_type == 4).
        if (snap.cars[0].is_player != 0u) {
          const int32_t cid = snap.cars[0].car_id;
          const char* mname = snap.cars[0].media_name[0] ? snap.cars[0].media_name : nullptr;
          if (cid > 0 || mname) {
            PrewarmPlayerCar(cid, mname, snap.cars[0].stable_id);
          }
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
        if (ShouldAbortFh2InFlightPrime(
                prime_running_.load(std::memory_order_acquire),
                has_priming_focus_.load(std::memory_order_acquire),
                priming_focus_x_.load(std::memory_order_relaxed),
                priming_focus_z_.load(std::memory_order_relaxed), fx, fz)) {
          prime_abort_requested_.store(true, std::memory_order_release);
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
    const bool ui4_zero_xenos = ShouldEnableUi4ZeroXenosBypass(
        REXCVAR_GET(lavender_native_renderer) == "native",
        g_renderer_ready.load(std::memory_order_acquire) ||
            g_phase1_ready.load(std::memory_order_acquire),
        ui4_bridge::Ui4PassiveBridge::Instance().IsNativeElideEnabled(),
        compare_mode, cap_active, parity_lockstep || IsParityBundleConfigured());
    SyncReadbackTargetsForZeroXenos(ui4_zero_xenos);
    const bool want_native_present =
        snap.valid_3d && ready_for_native && (entry_stable_frames_ >= 1u);
    const bool can_bypass =
        ui4_zero_xenos ||
        ((compare_mode == 0u || compare_mode == 4u || compare_mode == 5u) && want_native_present);
    const bool was_bypass = g_bypass_active.load(std::memory_order_acquire);
    if (was_bypass && !can_bypass) {
      // Hold native presentation across the 1-frame CPU lead + Xenos double-buffered swap
      // (seq, seq+1, seq+2) while Xenos renders and resolves its first clean non-bypassed
      // frontbuffer, preventing stale-EDRAM flashes.
      exit_hold_until_seq_.store(seq + 2u, std::memory_order_release);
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
    g_pure_driving_active.store(
        stage4_eligible && !g_narrow_view.load(std::memory_order_relaxed),
        std::memory_order_release);
    // Wait 15 stable pure-driving frames before activating Stage 4 so the first
    // freeroam frame finishes guest D3D/UI4 initialization; exit Stage 4 in 0 frames
    // with a 1-frame Native HUD hold while Xenos refreshes hud_trans_view.
    if (stage4_eligible) {
      if (stage4_stable_frames_ < 15u) ++stage4_stable_frames_;
    } else {
      stage4_stable_frames_ = 0u;
    }
    const bool want_full_bypass =
        ui4_zero_xenos || (stage4_eligible && (stage4_stable_frames_ >= 15u));
    const bool was_full_bypass = g_full_bypass_active.load(std::memory_order_acquire);
    if (was_full_bypass && !want_full_bypass) {
      stage4_exit_hold_seq_.store(seq, std::memory_order_release);
    }
    SetBypassState(can_bypass, want_full_bypass);
    if (lavender_shift::diagnostics::IsCpuProfilerEnabled()) {
      lavender_shift::diagnostics::CpuProfilerWorldContext wctx{};
      if (snap.car_count > 0u) {
        wctx.world_pos[0] = snap.cars[0].position[0];
        wctx.world_pos[1] = snap.cars[0].position[1];
        wctx.world_pos[2] = snap.cars[0].position[2];
        wctx.has_world_pos = true;
      } else if (snap.valid_3d) {
        wctx.world_pos[0] = snap.eye_d[0];
        wctx.world_pos[1] = snap.eye_d[1];
        wctx.world_pos[2] = snap.eye_d[2];
        wctx.has_world_pos = true;
      }
      wctx.prop_count = snap.animated_object_count + snap.smashable_body_count;
      {
        std::lock_guard<std::mutex> dslk(debug_stats_mutex_);
        if (has_debug_stats_) {
          wctx.world_chunks = last_debug_stats_.world_chunks;
          wctx.loaded_cars = last_debug_stats_.loaded_cars;
          wctx.draw_count = last_debug_stats_.draws_drawn;
          wctx.resident_draws = last_debug_stats_.resident_draws;
          wctx.upload_queue = last_debug_stats_.upload_queue;
        }
      }
      lavender_shift::diagnostics::PublishCpuProfilerWorldContext(wctx);
    }
    lavender_shift::diagnostics::RecordProfilerFrame(seq, float(cap_ms), can_bypass);
  }

  bool IsGraphicsSystemFullBypassLatched() const noexcept {
    return graphics_system_ && graphics_system_->IsNativeFullBypassActive();
  }

 private:
  void SyncReadbackTargetsForZeroXenos(bool zero_xenos_active) {
    std::lock_guard<std::mutex> lock(readback_cvar_mutex_);
    if (!readback_enclosing_captured_) {
      saved_readback_enclosing_sizes_ = rex::cvar::GetFlagByName("fh1_readback_enclosing_sizes");
      readback_enclosing_captured_ = true;
    }
    if (saved_readback_enclosing_sizes_.empty()) return;
    if (zero_xenos_active && !readback_enclosing_suppressed_) {
      rex::cvar::SetFlagByName("fh1_readback_enclosing_sizes", "");
      readback_enclosing_suppressed_ = true;
      REXLOG_INFO(
          "ForzaTech Zero-Xenos: cleared fh1_readback_enclosing_sizes (was '{}') — "
          "Native Livery/Thumbnail/UI4 own all RGBA8 RTTs",
          saved_readback_enclosing_sizes_);
    } else if (!zero_xenos_active && readback_enclosing_suppressed_) {
      rex::cvar::SetFlagByName("fh1_readback_enclosing_sizes", saved_readback_enclosing_sizes_);
      readback_enclosing_suppressed_ = false;
      REXLOG_INFO("ForzaTech Zero-Xenos: restored fh1_readback_enclosing_sizes='{}'",
                  saved_readback_enclosing_sizes_);
    }
  }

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
    ScopedReadablePageCache page_cache_scope(g_tl_page_cache, mem, mem->access_epoch(),
                                             mem->access_epochs());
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
    std::array<float, 22> auth_gains_arr{};
    std::array<int32_t, 10> dyn_snaps10_arr{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int32_t all_dyn_snaps[10]{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    const bool have_auth_mix =
        lavender_shift::audio_mix::CurrentAuthMix(auth_gains_arr, dyn_snaps10_arr);
    bool have_dyn_snaps = have_auth_mix;
    if (have_auth_mix) {
      for (int g = 0; g < 10; ++g) all_dyn_snaps[g] = dyn_snaps10_arr[size_t(g)];
    } else {
      std::array<int32_t, 9> dyn_snaps_arr{-1, -1, -1, -1, -1, -1, -1, -1, -1};
      have_dyn_snaps = lavender_shift::audio_mix::CurrentSnapshots(dyn_snaps_arr);
      if (have_dyn_snaps) {
        for (int g = 0; g < 9; ++g) all_dyn_snaps[g] = dyn_snaps_arr[size_t(g)];
      }
    }
    if (have_dyn_snaps) {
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
    // Slice 3 & 6: FH2 TU2 CCarThumbnailManager (0x83427808) & ForzaUI::CUI4ForzaUIManager
    // (0x8342220C, slots at +4856..+4860) env-map ready progression & interactive showroom.
    {
      auto read_thumb_mem = [](void* user, uint32_t guest_addr, void* dst, size_t size) -> bool {
        auto* m = static_cast<rex::memory::Memory*>(user);
        if (!m || !dst || size == 0u || size > 65536u) return false;
        if (!GuestReadable(m, guest_addr, uint32_t(size))) return false;
        const uint8_t* p = m->TranslateVirtual<const uint8_t*>(guest_addr);
        if (!p) return false;
        std::memcpy(dst, p, size);
        return true;
      };
      uint32_t thumb_tid = 0u;
      if (IsGuestThumbnailGeneratorActive(read_thumb_mem, mem, kGuestThumbnailManagerPtrAddr,
                                          &thumb_tid)) {
        if (ui4_bridge::Ui4PassiveBridge::Instance().IsNativeElideEnabled()) {
          // Zero-Xenos path: advance CSceneManager+50 (sub_827A1F18 event 0x10005 effect)
          // once +48 and +49 are ready so RenderViewToTexture (0x827D4A78) runs natively.
          const uint32_t gen = ReadGuestPtr(mem, kGuestThumbnailManagerPtrAddr, 128u);
          const uint32_t sc_mgr = gen ? ReadGuestPtr(mem, gen + kThumbGenSceneMgrOfs, 64u) : 0u;
          if (sc_mgr && ReadU8(mem, sc_mgr + kSceneMgrLoaded48Ofs) != 0u &&
              ReadU8(mem, sc_mgr + kSceneMgrStreamed49Ofs) != 0u &&
              ReadU8(mem, sc_mgr + kSceneMgrEnvMapReady50Ofs) == 0u) {
            if (uint8_t* p50 = mem->TranslateVirtual<uint8_t*>(sc_mgr + kSceneMgrEnvMapReady50Ofs)) {
              *p50 = 1u;
            }
          }
        } else {
          out.valid_3d = false;
          had_live_driving_frame_ = false;
          lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
          return;
        }
      }
      if (ui4_bridge::Ui4PassiveBridge::Instance().IsNativeElideEnabled()) {
        auto write_guest_mem = [](void* user, uint32_t guest_addr, const void* src,
                                  size_t size) -> bool {
          auto* m = static_cast<rex::memory::Memory*>(user);
          if (!m || !src || size == 0u || size > 64u) return false;
          if (!GuestReadable(m, guest_addr, uint32_t(size))) return false;
          uint8_t* p = m->TranslateVirtual<uint8_t*>(guest_addr);
          if (!p) return false;
          std::memcpy(p, src, size);
          return true;
        };
        const uint32_t advanced = AdvancePresentationShowroomEnvMapReady(
            read_thumb_mem, write_guest_mem, mem, kGuestUi4ForzaUiManagerPtrAddr);
        if (advanced > 0u) {
          REXLOG_INFO("[UI4_SHOWROOM_READY] advanced={} CSceneManager+50 under Zero-Xenos",
                      advanced);
        }
      }
    }
    {
      const uint64_t sr_now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
      PresentationShowroomSnapshot sr{};
      if (TryGetFreshPresentationShowroom(sr_now_ns, sr)) {
        const bool host_ui_open = rex::kernel::xam::xeXamIsUIActive();
        const bool live_preview = g_host_ui_live_preview.load(std::memory_order_acquire);
        out.host_ui_open = host_ui_open;
        out.is_paused = ShouldApplyPauseBlur(false, host_ui_open, live_preview);
        out.is_showroom = true;
        out.is_rewinding = false;
        out.pure_driving_stage4 = false;
        out.load_game_ready = true;
        out.camera_mode = 0u;
        out.track_id = sr.track_id;
        if (world) {
          const uint32_t session = ReadGuestPtr(mem, world + 124, 68);
          if (session) out.game_mode = ReadBeU32(mem, session + 56);
        }
        out.auth_lighting = {};
        out.has_auth_constant_bank = false;
        {
          Fh2ObservedAuthLighting obs{};
          if (g_auth_lighting_store.SnapshotForFrame(out.track_id, out.time_of_day_sec, true, obs,
                                                     300.0f)) {
            out.auth_lighting = obs.state;
            std::memcpy(out.auth_c216, obs.c216, sizeof(out.auth_c216));
            std::memcpy(out.auth_c222, obs.c222, sizeof(out.auth_c222));
            std::memcpy(out.auth_c223, obs.c223, sizeof(out.auth_c223));
            std::memcpy(out.auth_c247, obs.c247, sizeof(out.auth_c247));
            out.has_auth_constant_bank = true;
            out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_LIGHTING;
          }
        }
        const float native_aspect = g_native_active_aspect.load(std::memory_order_relaxed);
        const float aspect = (native_aspect > 0.25f)
                                 ? native_aspect
                                 : ((16.0f / 9.0f) * g_aspect_scale.load(std::memory_order_relaxed));
        const bool camera_valid = BuildVulkanShowroomCameraFromDrawContext(
            sr.dctx_view_t, sr.dctx_proj_t, sr.dctx_inv_view, aspect, out.view_proj_d, out.eye_d,
            out.fov_y, out.near_plane, out.proj00, out.proj11);
        out.car_count = 0u;
        if (sr.car_visible && (sr.car_id > 0u || sr.media_name[0] != '\0')) {
          ShiftCarState& cs = out.cars[0];
          cs = {};
          cs.stable_id = sr.car_addr;
          cs.car_id = int32_t(sr.car_id);
          std::memcpy(cs.media_name, sr.media_name, sizeof(cs.media_name));
          cs.is_player = 1u;
          cs.is_cockpit_view = 0u;
          cs.prefer_slod = 0u;
          cs.fade_alpha = sr.fade_alpha;
          const float rx[3] = {sr.car_world_row_major[0], sr.car_world_row_major[1],
                               sr.car_world_row_major[2]};
          const float ry[3] = {sr.car_world_row_major[4], sr.car_world_row_major[5],
                               sr.car_world_row_major[6]};
          const float rz[3] = {sr.car_world_row_major[8], sr.car_world_row_major[9],
                               sr.car_world_row_major[10]};
          BasisRowsToQuat(rx, ry, rz, cs.orientation_quat);
          cs.position[0] = double(sr.car_world_row_major[12]);
          cs.position[1] = double(sr.car_world_row_major[13]);
          cs.position[2] = double(sr.car_world_row_major[14]);
          cs.exact_chassis_transform = 1u;
          if (sr.has_primary_paint) {
            std::memcpy(cs.paint_rgb, sr.paint_rgb, sizeof(cs.paint_rgb));
            cs.has_paint_override = 1u;
          }
          if (sr.has_secondary_paint) {
            std::memcpy(cs.stripe_rgb, sr.stripe_rgb, sizeof(cs.stripe_rgb));
            cs.has_stripe_override = 2u;
          }
          cs.paint_finish = uint8_t(sr.paint_finish);
          cs.has_lamp_vectors = 1u;
          for (uint32_t w = 0u; w < 4u; ++w) {
            cs.wheels[w].right_side = (w == 1u || w == 3u) ? 1u : 0u;
            cs.wheels[w].radius = 0.33f;
            if (sr.has_wheels) {
              cs.wheels[w].local_centre[0] = sr.wheel_pos_local[w][0];
              cs.wheels[w].local_centre[1] = sr.wheel_pos_local[w][1];
              cs.wheels[w].local_centre[2] = sr.wheel_pos_local[w][2];
            }
          }
          cs.has_wheel_suspension = sr.has_wheels ? 1u : 0u;
          out.car_count = 1u;
          out.liveries[0] = {};
          if (sr.baked_livery.has_baked) {
            out.liveries[0].stable_id = sr.car_addr;
            out.liveries[0].generation = GetGuestLiveryBakeGeneration();
            out.liveries[0].car_id = int32_t(sr.car_id);
            out.liveries[0].track_id = sr.track_id;
            out.liveries[0].has_baked = true;
            out.liveries[0].base_addr = sr.baked_livery.base_addr;
            out.liveries[0].data_format = sr.baked_livery.data_format;
            out.liveries[0].width = sr.baked_livery.width;
            out.liveries[0].height = sr.baked_livery.height;
            out.liveries[0].pitch_px = sr.baked_livery.pitch_px;
            out.liveries[0].endian = sr.baked_livery.endian;
            out.liveries[0].tiled = sr.baked_livery.tiled;
          }
        } else {
          out.liveries[0] = {};
        }
        const uint64_t pass9_now = g_observed_world_pass9_count.load(std::memory_order_acquire);
        const bool world_pass9_ever = (pass9_now > 0u);
        if (pass9_now != last_seen_pass9_count_) {
          last_seen_pass9_count_ = pass9_now;
          last_pass9_seq_ = out.seq;
        }
        const bool world_pass9_recent =
            world_pass9_ever && (out.seq >= last_pass9_seq_) && ((out.seq - last_pass9_seq_) <= 6u);
        out.valid_3d = ShouldAllowNativeValid3d(
            out.car_count > 0u, true, camera_valid, /*is_showroom=*/true, /*pause_open=*/false,
            /*rewind_active=*/false, /*game_view_active=*/false, /*narrow_view=*/false,
            out.host_ui_open, world_pass9_ever, world_pass9_recent, /*map_active=*/false);
        if (out.valid_3d && g_native_fmv_active.load(std::memory_order_acquire)) {
          CloseNativeFmv();
        }
        had_live_driving_frame_ = false;
        lavender_shift::native_audio::forzatech_audio_bridge::NotifyNotDriving();
        return;
      }
    }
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
    const bool live_preview = g_host_ui_live_preview.load(std::memory_order_acquire);
    out.host_ui_open = host_ui_open;
    // Keep pause blur on Pause menus and Host UI (F6), except during HostUi Live World Preview;
    // Garage/Autoshow/Paintshop/Hub render crisp 3D.
    out.is_paused = ShouldApplyPauseBlur(pause_open, host_ui_open, live_preview);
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

    // Consume live FH2 TU2 main-view CDrawContext lighting/fog/emissive constants
    // observed from sub_82449A58 (pass_id == 9, sub_pass == 0) with stale-track and
    // >300s ToD transition guards. Xbox 360 TU2 evaluates TimeOfDayA only.
    out.auth_lighting = {};
    out.has_auth_constant_bank = false;
    {
      Fh2ObservedAuthLighting obs{};
      if (g_auth_lighting_store.SnapshotForFrame(out.track_id, out.time_of_day_sec, out.is_showroom,
                                                 obs, 300.0f)) {
        out.auth_lighting = obs.state;
        std::memcpy(out.auth_c216, obs.c216, sizeof(out.auth_c216));
        std::memcpy(out.auth_c222, obs.c222, sizeof(out.auth_c222));
        std::memcpy(out.auth_c223, obs.c223, sizeof(out.auth_c223));
        std::memcpy(out.auth_c247, obs.c247, sizeof(out.auth_c247));
        out.has_auth_constant_bank = true;
        out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_LIGHTING;
        static int32_t s_logged_tod_bucket = -1;
        static uint32_t s_logged_dctx = 0u;
        const int32_t tod_bucket = int32_t(std::floor(out.time_of_day_sec / 1800.0f));
        if (s_logged_dctx != obs.dctx_addr || s_logged_tod_bucket != tod_bucket) {
          s_logged_dctx = obs.dctx_addr;
          s_logged_tod_bucket = tod_bucket;
          const auto& s = obs.state;
          REXLOG_INFO(
              "forzatech_bridge: ProbeGuestAuthLighting dctx=0x{:08X} tod={:.0f}s "
              "sunDir=({:.3f},{:.3f},{:.3f}) sunCol=({:.3f},{:.3f},{:.3f}) "
              "sky=({:.3f},{:.3f},{:.3f}) gnd=({:.3f},{:.3f},{:.3f}) amb=({:.3f},{:.3f},{:.3f}) "
              "fog=({:.1f},{:.5f}) sc=({:.0f},{:.0f}) c213=({:.2f},{:.2f})",
              obs.dctx_addr, out.time_of_day_sec, s.sun_dir[0], s.sun_dir[1], s.sun_dir[2],
              s.sun_color[0], s.sun_color[1], s.sun_color[2],
              s.sky_color[0], s.sky_color[1], s.sky_color[2],
              s.ground_color[0], s.ground_color[1], s.ground_color[2],
              s.amb_color[0], s.amb_color[1], s.amb_color[2],
              s.fog_consts[0], s.fog_consts[3], s.fog_color[3], s.fog_color2[3],
              s.emissive_switch[0], s.emissive_switch[1]);
        }
      }
    }

    const uint32_t begin = ReadBeU32(mem, world + 128);
    const uint32_t end = ReadBeU32(mem, world + 132);
    if (end < begin || end - begin > 4u * 64u || !GuestReadable(mem, begin, end - begin)) return;

    // Prefer the wait-free end-of-sim-step coherent snapshot (loc_823FDD80 inside
    // sub_823FDBF8) during active driving so camera and vehicle chassis/wheel hubs
    // share one exact simulation step (eliminating the -2.4 px driving frame tear).
    CoherentSimPoseSnapshot coherent{};
    bool use_coherent = false;
    if (!is_showroom_track && !out.is_paused && (mode == 3u || mode == 17u || mode == 18u)) {
      const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count());
      if (g_coherent_pose_ring.ReadLatest(coherent, world, track_id, now_ns, 250'000'000ull) &&
          coherent.camera_valid != 0u && coherent.player_stable_id != 0u &&
          FindCoherentCarPose(coherent, coherent.player_stable_id) != nullptr) {
        bool player_matches = false;
        for (uint32_t entry = begin; entry < end; entry += 4u) {
          const uint32_t c = ReadGuestPtr(mem, entry, 12448u);
          if (!c) continue;
          if (ReadBeU32(mem, c + 11728u) == 0u) {
            player_matches = (c == coherent.player_stable_id);
            break;
          }
        }
        use_coherent = player_matches;
      }
    }

    const uint32_t controller = ReadGuestPtr(mem, world + 0xFC, 0x140);
    if (!use_coherent && !controller) return;
    float v_guest[16]{};
    float fov_rad = 1.0472f;
    float guest_near_plane = 0.0f;
    if (use_coherent) {
      out.camera_mode = coherent.camera_mode;
      std::memcpy(v_guest, coherent.v_guest, sizeof(v_guest));
      fov_rad = coherent.fov_rad;
      guest_near_plane = coherent.near_plane;
    } else {
      out.camera_mode = ReadBeU32(mem, controller + 8);
      for (int i = 0; i < 16; ++i) v_guest[i] = ReadBeF32(mem, controller + 0xF0 + uint32_t(i * 4));
      fov_rad = ReadBeF32(mem, controller + 0x130);
      guest_near_plane = ReadGuestCameraNearPlane(mem, controller, out.camera_mode);
    }
    out.fov_y = (std::isfinite(fov_rad) && fov_rad > 0.05f && fov_rad < 3.05f) ? fov_rad : 1.0472f;
    {
      const double fx = double(v_guest[2]);
      const double fy = double(v_guest[6]);
      const double fz = double(v_guest[10]);
      const double flen = std::sqrt(fx * fx + fy * fy + fz * fz);
      if (std::isfinite(flen) && flen > 1e-6) {
        out.cam_fwd_d[0] = fx / flen;
        out.cam_fwd_d[1] = fy / flen;
        out.cam_fwd_d[2] = fz / flen;
      }
    }
    const float native_aspect = g_native_active_aspect.load(std::memory_order_relaxed);
    const float aspect = (native_aspect > 0.25f)
                             ? native_aspect
                             : ((16.0f / 9.0f) * g_aspect_scale.load(std::memory_order_relaxed));
    float resolved_near = 0.0f;
    const double near_plane =
        ResolveFh2CameraNearPlane(out.camera_mode, guest_near_plane, resolved_near)
            ? double(resolved_near)
            : double(ReadGuestCameraNearPlane(mem, controller, out.camera_mode));
    out.near_plane = float(near_plane);
    BuildVulkanVpFromGuestView(v_guest, fov_rad, aspect, near_plane, out.view_proj_d, out.eye_d,
                               out.proj00, out.proj11);
    bool camera_valid = IsValidGuestViewMatrix(v_guest, out.eye_d);

    // Fallback night window (< 07:00 or > 20:00) used ONLY if per-car TU2 CCar+15606/+15605
    // headlight bytes are unreadable. Live cars always read CCar+15606 && !(CCar+15605) directly.
    const bool fallback_night_lights =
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
      cs.bone_offset = 0u;
      cs.bone_count = 0u;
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
      // Verified TU2 CCarModel + 32888 driver_hands_mode (0=Race, 1=FreeRoam, 2=Rally),
      // guarded by CCarModel + 32884 == car_id (recomp.36.cpp:111690-111707).
      uint8_t decoded_hands = (out.game_mode == 3u) ? 0u : 1u;
      if (car_model && GuestReadable(mem, car_model + Fh2CarL4Layout::kModelCarIdOfs, 8u)) {
        const uint32_t model_cid = ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelCarIdOfs);
        const uint32_t raw_hm = ReadBeU32(mem, car_model + Fh2CarL4Layout::kModelDriverHandsModeOfs);
        (void)DecodeFh2DriverHandsMode(model_cid, raw_hm, cs.car_id, decoded_hands);
      }
      cs.driver_hands_mode = decoded_hands;

      const bool sample_livery_hash =
          cs.is_player ? (((out.seq + out.car_count) & 31u) == 0u)
                       : (((out.seq + out.car_count) & 63u) == 0u);
      ReadCarLiveryDescriptor(mem, car_model, cs.stable_id, cs.car_id, out.track_id,
                              sample_livery_hash, out.liveries[out.car_count]);
      if (out.liveries[out.car_count].has_baked && !sample_livery_hash) {
        if (const auto lit = last_captured_livery_hash_.find(cs.stable_id);
            lit != last_captured_livery_hash_.end() &&
            lit->second.base_addr == out.liveries[out.car_count].base_addr &&
            lit->second.car_id == cs.car_id) {
          out.liveries[out.car_count].content_hash = lit->second.content_hash;
        } else {
          // First observation of this baked texture or car_id swap: compute hash immediately.
          ReadCarLiveryDescriptor(mem, car_model, cs.stable_id, cs.car_id, out.track_id, true,
                                  out.liveries[out.car_count]);
        }
      }
      if (out.liveries[out.car_count].has_baked && out.liveries[out.car_count].content_hash != 0ull) {
        last_captured_livery_hash_[cs.stable_id] = {
            cs.car_id, out.liveries[out.car_count].base_addr,
            out.liveries[out.car_count].content_hash};
      }
      if (car_model && !cs.prefer_slod) {
        ReadPlayerDamageState(mem, car, pres, car_model, cs.stable_id, cs.car_id,
                              out.car_damages[out.car_count]);
        cs.car_upgrade_flags = ReadGuestCarUpgradeFlags(mem, car_model);
        if (cs.is_player) out.player_damage = out.car_damages[out.car_count];
      }

      const CoherentCarPose* coherent_car =
          use_coherent ? FindCoherentCarPose(coherent, car) : nullptr;
      float rx[3]{};
      float ry[3]{};
      float rz[3]{};
      bool have_exact_origin = false;
      if (coherent_car) {
        std::memcpy(cs.position, coherent_car->position, sizeof(cs.position));
        std::memcpy(rx, coherent_car->rx, sizeof(rx));
        std::memcpy(ry, coherent_car->ry, sizeof(ry));
        std::memcpy(rz, coherent_car->rz, sizeof(rz));
        std::memcpy(cs.velocity, coherent_car->velocity, sizeof(cs.velocity));
        have_exact_origin = (coherent_car->exact_chassis_transform != 0u);
        cs.exact_chassis_transform = coherent_car->exact_chassis_transform;
      } else {
        const double cg[3] = {double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs)),
                              double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs + 4u)),
                              double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs + 8u))};
        rx[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRxOfs);
        rx[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRxOfs + 4u);
        rx[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRxOfs + 8u);
        ry[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRyOfs);
        ry[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRyOfs + 4u);
        ry[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRyOfs + 8u);
        rz[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRzOfs);
        rz[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRzOfs + 4u);
        rz[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRzOfs + 8u);
        cs.velocity[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyVelOfs);
        cs.velocity[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyVelOfs + 4u);
        cs.velocity[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyVelOfs + 8u);
        const float cg_off[3] = {ReadBeF32(mem, body + Fh2CarL4Layout::kBodyCgOffOfs),
                                 ReadBeF32(mem, body + Fh2CarL4Layout::kBodyCgOffOfs + 4u),
                                 ReadBeF32(mem, body + Fh2CarL4Layout::kBodyCgOffOfs + 8u)};
        if (ComputeFh2ExactChassisOrigin(cg, rx, ry, rz, cg_off, cs.position)) {
          have_exact_origin = true;
          cs.exact_chassis_transform = 1u;
        } else {
          cs.position[0] = cg[0];
          cs.position[1] = cg[1];
          cs.position[2] = cg[2];
          cs.exact_chassis_transform = 0u;
        }
      }
      if (!std::isfinite(cs.position[0]) || !std::isfinite(cs.position[1]) ||
          !std::isfinite(cs.position[2])) {
        continue;
      }
      BasisRowsToQuat(rx, ry, rz, cs.orientation_quat);

      const bool use_coherent_tel = (coherent_car != nullptr && coherent_car->has_telemetry != 0u);
      const float speed_mps =
          use_coherent_tel ? coherent_car->speed_mps : ReadBeF32(mem, dyn + 3128u);
      const float gas_in = ReadBeF32(mem, dyn + 3904u);
      const float brake_in = ReadBeF32(mem, dyn + 3904u + 4u);
      const float steer_in = ReadBeF32(mem, dyn + 3904u + 8u);
      // dyn+3904 controls: +0 throttle, +4 brake, +8 steer, +12 clutch, +16 handbrake.
      const float handbrake_in = ReadBeF32(mem, dyn + 3904u + 16u);
      const uint8_t gear = use_coherent_tel ? coherent_car->raw_gear : ReadU8(mem, dyn + 2240u);
      const float rpm_rads =
          use_coherent_tel ? coherent_car->rpm_rads : ReadBeF32(mem, dyn + 324u);
      const float red_rads =
          use_coherent_tel ? coherent_car->red_rads : ReadBeF32(mem, dyn + 452u);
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
      // Verified TU2 guest exhaust backfire (CCarPresentation +5652/+5656 CBackfireTimer and
      // +5520 "Backfire%d" CParticleEmitter*, sub_8247ACB0 / sub_82F64DC0) — zero heuristics!
      cs.backfire_pulse = ReadGuestCarBackfire(mem, pres) ? 1u : 0u;
      if (cs.is_player) {
        const bool gear_changed = (prev_player_gear_ > 0 && cs.gear != prev_player_gear_);
        cs.shifting = gear_changed ? 1u : 0u;
        prev_player_gear_ = cs.gear;
      }
      cs.steer_wheel_rad = ReadGuestRaceSteerWheelRad(mem, car, pres, steer_in);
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
        const bool car_headlights_on =
            ReadGuestCarHeadlights(mem, car, fallback_night_lights);
        cs.dynamic_lights_2[0] = car_headlights_on ? 1.0f : 0.0f;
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
      Fh2ActiveAeroDiag aero_diag{};
      cs.active_aero_deploy = ReadGuestActiveAeroDeploy(mem, car, cs.is_player ? &aero_diag : nullptr);
      if (cs.is_player &&
          (cs.car_id != last_aero_car_id_ ||
           std::fabs(cs.active_aero_deploy - last_aero_deploy_) >= 0.01f)) {
        last_aero_car_id_ = cs.car_id;
        last_aero_deploy_ = cs.active_aero_deploy;
        REXLOG_INFO(
            "ForzaTech active_aero car_id={} deploy={:.3f} ctrls={} clips={} "
            "min={:.3f} max={:.3f} cur={:.3f} disc={} wing={} play={} part='{}' st='{}' tgt='{}'",
            cs.car_id, cs.active_aero_deploy, aero_diag.ctrl_count, aero_diag.clip_count,
            aero_diag.min_val, aero_diag.max_val, aero_diag.cur_val, aero_diag.disc_count,
            aero_diag.disc_wing_found, aero_diag.disc_playing, aero_diag.part_name,
            aero_diag.state_name, aero_diag.trig_target);
      }

      double cg_ground_sum = 0.0;
      double cg_fwd_sum = 0.0;
      uint32_t cg_ground_count = 0u;
      uint32_t valid_vis_hubs = 0u;
      auto& spin_angles = car_wheel_spin_[cs.stable_id];
      const float wheel_dt = out.is_paused ? 0.0f : std::clamp(out.dt_sec, 0.0f, 0.1f);
      // ForzaTech 360 guest wheel order is [0=FL, 1=FR, 2=RR, 3=RL]; Shift Engine expects
      // [0=FL, 1=FR, 2=RL, 3=RR]. Remap rear corners so spin, slip, skids, smoke,
      // and tyre audio land on the correct side of the car.
      static constexpr uint32_t kGuestWheelForShift[4] = {0u, 1u, 3u, 2u};
      for (uint32_t w = 0; w < 4u; ++w) {
        const uint32_t gw = kGuestWheelForShift[w];
        const uint32_t wb = dyn + 3936u + gw * 1040u;
        const float omega =
            coherent_car ? coherent_car->wheels[w].omega_rad_s : ReadBeF32(mem, wb + 12u);
        cs.wheels[w].omega_rad_s = std::isfinite(omega) ? omega : 0.0f;
        const float guest_spin =
            coherent_car ? coherent_car->wheels[w].spin_rad : ReadBeF32(mem, wb + 8u);
        if (std::isfinite(guest_spin) && std::fabs(guest_spin) < 1e6f) {
          spin_angles[w] = std::fmod(guest_spin, 6.2831853f);
        } else {
          spin_angles[w] =
              std::fmod(spin_angles[w] + cs.wheels[w].omega_rad_s * wheel_dt, 6.2831853f);
        }
        cs.wheels[w].spin_rad = spin_angles[w];
        float steer_rad = 0.0f;
        if (coherent_car) {
          steer_rad = coherent_car->wheels[w].steer_rad;
        } else if (w < 2u) {
          const float vfwd[3] = {ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelVisualFwdOfs),
                                 ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelVisualFwdOfs + 4u),
                                 ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelVisualFwdOfs + 8u)};
          const float ffwd[3] = {ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelFwdFallbackOfs),
                                 ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelFwdFallbackOfs + 4u),
                                 ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelFwdFallbackOfs + 8u)};
          ComputeFh2WheelSteerRad(vfwd, ffwd, rx, rz, steer_in, steer_rad);
        }
        cs.wheels[w].steer_rad = steer_rad;
        const float guest_rad =
            coherent_car ? coherent_car->wheels[w].radius : ReadBeF32(mem, wb + 832u);
        cs.wheels[w].radius =
            (std::isfinite(guest_rad) && guest_rad > 0.18f && guest_rad < 0.85f) ? guest_rad : 0.33f;
        cs.wheels[w].right_side = (w == 1u || w == 3u) ? 1u : 0u;
        cs.wheels[w].surface_index = ReadU8(mem, wb + 337u);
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
        if (coherent_car) {
          const auto& cw = coherent_car->wheels[w];
          cs.wheels[w].contact = cw.contact;
          cs.wheels[w].has_contact_pos = cw.has_contact_pos;
          if (cw.has_contact_pos) {
            std::memcpy(cs.wheels[w].contact_pos, cw.contact_pos, sizeof(cw.contact_pos));
          }
          if (have_exact_origin && cw.valid_vis_hub != 0u) {
            std::memcpy(cs.wheels[w].local_centre, cw.local_centre, sizeof(cw.local_centre));
            ++valid_vis_hubs;
          }
          if (!have_exact_origin && cw.has_contact_pos) {
            const double dx = cs.position[0] - double(cw.contact_pos[0]);
            const double dy = cs.position[1] - double(cw.contact_pos[1]);
            const double dz = cs.position[2] - double(cw.contact_pos[2]);
            const double d2 = dx * dx + dy * dy + dz * dz;
            const double h_up = dx * double(ry[0]) + dy * double(ry[1]) + dz * double(ry[2]);
            const double h_fwd = dx * double(rz[0]) + dy * double(rz[1]) + dz * double(rz[2]);
            if (d2 < 12.25 && h_up > -0.25 && h_up < 1.15) {
              cg_ground_sum += h_up;
              cg_fwd_sum += h_fwd;
              ++cg_ground_count;
            }
          }
          continue;
        }
        cs.wheels[w].contact = ReadU8(mem, wb + 800u);
        if (have_exact_origin) {
          const double vis_hub[3] = {
              double(ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelHubPosOfs)),
              double(ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelHubPosOfs + 4u)),
              double(ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelHubPosOfs + 8u)),
          };
          if (ComputeFh2WheelLocalCentre(cs.position, vis_hub, rx, ry, rz,
                                         cs.wheels[w].local_centre)) {
            ++valid_vis_hubs;
          }
        }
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
      if (!have_exact_origin) {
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
      } else if (cs.is_player) {
        std::memcpy(player_raw_pos, cs.position, sizeof(player_raw_pos));
      }
      cs.has_wheel_suspension = (have_exact_origin && valid_vis_hubs == 4u) ? 1u : 0u;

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
        out.rearview_mirror_enabled =
            BuildRearviewMirrorVp(player_rx, player_ry, player_rz, out.cars[0].position,
                                  out.mirror_vp, out.mirror_eye);
      }
      ReadPlayerCheckpoints(mem, player_car_addr, out);
      ReadDrivingLine(mem, out.cars[0].position, raceline_anchor_, out);
      ReadGuestSmashables(mem, guest_smashable_tracker_, out);
      ProbeGuestHiddenWorldOids(mem, out.seq, out.game_mode, out.track_id,
                                guest_smashable_tracker_, hidden_world_oid_cache_, out);
      if (!is_showroom_track) {
        ProbeWorldAnimatedScenes(mem, out.cars[0].position[0], out.cars[0].position[2],
                                 world_anim_probe_cache_, out);
        ProbeWorldSkidmarks(mem, skidmark_ring_cache_, out);
        ProbeWorldParticles(mem, out);
      }

      // Populate native driving HUD telemetry & minimap blips for Stage 4 bypass.
      if (player_dyn_addr != 0u) {
        ShiftDrivingHudState& hud = out.hud;
        ShiftHorizonHudExt& h_ext = out.horizon_hud_ext;
        hud = {};
        h_ext = {};
        const CoherentCarPose* player_coherent =
            use_coherent ? FindCoherentCarPose(coherent, player_car_addr) : nullptr;
        const bool use_coherent_hud =
            (player_coherent != nullptr && player_coherent->has_telemetry != 0u);
        const float rpm_rads =
            use_coherent_hud ? player_coherent->rpm_rads : ReadBeF32(mem, player_dyn_addr + 324u);
        const float red_rads =
            use_coherent_hud ? player_coherent->red_rads : ReadBeF32(mem, player_dyn_addr + 452u);
        const float max_rads =
            use_coherent_hud ? player_coherent->max_rads : ReadBeF32(mem, player_dyn_addr + 456u);
        const float spd =
            use_coherent_hud ? player_coherent->speed_mps : ReadBeF32(mem, player_dyn_addr + 3128u);
        const uint8_t raw_gear =
            use_coherent_hud ? player_coherent->raw_gear : ReadU8(mem, player_dyn_addr + 2240u);
        if (!DecodeFh2TachAndGear(rpm_rads, red_rads, max_rads, spd, raw_gear, hud.rpm,
                                  hud.redline_rpm, hud.max_rpm, hud.speed_mps, hud.gear)) {
          hud.rpm = 900.0f;
          hud.redline_rpm = 7000.0f;
          hud.max_rpm = 8500.0f;
          hud.speed_mps = 0.0f;
          hud.gear = 0;
        }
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
          // Verified FH2 TU2 CRaceStatistics singleton (0x83446B2C, standings vector at +1832/+1836,
          // CRaceStatRecord place at +140, total_cars at +141, driver_name at +40, model_short at +44).
          const uint32_t stats = ReadGuestPtr(mem, Fh2CarL4Layout::kRaceStatsSingletonAddr, 2096u);
          if (stats) {
            const uint32_t sb = ReadBeU32(mem, stats + Fh2CarL4Layout::kRaceStatsStandingsBeginOfs);
            const uint32_t se = ReadBeU32(mem, stats + Fh2CarL4Layout::kRaceStatsStandingsEndOfs);
            if (se > sb && ((se - sb) & 3u) == 0u && (se - sb) <= 128u &&
                GuestReadable(mem, sb, se - sb)) {
              const uint32_t rec_cnt = (se - sb) / 4u;
              uint32_t lb_n = 0u;
              double rec_times[SceneSnapshot::kMaxCars]{};
              uint32_t rec_cars[SceneSnapshot::kMaxCars]{};
              for (uint32_t ri = 0u; ri < rec_cnt; ++ri) {
                const uint32_t rec = ReadGuestPtr(mem, sb + ri * 4u, 176u);
                if (!rec) continue;
                const uint32_t rec_car = ReadBeU32(mem, rec + Fh2CarL4Layout::kRaceStatRecordCarOfs);
                const uint8_t rec_place = ReadU8(mem, rec + Fh2CarL4Layout::kRaceStatRecordPlaceOfs);
                const uint8_t rec_total =
                    ReadU8(mem, rec + Fh2CarL4Layout::kRaceStatRecordTotalCarsOfs);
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
        // Verified TU2 CHudInterfaceComponent (0x834467B4), CFameManager (world + 224),
        // CRaceFeatComponent (0x834467D8), Bucket List / Road Trip, and CCar WrongWay (+15524/+15528).
        const Fh2HudInterfaceProbeResult hud_iface = ProbeFh2HudInterfaceStatuses(
            mem, hud, h_ext, last_notify_status_ptr_, notify_seq_, notify_age_s_, out.dt_sec);
        // Populate retail 947_HUD::RadioStation toast 100% authoritatively from TU2
        // CHudStatusRadio (0x82022680) presence in CHudInterfaceComponent (sub_8295C588 ->
        // sub_827A4528 -> sub_825C02E0): under AUTH_HUD, native_popup_visible NEVER triggers
        // spurious boot RADIO OFF or early HORIZON PULSE ghost toasts before TU2 delay_sec.
        {
          lavender_shift::native_audio::forzatech_audio_bridge::RadioHudSnapshot rh{};
          const bool has_native_rh =
              lavender_shift::native_audio::forzatech_audio_bridge::GetRadioHudSnapshot(rh);
          int32_t off_idx = lavender_shift::native_audio::Fh2AudioL7Layout::kRadioOffIndex;
          const int32_t guest_st = lavender_shift::guest_native::GetGuestRadioStation(&off_idx);
          const bool guest_radio_safe =
              hud_iface.has_radio_status &&
              !ContainsForbiddenFh1HudString(hud_iface.radio_track) &&
              !ContainsForbiddenFh1HudString(hud_iface.radio_artist);
          (void)lavender_shift::native_audio::MergeFh2RadioHudState(
              hud_iface.component_valid, guest_radio_safe, hud_iface.radio_station_id,
              hud_iface.radio_track, hud_iface.radio_artist, guest_st, off_idx, has_native_rh,
              rh.station_id, rh.off, rh.popup_visible, rh.popup_alpha, rh.track, rh.artist, hud);
        }
        ProbeFh2FameSkillsAndState(mem, world, hud_iface.has_feat_chain, hud, h_ext);
        if (player_car_addr != 0u &&
            GuestReadable(mem, player_car_addr + Fh2HudL6Layout::kCarWrongWayTimerOfs, 8u)) {
          const float ww_s = ReadBeF32(mem, player_car_addr + Fh2HudL6Layout::kCarWrongWayTimerOfs);
          const float cw_s =
              ReadBeF32(mem, player_car_addr + Fh2HudL6Layout::kCarCorrectWayTimerOfs);
          hud.wrong_way = ComputeFh2WrongWay(hud.in_race != 0u, ww_s, cw_s) ? 1u : 0u;
        }
        if (hud_iface.component_valid) {
          out.frame_flags |= SHIFT_FRAME_FLAG_AUTH_HUD;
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
        {
          const uint32_t poi_begin = blips;
          const uint64_t poi_now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                   std::chrono::steady_clock::now().time_since_epoch())
                                                   .count());
          const uint8_t state_tag =
              uint8_t((hud.in_race ? 1u : 0u) | ((hud.prompt_title[0] != '\0') ? 2u : 0u));
          if (ShouldRefreshRetailMapPoi(map_poi_probe_cache_.valid, poi_now_ns,
                                        map_poi_probe_cache_.last_ns, out.cars[0].position[0],
                                        out.cars[0].position[2], map_poi_probe_cache_.last_x,
                                        map_poi_probe_cache_.last_z, out.track_id,
                                        map_poi_probe_cache_.last_track, out.game_mode,
                                        map_poi_probe_cache_.last_mode, state_tag,
                                        map_poi_probe_cache_.last_state_tag)) {
            auto built_markers = std::make_shared<std::vector<Fh2WorldMarker>>();
            ProbeFh2ActivitiesAndRoadTrip(mem, out.cars[0].position, hud.in_race != 0u, hud, h_ext,
                                          out.hud_blips, blips, SceneSnapshot::kMaxBlips,
                                          built_markers.get());
            out.world_markers_ptr = built_markers;
            map_poi_probe_cache_.valid = true;
            map_poi_probe_cache_.last_ns = poi_now_ns;
            map_poi_probe_cache_.last_x = out.cars[0].position[0];
            map_poi_probe_cache_.last_z = out.cars[0].position[2];
            map_poi_probe_cache_.last_track = out.track_id;
            map_poi_probe_cache_.last_mode = out.game_mode;
            map_poi_probe_cache_.last_state_tag = state_tag;
            map_poi_probe_cache_.cached_poib.assign(out.hud_blips + poi_begin,
                                                    out.hud_blips + blips);
            map_poi_probe_cache_.cached_world_markers = std::move(built_markers);
            std::memcpy(map_poi_probe_cache_.cached_road_trip_dest, h_ext.road_trip_dest,
                        sizeof(map_poi_probe_cache_.cached_road_trip_dest));
            map_poi_probe_cache_.cached_prompt_has_world_pos = hud.prompt_has_world_pos;
            std::memcpy(map_poi_probe_cache_.cached_prompt_world_pos, hud.prompt_world_pos,
                        sizeof(map_poi_probe_cache_.cached_prompt_world_pos));
            map_poi_probe_cache_.cached_prompt_icon_id = hud.prompt_icon_id;
          } else {
            const uint32_t room =
                (blips < SceneSnapshot::kMaxBlips) ? (SceneSnapshot::kMaxBlips - blips) : 0u;
            const uint32_t np =
                uint32_t(std::min<size_t>(map_poi_probe_cache_.cached_poib.size(), room));
            if (np > 0u) {
              std::memcpy(out.hud_blips + blips, map_poi_probe_cache_.cached_poib.data(),
                          np * sizeof(ShiftMinimapBlip));
              blips += np;
            }
            out.world_markers_ptr = map_poi_probe_cache_.cached_world_markers;
            if (h_ext.road_trip_dest[0] == '\0' &&
                map_poi_probe_cache_.cached_road_trip_dest[0] != '\0') {
              std::memcpy(h_ext.road_trip_dest, map_poi_probe_cache_.cached_road_trip_dest,
                          sizeof(h_ext.road_trip_dest));
            }
            if (hud.prompt_title[0] != '\0' && hud.prompt_has_world_pos == 0u &&
                map_poi_probe_cache_.cached_prompt_has_world_pos != 0u) {
              std::memcpy(hud.prompt_world_pos, map_poi_probe_cache_.cached_prompt_world_pos,
                          sizeof(hud.prompt_world_pos));
              hud.prompt_has_world_pos = 1u;
              if (hud.prompt_icon_id == 0xFFu) {
                hud.prompt_icon_id = map_poi_probe_cache_.cached_prompt_icon_id;
              }
            }
          }
        }
        hud.blip_count = blips;
        if (!ValidateFh2HorizonHudExt(h_ext)) {
          h_ext = {};
        }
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
      out.hud.enabled = (!hud_hidden && !out.is_paused && !out.host_ui_open) ? 1u : 0u;
      const bool in_supported_mode =
          (mode == 3u || mode == 17u || mode == 18u || mode == 20u);
      // Restrict Stage 4 native HUD to verified FH2 TU2 driving modes (3=Race, 17=FreeRoam, 18=Event).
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
        ai.is_paused = pause_open || host_ui_open;
        ai.is_rewinding = out.is_rewinding;
        ai.in_race = out.hud.in_race != 0u;
        ai.is_cockpit = (out.camera_mode == 2u);
        ai.camera_view = (out.camera_mode == 2u)
                             ? 1u
                             : ((out.camera_mode == 3u) ? 2u
                                                        : ((out.camera_mode == 4u) ? 3u : 0u));
        ai.track_id = out.track_id;
        ai.time_of_day_sec = out.time_of_day_sec;
        ai.dt_sec = out.dt_sec;
        {
          const uint32_t q = REXCVAR_GET(lavender_native_renderer_quality);
          const bool strict_retail = IsParityStrictRetailEnabled();
          const bool xb1_audio_on = REXCVAR_GET(lavender_native_xb1_audio);
          ai.xb1_quality_preset = ResolveXb1AudioQualityPreset(q, strict_retail, xb1_audio_on);
          const bool ng_weather =
              !strict_retail && xb1_audio_on && (q != SHIFT_RENDER_QUALITY_RETAIL) &&
              (q == SHIFT_RENDER_QUALITY_NEXTGEN || q == kQualityRetailNextGen ||
               (q == SHIFT_RENDER_QUALITY_CUSTOM && REXCVAR_GET(lavender_native_weather) > 0u));
          if (ng_weather && !is_showroom_track) {
            const uint32_t wp = REXCVAR_GET(lavender_native_weather_preset);
            const double wov = REXCVAR_GET(lavender_native_wetness_override);
            if (wov >= 0.0) {
              const float w = float(std::clamp(wov, 0.0, 1.0));
              ai.weather_rain_intensity =
                  (w > 0.40f) ? std::clamp((w - 0.30f) / 0.70f, 0.0f, 1.0f) : 0.0f;
              ai.weather_storm_weight =
                  (wp == 4u) ? ai.weather_rain_intensity : (ai.weather_rain_intensity * 0.5f);
            } else if (wp == 4u) {
              ai.weather_rain_intensity = 1.0f;
              ai.weather_storm_weight = 1.0f;
            } else if (wp == 3u) {
              ai.weather_rain_intensity = 0.55f;
              ai.weather_storm_weight = 0.25f;
            }
          }
        }
        ai.has_dyn_snapshots = have_dyn_snaps;
        ai.has_auth_mix = have_auth_mix;
        for (int c = 0; c < 22; ++c) ai.auth_category_gains[c] = auth_gains_arr[size_t(c)];
        for (int g = 0; g < 10; ++g) ai.dyn_snapshots[g] = all_dyn_snaps[g];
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
        ai.active_aero_deploy = out.cars[0].active_aero_deploy;
        for (int k = 0; k < 3; ++k) {
          ai.position[k] = float(out.cars[0].position[k]);
          ai.velocity[k] = out.cars[0].velocity[k];
          ai.right[k] = player_rx[k];
          ai.forward[k] = player_rz[k];
        }
        if (camera_valid) {
          ai.has_camera_pose = true;
          ai.camera_position[0] = float(out.eye_d[0]);
          ai.camera_position[1] = float(out.eye_d[1]);
          ai.camera_position[2] = float(out.eye_d[2]);
          ai.camera_right[0] = v_guest[0];
          ai.camera_right[1] = v_guest[4];
          ai.camera_right[2] = v_guest[8];
          ai.camera_forward[0] = v_guest[2];
          ai.camera_forward[1] = v_guest[6];
          ai.camera_forward[2] = v_guest[10];
        }
        ai.rpm = double(out.hud.rpm);
        ai.idle_rpm = 850.0;
        ai.redline_rpm = double(out.hud.redline_rpm);
        const float thr = player_dyn_addr ? ReadBeF32(mem, player_dyn_addr + 3904u) : 0.0f;
        ai.throttle = std::isfinite(thr) ? std::clamp(double(thr), 0.0, 1.0) : 0.0;
        if (player_dyn_addr) {
          const float raw_tq = ReadBeF32(
              mem, player_dyn_addr +
                       lavender_shift::native_audio::Fh2AudioL7Layout::kCarDynamicsEngineTorqueOfs);
          ai.has_engine_torque =
              lavender_shift::native_audio::DecodeFh2EngineTorque(raw_tq, ai.engine_torque);
        }
        {
          lavender_shift::guest_native::GuestRadio3dSource r3d{};
          if (lavender_shift::guest_native::GetGuestRadio3dSource(r3d)) {
            ai.has_radio_3d_source = true;
            ai.radio_3d_active = r3d.active;
            ai.radio_3d_pos[0] = r3d.pos[0];
            ai.radio_3d_pos[1] = r3d.pos[1];
            ai.radio_3d_pos[2] = r3d.pos[2];
            ai.radio_3d_min_dist = r3d.min_dist;
            ai.radio_3d_max_dist = r3d.max_dist;
          }
        }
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
        // Verified FH2 TU2 dynamics.idle_angvel is at dyn + 1228.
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
          if (oc.media_name[0] != '\0') {
            std::snprintf(o.media_name, sizeof(o.media_name), "%s", oc.media_name);
          }
          o.idle_rpm = 850.0f;
          o.redline_rpm = 7500.0f;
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
    out.valid_3d = ShouldAllowNativeValid3d(player_idx != UINT32_MAX, out.load_game_ready,
                                            camera_valid, is_showroom_track, pause_open,
                                            rewind_active, game_view_active, narrow_view,
                                            host_ui_open, false, true, map_active);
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
    bool start_split_zero_xenos = false;
    rex::system::NativeVulkanDeviceInfo dev_copy{};
    MountConfig mount_copy{};
    {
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
      const bool is_native = (REXCVAR_GET(lavender_native_renderer) == "native");
      const uint32_t cmp = REXCVAR_GET(lavender_native_renderer_compare);
      if (is_native || cmp != 0u) {
        const bool want_zero_xenos =
            is_native && cmp == 0u && !IsParityBundleConfigured() &&
            ui4_bridge::Ui4PassiveBridge::Instance().IsNativeElideEnabled();
        if (want_zero_xenos && !ctx_ && !shutting_down_.load(std::memory_order_acquire) &&
            !init_started_.exchange(true, std::memory_order_acq_rel)) {
          start_split_zero_xenos = true;
          dev_copy = dev_info_;
          mount_copy = mount_;
        } else {
          StartAsyncInitLocked();
        }
      }
    }
    if (start_split_zero_xenos) {
      // Phase 1 (<50 ms): dlopen + shift_render_create(DEFER_3D) + set_graphics synchronously
      // so FMV and Zero-Xenos UI4 engage before Frame 0 with zero boot stall, then run Phase 2
      // (mount_content + prewarm_ex) asynchronously on init_thread_ during guest boot & intro FMVs.
      StartSplitPhaseInit(dev_copy, mount_copy);
    }
  }

  void OnDeviceShutdown() {
    if (shutting_down_.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    g_renderer_ready.store(false, std::memory_order_release);
    g_phase1_ready.store(false, std::memory_order_release);
    g_bypass_active.store(false, std::memory_order_release);
    g_full_bypass_active.store(false, std::memory_order_release);
    JoinInitThread();
    JoinPrimeThread();
    livery_worker_.Stop();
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
    bool started_prime = false;
    for (uint32_t entry = begin; entry < end; entry += 4u) {
      const uint32_t car = ReadGuestPtr(mem, entry, 12448u);
      if (!car) continue;
      const uint32_t driver_type = ReadBeU32(mem, car + Fh2CarL4Layout::kCarDriverTypeOfs);
      // NC-1: Restrict PrewarmPlayerCar strictly to the player car (driver_type == 0).
      // AI/traffic/drivatar cars are already streamed asynchronously by resolve_car_asset
      // with for_player=false and prefer_slod=(driver_type == 4).
      if (driver_type != 0u) continue;
      const int32_t cid = int32_t(ReadBeU32(mem, car + Fh2CarL4Layout::kCarIdOfs));
      char mname[64]{};
      ReadGuestMsvcString(mem, car + Fh2CarL4Layout::kCarMediaNameOfs, mname, sizeof(mname));
      if (cid > 0 || mname[0] != '\0') {
        PrewarmPlayerCar(cid, mname[0] ? mname : nullptr, car);
      }
      if (started_prime) continue;  // spawn prime focus uses player only
      if (!prime_running_.load(std::memory_order_acquire) &&
          !scene_primed_.load(std::memory_order_acquire)) {
        const uint32_t loader = ReadGuestPtr(mem, Fh2VfxL5Layout::kLoadGameSingleton, 4u);
        const bool load_game_ready =
            loader && (ReadBeU32(mem, loader) == Fh2VfxL5Layout::kLoadGameReadyState);
        const uint32_t dyn = ReadGuestPtr(mem, car + Fh2CarL4Layout::kCarDynamicsOfs, 3936u);
        const uint32_t body = dyn ? (dyn - Fh2CarL4Layout::kBodyFromDynDelta) : 0u;
        if (body && GuestReadable(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs, 12u)) {
          const double fx = double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs));
          const double fz = double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs + 8u));
          // Gate spawn priming on LoadGame == 24 so we NEVER waste 5s priming FH2's pre-save
          // default spawn (5637,-5912) before the car teleports to the real saved coordinates.
          if (ShouldStartFh2SpawnPrime(load_game_ready, fx, fz)) {
            if (loading_reprime_armed_.load(std::memory_order_acquire)) {
              const double lox = loading_origin_x_.load(std::memory_order_relaxed);
              const double loz = loading_origin_z_.load(std::memory_order_relaxed);
              const bool moved_far =
                  std::hypot(fx - lox, fz - loz) > Fh2PrimeSpawnPolicy::kFocusJumpReprimeMeters;
              const bool mode_changed =
                  (last_primed_mode_.load(std::memory_order_relaxed) != mode) ||
                  (last_primed_track_.load(std::memory_order_relaxed) != track_id);
              if (!moved_far && !mode_changed) {
                started_prime = true;
                continue;
              }
              loading_reprime_armed_.store(false, std::memory_order_release);
            }
            bool p_showroom = false;
            bool p_thumb = false;
            const char* want_world = ResolveWorldName(track_id, p_showroom, p_thumb);
            if (want_world) {
              last_primed_track_.store(track_id, std::memory_order_relaxed);
              last_primed_mode_.store(mode, std::memory_order_relaxed);
              MaybeStartPrimeSpawn(want_world, fx, fz, cid, mname[0] ? mname : nullptr, car);
              started_prime = true;
            }
          }
        }
      }
    }
  }

 public:
  void PrewarmPlayerCar(int32_t car_id, const char* media_name, uint64_t stable_id) {
    if (car_id <= 0 && (!media_name || !*media_name)) return;
    if (car_id > 0) {
      std::lock_guard<std::mutex> plk(prewarm_mutex_);
      if (prewarmed_car_ids_.count(car_id) != 0u) return;
    }
    if (!g_renderer_ready.load(std::memory_order_acquire)) {
      if (car_id > 0) pending_prewarm_car_id_.store(car_id, std::memory_order_release);
      return;
    }
    std::unique_lock<std::mutex> cl(ctx_mutex_, std::try_to_lock);
    if (!cl.owns_lock()) return;
    if (ctx_ && api_.prewarm_car) {
      (void)api_.prewarm_car(ctx_, car_id, media_name, stable_id);
      if (car_id > 0) {
        std::lock_guard<std::mutex> plk(prewarm_mutex_);
        if (prewarmed_car_ids_.size() >= 128u) prewarmed_car_ids_.clear();
        prewarmed_car_ids_.insert(car_id);
      }
    }
  }

  void NotifySaveDecrypted() { save_decrypted_.store(true, std::memory_order_release); }

  bool ShouldHoldLoadingScreenForPriming() const {
    if (!lavender_shift::native_renderer::forzatech_bridge::ShouldHoldLoadingScreenForPriming(
            REXCVAR_GET(lavender_native_renderer) == "native",
            REXCVAR_GET(lavender_native_renderer_compare),
            save_decrypted_.load(std::memory_order_acquire))) {
      return false;
    }
    if (scene_primed_.load(std::memory_order_acquire)) return false;
    if (g_bypass_active.load(std::memory_order_acquire)) return false;
    return true;
  }

  void RegisterLoadingScreenDeadline(uint32_t renderer_guest_addr) {
    if (!renderer_guest_addr) return;
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    if (has_primed_focus_.load(std::memory_order_acquire)) {
      loading_origin_x_.store(last_primed_x_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
      loading_origin_z_.store(last_primed_z_.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
      loading_reprime_armed_.store(true, std::memory_order_release);
      scene_primed_.store(false, std::memory_order_release);
      held_prime_start_ns_.store(0ull, std::memory_order_release);
    }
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

  void TriggerCollisionVfxEx(const double pos[3], const float normal[3], const float vel[3],
                             float rel_speed_mps, int32_t surface_index, bool is_scrape,
                             bool glass_shatter) {
    if (!g_renderer_ready.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) return;
    if (api_.trigger_collision_vfx_ex) {
      api_.trigger_collision_vfx_ex(ctx_, pos, normal, vel, rel_speed_mps, surface_index,
                                    is_scrape ? 1u : 0u, glass_shatter ? 1u : 0u);
    } else if (api_.trigger_collision_vfx) {
      api_.trigger_collision_vfx(ctx_, pos, normal, vel, rel_speed_mps, is_scrape ? 1u : 0u,
                                 glass_shatter ? 1u : 0u);
    }
  }

  void TriggerWorldVfx(uint32_t kind, const double pos[3], const float dir[3], float intensity) {
    if (!g_renderer_ready.load(std::memory_order_acquire) || !api_.trigger_world_vfx) return;
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) return;
    api_.trigger_world_vfx(ctx_, kind, pos, dir, intensity);
  }

  void SubmitUi4CommandStream(const ShiftUi4FixedFuncCommandStream* stream) {
    if (!stream ||
        (!g_renderer_ready.load(std::memory_order_acquire) &&
         !g_phase1_ready.load(std::memory_order_acquire)) ||
        !api_.submit_ui4_stream) {
      return;
    }
    // Latch a deep copy keyed by stream->frame_index so lockstep compare=4/5 always binds
    // the exact source-frame UI4 command stream matching Xenos LEFT (dt == 0).
    ui4_stream_latch_.Publish(*stream);
  }

  bool RenderNativeCarThumbnailRgba(const ShiftCarThumbnailDesc& desc,
                                    std::vector<uint8_t>& out_rgba, std::string* err_out) {
    out_rgba.clear();
    if (!g_renderer_ready.load(std::memory_order_acquire) || !api_.car_thumbnail_rgba) {
      if (err_out) *err_out = "shift_render_car_thumbnail_rgba not loaded";
      return false;
    }
    if (desc.width == 0u || desc.height == 0u) {
      if (err_out) *err_out = "invalid thumbnail dimensions";
      return false;
    }
    out_rgba.resize(size_t(desc.width) * size_t(desc.height) * 4u);
    char err_buf[256]{};
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) {
      out_rgba.clear();
      if (err_out) *err_out = "native render context is null";
      return false;
    }
    const int32_t rc = api_.car_thumbnail_rgba(ctx_, &desc, out_rgba.data(), out_rgba.size(),
                                               err_buf, sizeof(err_buf));
    if (rc != 0) {
      out_rgba.clear();
      if (err_out) *err_out = err_buf[0] ? std::string(err_buf) : ("rc=" + std::to_string(rc));
      return false;
    }
    return true;
  }

  bool SetCarDigitalGaugeRgba(uint64_t stable_id, const uint8_t* rgba, uint32_t width,
                              uint32_t height, std::string* err_out) {
    if (!g_renderer_ready.load(std::memory_order_acquire) || !api_.set_car_digital_gauge_rgba) {
      if (err_out) *err_out = "shift_render_set_car_digital_gauge_rgba not loaded";
      return false;
    }
    char err_buf[256]{};
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) {
      if (err_out) *err_out = "native render context is null";
      return false;
    }
    const int32_t rc = api_.set_car_digital_gauge_rgba(ctx_, stable_id, rgba, width, height,
                                                       err_buf, sizeof(err_buf));
    if (rc != 0 && err_out) {
      *err_out = err_buf[0] ? std::string(err_buf) : ("rc=" + std::to_string(rc));
    }
    return rc == 0;
  }

  bool SetCarDigitalGaugeBlocks(uint64_t stable_id, const uint8_t* data, size_t data_bytes,
                                uint32_t width, uint32_t height, uint32_t format,
                                std::string* err_out) {
    if (!g_renderer_ready.load(std::memory_order_acquire) || !api_.set_car_digital_gauge_blocks) {
      if (err_out) *err_out = "shift_render_set_car_digital_gauge_blocks not loaded";
      return false;
    }
    char err_buf[256]{};
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) {
      if (err_out) *err_out = "native render context is null";
      return false;
    }
    const int32_t rc = api_.set_car_digital_gauge_blocks(ctx_, stable_id, data, data_bytes, width,
                                                         height, format, err_buf, sizeof(err_buf));
    if (rc != 0 && err_out) {
      *err_out = err_buf[0] ? std::string(err_buf) : ("rc=" + std::to_string(rc));
    }
    return rc == 0;
  }

  void ClearCarDigitalGauge(uint64_t stable_id) {
    if (!g_renderer_ready.load(std::memory_order_acquire) || !api_.clear_car_digital_gauge) return;
    std::lock_guard<std::mutex> lock(ctx_mutex_);
    if (!ctx_) return;
    api_.clear_car_digital_gauge(ctx_, stable_id);
  }

 private:

  bool PlayerCarMovedFarFromPrimed() const {
    if (!has_primed_focus_.load(std::memory_order_acquire)) return false;
    auto* ks = rex::system::kernel_state();
    auto* mem = ks ? ks->memory() : nullptr;
    if (!mem) return false;
    const uint32_t world_raw = lavender_shift::render_settings::World();
    const uint32_t world = (world_raw && GuestReadable(mem, world_raw, 0x104u)) ? world_raw : 0u;
    if (!world) return false;
    const uint32_t begin = ReadBeU32(mem, world + 128u);
    const uint32_t end = ReadBeU32(mem, world + 132u);
    if (end <= begin || end - begin > 4u * 64u || !GuestReadable(mem, begin, end - begin)) {
      return false;
    }
    for (uint32_t entry = begin; entry < end; entry += 4u) {
      const uint32_t car = ReadGuestPtr(mem, entry, 12448u);
      if (!car) continue;
      if (ReadBeU32(mem, car + Fh2CarL4Layout::kCarDriverTypeOfs) != 0u) continue;
      const uint32_t dyn = ReadGuestPtr(mem, car + Fh2CarL4Layout::kCarDynamicsOfs, 3936u);
      if (!dyn) return false;
      const uint32_t body = dyn - Fh2CarL4Layout::kBodyFromDynDelta;
      if (!GuestReadable(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs, 12u)) return false;
      const double fx = double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs));
      const double fz = double(ReadBeF32(mem, body + Fh2CarL4Layout::kBodyWorldCgOfs + 8u));
      if (!std::isfinite(fx) || !std::isfinite(fz) || std::hypot(fx, fz) <= 2.0) return false;
      const double px = last_primed_x_.load(std::memory_order_relaxed);
      const double pz = last_primed_z_.load(std::memory_order_relaxed);
      return std::hypot(fx - px, fz - pz) > 250.0;
    }
    return false;
  }

  void MaybeReleaseHeldLoadingScreen() {
    uint32_t renderer = held_loading_renderer_.load(std::memory_order_acquire);
    if (!renderer) return;
    const uint64_t start_ns = held_loading_start_ns_.load(std::memory_order_acquire);
    const uint64_t prime_ns = held_prime_start_ns_.load(std::memory_order_acquire);
    const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    const bool ready = scene_primed_.load(std::memory_order_acquire);
    if (!ready && loading_reprime_armed_.load(std::memory_order_acquire) &&
        !prime_running_.load(std::memory_order_acquire) && (now_ns > start_ns) &&
        (now_ns - start_ns >= 1'200'000'000ull)) {
      loading_reprime_armed_.store(false, std::memory_order_release);
    }
    const bool prime_cap = (prime_ns != 0ull) && (now_ns > prime_ns) &&
                           (now_ns - prime_ns >= Fh2PrimeSpawnPolicy::kLoadingHoldPrimeCapNs);
    const bool outer_cap =
        (now_ns > start_ns) && (now_ns - start_ns >= Fh2PrimeSpawnPolicy::kLoadingHoldOuterCapNs);
    if (ready && !prime_cap && !outer_cap && PlayerCarMovedFarFromPrimed()) {
      scene_primed_.store(false, std::memory_order_release);
      ProbeGuestSpawnForPriming();
      return;
    }
    if (!ready && !prime_cap && !outer_cap) return;
    if (!held_loading_renderer_.compare_exchange_strong(renderer, 0u, std::memory_order_acq_rel)) {
      return;
    }
    held_prime_start_ns_.store(0ull, std::memory_order_release);
    auto* ks = rex::system::kernel_state();
    auto* mem = ks ? ks->memory() : nullptr;
    if (!mem || !GuestReadable(mem, renderer + 2088u, 8u)) return;
    // Clear FH2 loading screen minimum-time deadline (-1.0) so it exits immediately.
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
    priming_focus_x_.store(fx, std::memory_order_relaxed);
    priming_focus_z_.store(fz, std::memory_order_relaxed);
    has_priming_focus_.store(true, std::memory_order_release);
    prime_abort_requested_.store(false, std::memory_order_release);
    reprime_needed_.store(false, std::memory_order_release);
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
        bool prime_failed = false;
        bool aborted = false;
        for (int attempt = 0; attempt < Fh2PrimeSpawnPolicy::kMaxPollAttempts &&
                              !shutting_down_.load(std::memory_order_acquire);
             ++attempt) {
          if (prime_abort_requested_.load(std::memory_order_acquire)) {
            aborted = true;
            break;
          }
          {
            // Yield to ExecuteRecord when ctx_mutex_ is busy instead of stalling active
            // 3D frame recording on background prime polls, and finalize scene_primed_ in
            // the same critical section when ready != 0.
            std::unique_lock<std::mutex> cl(ctx_mutex_, std::try_to_lock);
            if (!cl.owns_lock()) {
              std::this_thread::sleep_for(std::chrono::milliseconds(2));
              continue;
            }
            if (!ctx_) {
              prime_failed = true;
              break;
            }
            if (!api_.prime_spawn) {
              active_world_name_ = wname;
              ready = 1u;
              scene_primed_.store(true, std::memory_order_release);
              break;
            }
            has_prime_api = true;
            if (api_.prime_spawn(ctx_, wname.c_str(), fx, fz, car_id,
                                 mname.empty() ? nullptr : mname.c_str(), stable_id, &ready, err,
                                 sizeof(err)) != 0) {
              REXLOG_WARN("ForzaTech prime_spawn failed ({}): {}", wname, err);
              prime_failed = true;
              break;
            }
            if (ready != 0u &&
                ShouldMarkFh2ScenePrimed(has_prime_api, ready, prime_failed,
                                         reprime_needed_.load(std::memory_order_acquire))) {
              const size_t at = wname.find('@');
              active_world_name_ = (at != std::string::npos) ? wname.substr(0, at) : wname;
              if (api_.reset_auto_exposure) api_.reset_auto_exposure(ctx_);
              if (std::isfinite(fx) && std::isfinite(fz) && std::hypot(fx, fz) > 2.0) {
                last_primed_x_.store(fx, std::memory_order_relaxed);
                last_primed_z_.store(fz, std::memory_order_relaxed);
                has_primed_focus_.store(true, std::memory_order_release);
              }
              loading_reprime_armed_.store(false, std::memory_order_release);
              scene_primed_.store(true, std::memory_order_release);
            }
          }
          if (ready != 0u) break;
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (has_prime_api && !shutting_down_.load(std::memory_order_acquire)) {
          if (ready == 0u && !aborted &&
              ShouldMarkFh2ScenePrimed(has_prime_api, ready, prime_failed,
                                       reprime_needed_.load(std::memory_order_acquire))) {
            std::lock_guard<std::mutex> cl(ctx_mutex_);
            if (ctx_) {
              const size_t at = wname.find('@');
              active_world_name_ = (at != std::string::npos) ? wname.substr(0, at) : wname;
              if (api_.reset_auto_exposure) api_.reset_auto_exposure(ctx_);
              if (std::isfinite(fx) && std::isfinite(fz) && std::hypot(fx, fz) > 2.0) {
                last_primed_x_.store(fx, std::memory_order_relaxed);
                last_primed_z_.store(fz, std::memory_order_relaxed);
                has_primed_focus_.store(true, std::memory_order_release);
              }
              loading_reprime_armed_.store(false, std::memory_order_release);
              scene_primed_.store(true, std::memory_order_release);
            }
          }
          const double prime_ms =
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                  .count();
          REXLOG_INFO(
              "ForzaTech prime_spawn complete ({}@{:.0f},{:.0f}, ready={}, failed={}, aborted={}) "
              "in {:.1f} ms",
              wname, fx, fz, ready != 0u, prime_failed ? 1 : 0, aborted ? 1 : 0, prime_ms);
          lavender_shift::diagnostics::RecordEvent(
              "native_renderer.prime_complete",
              {{"world", wname},
               {"ready", ready != 0u ? "1" : "0"},
               {"failed", prime_failed ? "1" : "0"},
               {"aborted", aborted ? "1" : "0"},
               {"prime_ms", fmt::format("{:.1f}", prime_ms)}});
        }
      }
      has_priming_focus_.store(false, std::memory_order_release);
      prime_running_.store(false, std::memory_order_release);
    });
  }

  bool RunPhase1Create(const rex::system::NativeVulkanDeviceInfo& dev_copy,
                       const MountConfig& mount_copy, bool defer_3d, RenderApi& out_api,
                       ShiftRenderContext*& out_ctx, ShiftNativeGraphicsDesc& out_gfx,
                       NativeFrameSizing& out_prewarm_sz, double& out_create_ms) {
    if (!out_api.Load()) return false;
    out_prewarm_sz = ComputeInitialPrewarmSizing();
    if (g_native_live_render_w.load(std::memory_order_relaxed) == 0u) {
      g_native_live_render_w.store(out_prewarm_sz.render_w, std::memory_order_relaxed);
      g_native_live_render_h.store(out_prewarm_sz.render_h, std::memory_order_relaxed);
      g_native_live_output_w.store(out_prewarm_sz.display_w, std::memory_order_relaxed);
      g_native_live_output_h.store(out_prewarm_sz.display_h, std::memory_order_relaxed);
    }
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
    desc.enabled_features =
        dev_copy.enabled_feature_bits | (defer_3d ? kShiftVkFeatDefer3dInit : 0u);
    desc.msaa = EffectiveNativeMsaa();
    desc.shadow_size = REXCVAR_GET(lavender_native_renderer_shadow_size);
    desc.shadow_cascades = REXCVAR_GET(lavender_native_renderer_shadow_cascades);
    desc.anisotropy = 16.0f;
    desc.rt_mode = uint8_t(REXCVAR_GET(lavender_native_renderer_rt));
    desc.quality_preset = uint8_t(REXCVAR_GET(lavender_native_renderer_quality));
    desc.reverse_z = 1u;
    std::string pcache_u8;
    const auto cache_base =
        !mount_copy.cache_dir.empty()
            ? mount_copy.cache_dir
            : (!lavender_shift::diagnostics::LogsDir().parent_path().empty()
                   ? (lavender_shift::diagnostics::LogsDir().parent_path() / "cache")
                   : std::filesystem::path{});
    if (!cache_base.empty()) {
      std::error_code ec;
      std::filesystem::create_directories(cache_base, ec);
      const auto cache_path = cache_base / "shift_forzatech_vk_cache.bin";
      pcache_u8 = cache_path.string();
      desc.pipeline_cache_path = pcache_u8.c_str();
    }

    out_ctx = nullptr;
    char err[512]{};
    const auto create_t0 = std::chrono::steady_clock::now();
    if (out_api.create(&desc, &out_ctx, err, sizeof(err)) != 0 || !out_ctx) {
      REXLOG_ERROR("ForzaTech native renderer create failed: {}", err);
      out_api.Unload();
      return false;
    }
    out_create_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - create_t0)
            .count();
    out_gfx = BuildNativeGraphicsDesc();
    if (out_api.set_graphics) {
      if (out_api.set_graphics(out_ctx, &out_gfx, err, sizeof(err)) != 0) {
        REXLOG_WARN("ForzaTech init set_graphics warning: {}", err);
      }
    }
    if (out_api.set_session_recording &&
        session_recording_enabled_.load(std::memory_order_acquire)) {
      out_api.set_session_recording(out_ctx, 1u);
    }
    {
      std::lock_guard<std::mutex> lock(fmv_mutex_);
      fmv_ctx_ = out_ctx;
      fmv_open_file_ = out_api.fmv_open_file;
      fmv_open_vfs_ = out_api.fmv_open_vfs;
      fmv_close_ = out_api.fmv_close;
      fmv_update_ = out_api.fmv_update;
      fmv_read_audio_stereo_ = out_api.fmv_read_audio_stereo;
      fmv_record_frame_ = out_api.fmv_record_frame;
      if (!pending_fmv_guest_path_.empty()) {
        const std::string pending = std::move(pending_fmv_guest_path_);
        pending_fmv_guest_path_.clear();
        (void)TryOpenNativeFmvLocked(pending);
      }
    }
    return true;
  }

  void RunPhase2MountAndPrewarm(const RenderApi& local_api, ShiftRenderContext* local_ctx,
                                const MountConfig& mount_copy,
                                const NativeFrameSizing& prewarm_sz, double create_ms,
                                std::chrono::steady_clock::time_point init_t0) {
    char err[512]{};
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
      mdesc.title_id = SHIFT_TITLE_FH2;
      mdesc.game_id = "fh2";
      mdesc.disc2_path = nullptr;
      mdesc.ribbon_name = nullptr;
      mdesc.world_name = local_api.prime_spawn ? nullptr : "anthem";
      mdesc.stream_radius_m = 0.0f;
      mdesc.tod_index = 0u;
      const auto mount_t0 = std::chrono::steady_clock::now();
      if (local_api.mount_content(local_ctx, &mdesc, err, sizeof(err)) != 0) {
        REXLOG_WARN("ForzaTech content mount warning ({}): {}", game_u8, err);
      } else {
        const double mount_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mount_t0)
                .count();
        REXLOG_INFO(
            "ForzaTech native renderer mounted FH2 content from {} (async, create={:.1f} ms, "
            "mount={:.1f} ms)",
            game_u8, create_ms, mount_ms);
      }
      if (!shutting_down_.load(std::memory_order_acquire)) {
        const auto prewarm_t0 = std::chrono::steady_clock::now();
        const uint32_t pw = prewarm_sz.render_w;
        const uint32_t ph = prewarm_sz.render_h;
        const uint8_t want_mv = IsTemporalUpscalerActive() ? 1u : 0u;
        if (local_api.prewarm_ex) {
          (void)local_api.prewarm_ex(local_ctx, pw, ph,
                                     uint32_t(VK_FORMAT_A2B10G10R10_UNORM_PACK32), want_mv, err,
                                     sizeof(err));
        } else if (local_api.prewarm) {
          (void)local_api.prewarm(local_ctx, pw, ph,
                                  uint32_t(VK_FORMAT_A2B10G10R10_UNORM_PACK32), err, sizeof(err));
        }
        const auto now = std::chrono::steady_clock::now();
        const double prewarm_ms =
            std::chrono::duration<double, std::milli>(now - prewarm_t0).count();
        const double total_ms =
            std::chrono::duration<double, std::milli>(now - init_t0).count();
        REXLOG_INFO("ForzaTech native renderer prewarm {}x{} done ({:.1f} ms; total={:.1f} ms)",
                    pw, ph, prewarm_ms, total_ms);
      }
    }
  }

  void StartSplitPhaseInit(const rex::system::NativeVulkanDeviceInfo& dev_copy,
                           const MountConfig& mount_copy) {
    const auto init_t0 = std::chrono::steady_clock::now();
    RenderApi local_api{};
    ShiftRenderContext* local_ctx = nullptr;
    ShiftNativeGraphicsDesc init_gfx{};
    NativeFrameSizing prewarm_sz{};
    double create_ms = 0.0;
    if (!RunPhase1Create(dev_copy, mount_copy, /*defer_3d=*/true, local_api, local_ctx, init_gfx,
                         prewarm_sz, create_ms)) {
      init_started_.store(false, std::memory_order_release);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      api_ = local_api;
      ctx_ = local_ctx;
      applied_msaa_ = init_gfx.msaa;
      applied_shadow_size_ = init_gfx.shadow_size;
      applied_shadow_cascades_ = init_gfx.shadow_cascades;
      applied_rt_ = init_gfx.rt_mode;
      applied_quality_ = init_gfx.quality_preset;
      applied_quality_atomic_.store(init_gfx.quality_preset, std::memory_order_relaxed);
      gfx_debouncer_.SeedApplied(init_gfx);
      applied_gfx_desc_ = init_gfx;
      has_applied_gfx_desc_ = true;
    }
    g_phase1_ready.store(true, std::memory_order_release);
    const bool ui4_ready = IsNativeUi4ExecutorReady();
    ui4_bridge::Ui4PassiveBridge::Instance().SetNativeExecutorReady(ui4_ready);
    const bool engage =
        ui4_ready && ui4_bridge::Ui4PassiveBridge::Instance().IsNativeElideEnabled();
    SyncReadbackTargetsForZeroXenos(engage);
    if (engage) {
      SetBypassState(true, true);
    }
    REXLOG_INFO(
        "ForzaTech Phase 1 ready (UI4+FMV active in {:.1f} ms); mounting FH2 3D content "
        "asynchronously",
        create_ms);
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutting_down_.load(std::memory_order_acquire)) return;
    init_thread_ = std::thread([this, local_api, local_ctx, mount_copy, prewarm_sz, create_ms,
                                init_t0]() {
      RunPhase2MountAndPrewarm(local_api, local_ctx, mount_copy, prewarm_sz, create_ms, init_t0);
      if (shutting_down_.load(std::memory_order_acquire)) return;
      g_renderer_ready.store(true, std::memory_order_release);
      ui4_bridge::Ui4PassiveBridge::Instance().SetNativeExecutorReady(IsNativeUi4ExecutorReady());
      const int32_t queued_car = pending_prewarm_car_id_.exchange(0, std::memory_order_acq_rel);
      if (queued_car > 0) {
        PrewarmPlayerCar(queued_car, nullptr, 0u);
      }
    });
  }

  void InitRendererBackground(const rex::system::NativeVulkanDeviceInfo& dev_copy,
                              const MountConfig& mount_copy) {
    const auto init_t0 = std::chrono::steady_clock::now();
    RenderApi local_api{};
    ShiftRenderContext* local_ctx = nullptr;
    ShiftNativeGraphicsDesc init_gfx{};
    NativeFrameSizing prewarm_sz{};
    double create_ms = 0.0;
    if (!RunPhase1Create(dev_copy, mount_copy, /*defer_3d=*/false, local_api, local_ctx, init_gfx,
                         prewarm_sz, create_ms)) {
      return;
    }
    RunPhase2MountAndPrewarm(local_api, local_ctx, mount_copy, prewarm_sz, create_ms, init_t0);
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
      applied_msaa_ = init_gfx.msaa;
      applied_shadow_size_ = init_gfx.shadow_size;
      applied_shadow_cascades_ = init_gfx.shadow_cascades;
      applied_rt_ = init_gfx.rt_mode;
      applied_quality_ = init_gfx.quality_preset;
      applied_quality_atomic_.store(init_gfx.quality_preset, std::memory_order_relaxed);
      gfx_debouncer_.SeedApplied(init_gfx);
      applied_gfx_desc_ = init_gfx;
      has_applied_gfx_desc_ = true;
    }
    g_phase1_ready.store(true, std::memory_order_release);
    g_renderer_ready.store(true, std::memory_order_release);
    ui4_bridge::Ui4PassiveBridge::Instance().SetNativeExecutorReady(IsNativeUi4ExecutorReady());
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
    const ShiftNativeGraphicsDesc init_gfx = BuildNativeGraphicsDesc();
    if (api_.set_graphics) {
      if (api_.set_graphics(ctx_, &init_gfx, err, sizeof(err)) != 0) {
        REXLOG_WARN("ForzaTech init set_graphics warning: {}", err);
      }
      gfx_debouncer_.SeedApplied(init_gfx);
      applied_gfx_desc_ = init_gfx;
      has_applied_gfx_desc_ = true;
      applied_msaa_ = init_gfx.msaa;
      applied_shadow_size_ = init_gfx.shadow_size;
      applied_shadow_cascades_ = init_gfx.shadow_cascades;
      applied_rt_ = init_gfx.rt_mode;
      applied_quality_ = init_gfx.quality_preset;
      applied_quality_atomic_.store(init_gfx.quality_preset, std::memory_order_relaxed);
    }
    if (api_.set_session_recording && session_recording_enabled_.load(std::memory_order_acquire)) {
      api_.set_session_recording(ctx_, 1u);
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
      mdesc.title_id = SHIFT_TITLE_FH2;
      mdesc.game_id = "fh2";
      mdesc.disc2_path = nullptr;
      mdesc.ribbon_name = nullptr;
      mdesc.world_name = "anthem";
      mdesc.stream_radius_m = 0.0f;
      mdesc.tod_index = 0u;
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
    for (auto& t : hud_targets_) {
      if (t.view && vkDestroyImageView_) vkDestroyImageView_(dev, t.view, nullptr);
      if (t.image && vkDestroyImage_) vkDestroyImage_(dev, t.image, nullptr);
      if (t.memory && vkFreeMemory_) vkFreeMemory_(dev, t.memory, nullptr);
      t = {};
    }
  }

  bool EnsureTargetLocked(TargetSlot& t, uint32_t w, uint32_t h,
                          VkFormat format = VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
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
    ici.format = format;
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
    ivci.format = format;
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
    {
      std::lock_guard<std::mutex> plk(prewarm_mutex_);
      prewarmed_car_ids_.clear();
    }
    for (uint32_t i = 0u; i < kTargetSlots; ++i) {
      payloads_[i].snap_hold.reset();
    }
    {
      std::lock_guard<std::mutex> slk(snap_ring_mutex_);
      for (auto& s : snap_ring_) s.reset();
      last_valid_snap_.reset();
      ring_write_ = 0u;
    }
    last_depth_view_.store(0u, std::memory_order_relaxed);
    last_motion_view_.store(0u, std::memory_order_relaxed);
    last_depth_w_.store(0u, std::memory_order_relaxed);
    last_depth_h_.store(0u, std::memory_order_relaxed);
  }

  std::shared_ptr<SceneSnapshot> AcquireSnapshotSlot() {
    std::lock_guard<std::mutex> slk(snap_ring_mutex_);
    for (uint32_t attempt = 0u; attempt < kSnapPoolCapacity; ++attempt) {
      const uint32_t idx = (snap_pool_cursor_ + attempt) % kSnapPoolCapacity;
      auto& slot = snap_pool_[idx];
      if (!slot) {
        slot = std::make_shared<SceneSnapshot>();
        snap_pool_cursor_ = (idx + 1u) % kSnapPoolCapacity;
        return slot;
      }
      if (slot.use_count() == 1) {
        std::atomic_thread_fence(std::memory_order_acquire);
        snap_pool_cursor_ = (idx + 1u) % kSnapPoolCapacity;
        return slot;
      }
    }
    return std::make_shared<SceneSnapshot>();
  }

  bool HasLastValidSnap() {
    std::lock_guard<std::mutex> slk(snap_ring_mutex_);
    return last_valid_snap_ != nullptr;
  }

  struct RecordPayload {
    BridgeState* self = nullptr;
    std::shared_ptr<const SceneSnapshot> snap_hold;
    SceneSnapshot snap{};
    TargetSlot target{};
    TargetSlot hud_target{};
    bool want_motion = false;
    bool is_fmv = false;
    bool draw_native_hud = false;
    bool hud_only_diff = false;
    bool separate_hud_overlay = false;
    bool ui4_owns_hud = false;
    bool camera_cut = false;
    bool ui4_lockstep_exact = false;
    uint64_t ui4_frame_seq = 0u;
    float jitter_x = 0.0f;
    float jitter_y = 0.0f;
  };

  static std::string NormalizeFmvRelPath(std::string_view guest_path) {
    std::string rel(guest_path);
    const auto colon = rel.find(':');
    if (colon != std::string::npos) rel = rel.substr(colon + 1);
    while (!rel.empty() && (rel.front() == '\\' || rel.front() == '/')) rel.erase(rel.begin());
    std::replace(rel.begin(), rel.end(), '\\', '/');
    return rel;
  }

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
    active_fmv_rel_path_.clear();
    if (fmv_ctx_ && fmv_close_) fmv_close_(fmv_ctx_);
    has_fmv_clock_ = false;
  }

  bool TryOpenNativeFmvLocked(std::string_view guest_path) {
    if (!fmv_ctx_ || (!fmv_open_file_ && !fmv_open_vfs_) || !fmv_update_ || !fmv_record_frame_) {
      return false;
    }
    const std::string rel = NormalizeFmvRelPath(guest_path);
    if (g_native_fmv_active.load(std::memory_order_acquire) &&
        !g_native_fmv_finished.load(std::memory_order_acquire) && active_fmv_rel_path_ == rel) {
      return true;  // Deduplicate repeated guest open calls for the active FMV.
    }
    char err[256]{};
    bool opened = false;
    if (fmv_open_file_ && !mount_.game_root.empty()) {
      std::filesystem::path host_path = mount_.game_root / std::filesystem::path(rel);
      std::error_code ec;
      if (std::filesystem::exists(host_path, ec)) {
        const std::string host_u8 = host_path.string();
        if (fmv_open_file_(fmv_ctx_, host_u8.c_str(), "EN", 1280u, 720u, 0u, err, sizeof(err)) ==
            0) {
          opened = true;
        }
      }
    }
    if (!opened && fmv_open_vfs_) {
      if (fmv_open_vfs_(fmv_ctx_, rel.c_str(), "EN", 1280u, 720u, 0u, err, sizeof(err)) == 0) {
        opened = true;
      }
    }
    if (!opened) {
      REXLOG_WARN("ForzaTech native FMV open failed ({}): {}", rel, err);
      return false;
    }
    active_fmv_rel_path_ = rel;
    g_native_fmv_finished.store(false, std::memory_order_release);
    g_native_fmv_active.store(true, std::memory_order_release);
    has_fmv_clock_ = false;
    lavender_shift::guest_native::SetNativeFmvAudioSource(&ReadNativeFmvAudioThunk, this);
    REXLOG_INFO("ForzaTech native FMV started: {}", rel);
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
    // BF-3: Retain a local shared_ptr reference so the snapshot stays immutable
    // for the entire duration of ExecuteRecord regardless of Guest frame rate.
    const std::shared_ptr<const SceneSnapshot> snap_guard = p.snap_hold;
    const SceneSnapshot& psnap = snap_guard ? *snap_guard : p.snap;
    const uint8_t hud_diff_mode =
        ResolveHudOnlyDiffMode(p.hud_only_diff, p.separate_hud_overlay, p.ui4_owns_hud);
    // Pure 2D/UI4 frames (title screen, loading screen, menus during Phase-2 init or spawn
    // priming) take shift_render_record_frame's lock-free record_hud_only_diff_frame fast path,
    // touching only dedicated UI4 state and never racing with prime_thread_ or Phase-2 mount.
    // Skipping ctx_mutex_ here eliminates the 844-955 ms spawn lockout while prime_thread_ runs.
    const bool pure_2d_ui4_lockfree =
        p.hud_only_diff && (hud_diff_mode == 1u) && (psnap.car_count == 0u);
    const auto t_lock0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> cl(ctx_mutex_, std::defer_lock);
    if (!pure_2d_ui4_lockfree) {
      cl.lock();
    }
    const auto t_lock1 = std::chrono::steady_clock::now();
    if (!ctx_ || !api_.record_frame || shutting_down_.load(std::memory_order_acquire)) return;
    const bool phase2_active = g_renderer_ready.load(std::memory_order_acquire);
    if (phase2_active && !p.hud_only_diff) {
      SyncHotReloadAndLiveryLocked(psnap);
    }
    const auto t_sync1 = std::chrono::steady_clock::now();
    if (phase2_active && !p.hud_only_diff &&
        (p.camera_cut || reset_exposure_on_reentry_.exchange(false, std::memory_order_acq_rel)) &&
        api_.reset_auto_exposure) {
      api_.reset_auto_exposure(ctx_);
    }
    ShiftFrameDesc fd{};
    fd.frame_seq = psnap.seq;
    std::memcpy(fd.view_proj_d, psnap.view_proj_d, sizeof(fd.view_proj_d));
    std::memcpy(fd.eye_d, psnap.eye_d, sizeof(fd.eye_d));
    fd.near_plane = psnap.near_plane;
    fd.far_plane = psnap.far_plane;
    fd.proj00 = psnap.proj00;
    fd.proj11 = psnap.proj11;
    if (p.target.width > 0u && p.target.height > 0u) {
      fd.jitter_uv_x = p.jitter_x / float(p.target.width);
      fd.jitter_uv_y = p.jitter_y / float(p.target.height);
    }
    // Advance real_time_sec continuously on every presented host frame (144 Hz smooth)
    // when unpaused so animated props, flags, foliage, and crowds never step at 30 Hz.
    const auto anim_now = std::chrono::steady_clock::now();
    float smooth_dt = psnap.dt_sec;
    if (has_host_anim_clock_ && !psnap.is_paused) {
      const float host_dt = std::clamp(
          std::chrono::duration<float>(anim_now - last_host_anim_tp_).count(), 0.001f, 0.1f);
      host_anim_time_s_ += host_dt;
      smooth_dt = host_dt;
    } else if (!has_host_anim_clock_) {
      host_anim_time_s_ = psnap.real_time_sec;
      has_host_anim_clock_ = true;
    }
    last_host_anim_tp_ = anim_now;
    fd.time_of_day_sec = psnap.time_of_day_sec;
    fd.tod_index = 0u;
    fd.real_time_sec = host_anim_time_s_;
    fd.dt_sec = smooth_dt;
    fd.is_paused = psnap.is_paused ? 1u : 0u;
    fd.is_showroom = psnap.is_showroom ? 1u : 0u;
    fd.want_motion_vectors = p.want_motion ? 1u : 0u;
    fd.track_id = psnap.track_id;
    fd.game_mode = psnap.game_mode;
    fd.camera_mode = psnap.camera_mode;
    fd.is_rewinding = psnap.is_rewinding ? 1u : 0u;
    fd.race_started = psnap.race_started ? 1u : 0u;
    if (psnap.is_showroom) {
      fd.gameplay_phase = SHIFT_GAMEPLAY_PHASE_SHOWROOM;
    } else if (psnap.game_mode == 3u || psnap.game_mode == 18u) {
      fd.gameplay_phase =
          psnap.race_started ? SHIFT_GAMEPLAY_PHASE_RACING : SHIFT_GAMEPLAY_PHASE_PRERACE_GRID;
    } else {
      fd.gameplay_phase = SHIFT_GAMEPLAY_PHASE_FREEROAM;
    }
    // Xbox 360 FH2 TU2 sub_82688030 ONLY evaluates TimeOfDayA; never blend TimeOfDayB.
    fd.tod_preset_b_active = 0u;
    fd.tod_preset_blend = 0.0f;
    if (phase2_active && !p.hud_only_diff && api_.trigger_world_vfx &&
        (psnap.game_mode == 3u || psnap.game_mode == 18u)) {
      if (psnap.race_started && !prev_race_started_vfx_ && psnap.car_count > 0u) {
        const float up_dir[3] = {0.0f, 1.0f, 0.0f};
        if (psnap.checkpoint_count > 0u) {
          const auto& cp = psnap.checkpoints[0];
          const double pa[3] = {cp.indicator_a[0], cp.indicator_a[1], cp.indicator_a[2]};
          const double pb[3] = {cp.indicator_b[0], cp.indicator_b[1], cp.indicator_b[2]};
          api_.trigger_world_vfx(ctx_, 1u, pa, up_dir, 1.0f);
          api_.trigger_world_vfx(ctx_, 1u, pb, up_dir, 1.0f);
          api_.trigger_world_vfx(ctx_, 2u, pa, up_dir, 1.0f);
          api_.trigger_world_vfx(ctx_, 2u, pb, up_dir, 1.0f);
        } else {
          api_.trigger_world_vfx(ctx_, 1u, psnap.cars[0].position, up_dir, 1.0f);
        }
      }
      prev_race_started_vfx_ = psnap.race_started;
    } else if (!p.hud_only_diff) {
      prev_race_started_vfx_ = false;
    }
    uint8_t pfx = 0u;
    const bool nextgen_active = (applied_quality_ == SHIFT_RENDER_QUALITY_NEXTGEN ||
                                 applied_quality_ == kQualityRetailNextGen);
    if ((!nextgen_active && REXCVAR_GET(disable_motion_blur)) ||
        REXCVAR_GET(lavender_native_velocity_blur) == 0u || psnap.suppress_motion_blur ||
        psnap.is_paused || psnap.host_ui_open || psnap.is_rewinding || psnap.is_showroom) {
      pfx |= SHIFT_POST_FX_DISABLE_MOTION_BLUR;
    }
    if (!REXCVAR_GET(lavender_native_bloom)) pfx |= SHIFT_POST_FX_DISABLE_BLOOM;
    if (!REXCVAR_GET(lavender_native_dof)) pfx |= SHIFT_POST_FX_DISABLE_DOF;
    if (p.want_motion) pfx |= SHIFT_POST_FX_TEMPORAL_UPSCALER;
    if (p.camera_cut) pfx |= SHIFT_POST_FX_CAMERA_CUT;
    fd.post_fx_flags = pfx;
    fd.hud_only_diff_mode = hud_diff_mode;
    fd.frame_flags = psnap.frame_flags;
    fd.auth_lighting = psnap.auth_lighting.valid ? &psnap.auth_lighting : nullptr;
    fd.race_time_s = psnap.race_time_s;
    fd.rearview_mirror_enabled = psnap.rearview_mirror_enabled ? 1u : 0u;
    std::memcpy(fd.mirror_vp, psnap.mirror_vp, sizeof(fd.mirror_vp));
    std::memcpy(fd.mirror_eye, psnap.mirror_eye, sizeof(fd.mirror_eye));
    fd.car_count = psnap.car_count;
    fd.cars = psnap.cars;
    fd.checkpoint_count = psnap.checkpoint_count;
    fd.checkpoints = psnap.checkpoints;
    fd.driving_line_vertex_count = psnap.driving_line_count;
    fd.driving_line_vertices = psnap.driving_line;
    fd.animated_object_count =
        psnap.animated_objects_ptr
            ? std::min(psnap.animated_object_count, uint32_t(psnap.animated_objects_ptr->size()))
            : 0u;
    fd.animated_objects =
        (fd.animated_object_count > 0u) ? psnap.animated_objects_ptr->data() : nullptr;
    fd.anim_bone_count =
        psnap.anim_bones_ptr
            ? std::min(psnap.anim_bone_count, uint32_t(psnap.anim_bones_ptr->size()))
            : 0u;
    fd.anim_bones = (fd.anim_bone_count > 0u) ? psnap.anim_bones_ptr->data() : nullptr;
    fd.crowd_spectator_count =
        psnap.crowd_spectators_ptr
            ? std::min(psnap.crowd_spectator_count, uint32_t(psnap.crowd_spectators_ptr->size()))
            : 0u;
    fd.crowd_spectators =
        (fd.crowd_spectator_count > 0u) ? psnap.crowd_spectators_ptr->data() : nullptr;
    fd.crowd_layout_hash = psnap.crowd_layout_hash;
    fd.skid_quad_count =
        psnap.skid_quads_ptr
            ? std::min(psnap.skid_quad_count, uint32_t(psnap.skid_quads_ptr->size()))
            : 0u;
    fd.skid_quads = (fd.skid_quad_count > 0u) ? psnap.skid_quads_ptr->data() : nullptr;
    fd.skid_layout_hash = psnap.skid_layout_hash;
    fd.particle_emitter_count = psnap.particle_emitter_count;
    fd.particle_emitters =
        psnap.particle_emitters.empty() ? nullptr : psnap.particle_emitters.data();
    fd.particle_count = psnap.particle_count;
    fd.particles = psnap.particles.empty() ? nullptr : psnap.particles.data();
    fd.particle_layout_hash = psnap.particle_layout_hash;
    fd.smashable_body_count = psnap.smashable_body_count;
    fd.smashable_bodies = psnap.smashable_bodies;
    fd.guest_smashables_authoritative = psnap.guest_smashables_authoritative ? 1u : 0u;
    fd.hidden_world_object_count = 0u;  // Spatial hide-spheres retired under AUTH_WORLD_OIDS.
    fd.hidden_world_objects = nullptr;
    fd.hidden_world_oid_count = psnap.hidden_world_oid_count;
    fd.hidden_world_oids = psnap.hidden_world_oids;
    fd.hidden_world_oids_hash = psnap.hidden_world_oids_hash;
    std::vector<ShiftWorldMarkerState> abi_world_markers;
    if (psnap.world_markers_ptr && !psnap.world_markers_ptr->empty()) {
      abi_world_markers.reserve(psnap.world_markers_ptr->size());
      for (const auto& wm : *psnap.world_markers_ptr) {
        abi_world_markers.push_back(ConvertFh2WorldMarkerToAbi(wm));
      }
      fd.world_marker_count = uint32_t(abi_world_markers.size());
      fd.world_markers = abi_world_markers.data();
    }
    ShiftDrivingHudState hud_local{};
    const bool have_ui4_stream = ui4_stream_latch_.HasAnyPublished();
    if (p.draw_native_hud || (have_ui4_stream && psnap.hud.enabled != 0u)) {
      hud_local = psnap.hud;
      hud_local.blips = psnap.hud_blips;
      hud_local.leaderboard = psnap.hud_leaderboard;
      hud_local.gps_route = psnap.hud_gps_route;
      hud_local.gps_route_count = psnap.hud_gps_route_count;
      fd.hud = &hud_local;
      fd.horizon_hud_ext = &psnap.horizon_hud_ext;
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
    bool ui4_stream_submitted = false;
    const bool suppress_guest_ui4 =
        g_host_ui_suppress_guest_ui4.load(std::memory_order_acquire) && !p.ui4_lockstep_exact;
    if (api_.submit_ui4_stream && suppress_guest_ui4) {
      ShiftUi4FixedFuncCommandStream empty_stream{};
      empty_stream.abi_version = SHIFT_UI4_STREAM_ABI_VERSION;
      char ui4_err[256]{};
      if (api_.submit_ui4_stream(ctx_, &empty_stream, ui4_err, sizeof(ui4_err)) == 0) {
        ui4_stream_submitted = true;
      }
    } else if (api_.submit_ui4_stream) {
      ShiftUi4FixedFuncCommandStream ui4_stream{};
      std::vector<uint8_t> ui4_bytes;
      const uint64_t max_empty_carry =
          (p.hud_only_diff && !p.ui4_lockstep_exact)
              ? Ui4StreamLatchRing<ShiftUi4FixedFuncCommandStream>::kMaxLoadingEmptyCarryFrames
              : Ui4StreamLatchRing<ShiftUi4FixedFuncCommandStream>::kMaxFreeRunEmptyCarryFrames;
      const bool have_ui4 = ui4_stream_latch_.SelectForFrame(
          p.ui4_frame_seq, p.ui4_lockstep_exact, ui4_stream, ui4_bytes, max_empty_carry);
      if (have_ui4) {
        char ui4_err[256]{};
        if (api_.submit_ui4_stream(ctx_, &ui4_stream, ui4_err, sizeof(ui4_err)) == 0) {
          ui4_stream_submitted = true;
          lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance()
              .recorder()
              .AcknowledgeSubmittedFrame(ui4_stream.frame_index);
        }
      }
      if (p.ui4_lockstep_exact && (p.ui4_frame_seq % 120u) == 0u) {
        const auto ls = ui4_stream_latch_.Stats();
        REXLOG_INFO(
            "Ui4Latch frame={} pub={} exact={} older={} future_rej={} miss={} latest={}",
            p.ui4_frame_seq, ls.published, ls.exact_hits, ls.older_fallbacks,
            ls.future_rejected, ls.misses, ls.latest_fallbacks);
      }
    }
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
      if (!suppress_guest_ui4 &&
          ShouldRecordSeparateLegacyHudOverlay(p.separate_hud_overlay, ui4_stream_submitted) &&
          api_.record_hud_overlay && p.hud_target.image && p.hud_target.view) {
        ShiftRenderTargetDesc hud_td{};
        hud_td.cmd = vk_cmd;
        hud_td.color_image = reinterpret_cast<ShiftVkObject>(p.hud_target.image);
        hud_td.color_view = reinterpret_cast<ShiftVkObject>(p.hud_target.view);
        hud_td.color_format = uint32_t(VK_FORMAT_R8G8B8A8_UNORM);
        hud_td.color_final_layout = uint32_t(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        hud_td.width = p.hud_target.width;
        hud_td.height = p.hud_target.height;
        char hud_err[256]{};
        if (api_.record_hud_overlay(ctx_, &fd, &hud_td, hud_err, sizeof(hud_err)) != 0) {
          REXLOG_WARN("ForzaTech record_hud_overlay failed: {}", hud_err);
        }
      }
      lavender_shift::diagnostics::NativeRecordSample ns{};
      ns.frame_seq = psnap.seq;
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
      if (phase2_active && api_.get_debug_stats) {
        const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        const uint64_t active_until = debug_overlay_active_until_ns_.load(std::memory_order_relaxed);
        const bool need_initial = !has_debug_stats_atomic_.load(std::memory_order_relaxed);
        const bool need_once = poll_stats_once_.exchange(false, std::memory_order_acq_rel);
        const bool overlay_vis = debug_overlay_visible_.load(std::memory_order_relaxed);
        const bool live_preview = g_host_ui_live_preview.load(std::memory_order_relaxed);
        const bool sess_rec = session_recording_enabled_.load(std::memory_order_relaxed);
        const uint64_t poll_interval_ns =
            (overlay_vis || live_preview || now_ns <= active_until) ? 100'000'000ull
                                                                    : 500'000'000ull;
        if (need_initial || need_once ||
            ((overlay_vis || live_preview || sess_rec || now_ns <= active_until) &&
             now_ns - last_debug_stats_poll_ns_ >= poll_interval_ns)) {
          std::unique_lock<std::mutex> stats_lk(ctx_mutex_, std::defer_lock);
          if (cl.owns_lock() || stats_lk.try_lock()) {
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
  }

  void SyncHotReloadAndLiveryLocked(const SceneSnapshot& latest) {
    const bool live_preview = g_host_ui_live_preview.load(std::memory_order_acquire);
    if (!has_applied_gfx_desc_ || live_preview || (++gfx_poll_counter_ & 3u) == 0u) {
      const ShiftNativeGraphicsDesc gfx = BuildNativeGraphicsDesc();
      const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count());
      const uint64_t debounce_ns = live_preview ? Fh2PromotionDefaults::kLivePreviewGfxDebounceNs
                                                : Fh2PromotionDefaults::kGfxDebounceNs;
      if (gfx_debouncer_.ShouldApply(gfx, now_ns, debounce_ns)) {
        const bool need_idle =
            !has_applied_gfx_desc_ || gfx.msaa != applied_gfx_desc_.msaa ||
            gfx.shadow_size != applied_gfx_desc_.shadow_size ||
            gfx.shadow_cascades != applied_gfx_desc_.shadow_cascades ||
            gfx.texture_cap != applied_gfx_desc_.texture_cap ||
            gfx.rt_mode != applied_gfx_desc_.rt_mode || gfx.ssr != applied_gfx_desc_.ssr ||
            gfx.ssao != applied_gfx_desc_.ssao ||
            gfx.contact_shadows != applied_gfx_desc_.contact_shadows ||
            gfx.volumetric_fog != applied_gfx_desc_.volumetric_fog ||
            gfx.velocity_blur != applied_gfx_desc_.velocity_blur ||
            gfx.hdr_aa_mode != applied_gfx_desc_.hdr_aa_mode ||
            gfx.quality_preset != applied_gfx_desc_.quality_preset ||
            GetDescXb1AssetMask(gfx) != GetDescXb1AssetMask(applied_gfx_desc_) ||
            std::fabs(gfx.anisotropy - applied_gfx_desc_.anisotropy) > 0.05f ||
            std::fabs(gfx.mip_bias - applied_gfx_desc_.mip_bias) > 1e-3f;
        if (api_.set_graphics) {
          if (need_idle) WaitDeviceIdleLocked();
          char err[256]{};
          if (api_.set_graphics(ctx_, &gfx, err, sizeof(err)) == 0) {
            gfx_debouncer_.MarkApplied(gfx);
            applied_gfx_desc_ = gfx;
            has_applied_gfx_desc_ = true;
            applied_msaa_ = gfx.msaa;
            applied_shadow_size_ = gfx.shadow_size;
            applied_shadow_cascades_ = gfx.shadow_cascades;
            applied_rt_ = gfx.rt_mode;
            applied_quality_ = gfx.quality_preset;
            applied_quality_atomic_.store(gfx.quality_preset, std::memory_order_relaxed);
            if (need_idle) {
              last_depth_view_.store(0u, std::memory_order_relaxed);
              last_motion_view_.store(0u, std::memory_order_relaxed);
            }
          } else {
            REXLOG_WARN("ForzaTech set_graphics failed: {}", err);
          }
        } else if (api_.set_quality) {
          if (need_idle) WaitDeviceIdleLocked();
          char err[256]{};
          if (api_.set_quality(ctx_, gfx.msaa, gfx.shadow_size, gfx.shadow_cascades, gfx.rt_mode,
                               gfx.quality_preset, err, sizeof(err)) == 0) {
            gfx_debouncer_.MarkApplied(gfx);
            applied_gfx_desc_ = gfx;
            has_applied_gfx_desc_ = true;
            applied_msaa_ = gfx.msaa;
            applied_shadow_size_ = gfx.shadow_size;
            applied_shadow_cascades_ = gfx.shadow_cascades;
            applied_rt_ = gfx.rt_mode;
            applied_quality_ = gfx.quality_preset;
            applied_quality_atomic_.store(gfx.quality_preset, std::memory_order_relaxed);
            if (need_idle) {
              last_depth_view_.store(0u, std::memory_order_relaxed);
              last_motion_view_.store(0u, std::memory_order_relaxed);
            }
          } else {
            REXLOG_WARN("ForzaTech set_quality failed: {}", err);
          }
        }
      }
    }

    // Clear per-car livery & damage caches cleanly across world/track transitions.
    if (latest.track_id != 0u && last_synced_track_id_ != 0u &&
        latest.track_id != last_synced_track_id_) {
      livery_worker_.CancelAll();
      if (api_.clear_car_livery) {
        for (const auto& [sid, prev_liv] : last_liveries_by_id_) {
          if (prev_liv.has_baked) api_.clear_car_livery(ctx_, sid);
        }
      }
      last_liveries_by_id_.clear();
      last_damage_by_id_.clear();
    }
    if (latest.track_id != 0u) last_synced_track_id_ = latest.track_id;

    if (api_.set_car_damage_ex || api_.set_car_damage) {
      auto* ks = rex::system::kernel_state();
      auto* mem = ks ? ks->memory() : nullptr;
      static thread_local std::vector<float> voxel_scratch;
      for (uint32_t ci = 0u; ci < latest.car_count; ++ci) {
        const DamageMirrorState& dmg = latest.car_damages[ci];
        if (!dmg.valid || !dmg.stable_id) continue;
        if (api_.has_car_asset && api_.has_car_asset(ctx_, dmg.stable_id) == 0) continue;
        const auto it = last_damage_by_id_.find(dmg.stable_id);
        const DamageMirrorState prev =
            (it != last_damage_by_id_.end()) ? it->second : DamageMirrorState{};
        bool glass_changed = false;
        for (int g = 0; g < 5; ++g) {
          if (std::fabs(dmg.glass_damage[g] - prev.glass_damage[g]) > 0.005f) glass_changed = true;
        }
        const bool car_swapped = (prev.car_id > 0 && dmg.car_id > 0 && prev.car_id != dmg.car_id);
        if (!prev.valid || car_swapped || dmg.voxel_hash != prev.voxel_hash ||
            dmg.has_voxel_grid != prev.has_voxel_grid ||
            std::fabs(dmg.overall_damage - prev.overall_damage) > 0.005f ||
            dmg.detached_mask != prev.detached_mask ||
            dmg.detach_pending_mask != prev.detach_pending_mask ||
            dmg.glass_broken_mask != prev.glass_broken_mask || glass_changed ||
            std::fabs(dmg.body_dirt - prev.body_dirt) > 0.02f ||
            std::fabs(dmg.tyre_dirt - prev.tyre_dirt) > 0.02f) {
          if (api_.set_car_damage_ex) {
            ShiftCarDamageDesc desc{};
            desc.body_dirt = dmg.body_dirt;
            desc.tyre_dirt = dmg.tyre_dirt;
            desc.overall_damage = dmg.overall_damage;
            desc.detached_mask = dmg.detached_mask;
            desc.glass_broken_mask = dmg.glass_broken_mask;
            for (int g = 0; g < 5; ++g) desc.glass_damage[g] = dmg.glass_damage[g];
            if (dmg.has_voxel_grid && dmg.voxel_guest_addr && mem &&
                GuestReadable(mem, dmg.voxel_guest_addr, 32000u)) {
              voxel_scratch.resize(8000u);
              for (size_t wi = 0; wi < 8000u; ++wi) {
                const float fv = ReadBeF32(mem, dmg.voxel_guest_addr + uint32_t(wi * 4u));
                voxel_scratch[wi] = (std::isfinite(fv) && fv >= 0.0f && fv <= 4.0f) ? fv : 0.0f;
              }
              desc.has_voxel_grid = 1u;
              for (int k = 0; k < 3; ++k) {
                desc.bbox_min[k] = dmg.bbox_min[k];
                desc.bbox_max[k] = dmg.bbox_max[k];
              }
              desc.voxel_grid_8000 = voxel_scratch.data();
            }
            api_.set_car_damage_ex(ctx_, dmg.stable_id, &desc);
          } else if (api_.set_car_damage) {
            api_.set_car_damage(ctx_, dmg.stable_id, dmg.body_dirt, dmg.tyre_dirt,
                                dmg.overall_damage, dmg.detached_mask);
          }
          last_damage_by_id_[dmg.stable_id] = dmg;
        }
      }
    }

    if ((api_.set_car_livery_blocks || api_.set_car_livery_rgba) && latest.car_count > 0u) {
      if (!livery_worker_.IsRunning() && !shutting_down_.load(std::memory_order_acquire)) {
        const bool has_blocks_api = (api_.set_car_livery_blocks != nullptr);
        const bool has_rgba_api = (api_.set_car_livery_rgba != nullptr);
        livery_worker_.Start([this, has_blocks_api, has_rgba_api](
                                 const LiveryMirrorEntry& desc, std::vector<uint8_t>& out_payload,
                                 uint32_t& out_fmt, bool& out_is_rgba) -> bool {
          if (shutting_down_.load(std::memory_order_acquire)) return false;
          auto* ks = rex::system::kernel_state();
          auto* mem = ks ? ks->memory() : nullptr;
          if (!mem) return false;
          ScopedReadablePageCache page_cache_scope(g_tl_page_cache, mem, mem->access_epoch(),
                                                   mem->access_epochs());
          if (has_blocks_api && ExtractGuestLiveryBlocks(mem, desc, out_payload, out_fmt)) {
            out_is_rgba = false;
            return true;
          }
          if (has_rgba_api && DecodeGuestLiveryToRgba(mem, desc, out_payload)) {
            out_fmt = SHIFT_LIVERY_FMT_RGBA8;
            out_is_rgba = true;
            return true;
          }
          return false;
        });
      }

      // 1. Drain at most 1 pre-untiled background livery payload per frame (zero CPU untiling on
      //    OnPrepareSwap / bridge mutex!). Discard if car left scene, swapped car_id, or track changed.
      AsyncLiveryWorker<LiveryMirrorEntry, LiveryJobKey>::CompletedJob ready{};
      if (livery_worker_.TakeCompleted(ready)) {
        bool still_matches = false;
        for (uint32_t ci = 0u; ci < latest.car_count; ++ci) {
          const LiveryMirrorEntry& cur = latest.liveries[ci];
          if (cur.stable_id == ready.stable_id && cur.has_baked &&
              cur.car_id == ready.desc.car_id && cur.track_id == latest.track_id) {
            still_matches = true;
            break;
          }
        }
        if (still_matches && (!api_.has_car_asset || api_.has_car_asset(ctx_, ready.stable_id) != 0)) {
          char err[256]{};
          int32_t rc = -1;
          if (!ready.is_rgba_fallback && api_.set_car_livery_blocks) {
            rc = api_.set_car_livery_blocks(ctx_, ready.stable_id, ready.payload.data(),
                                            ready.payload.size(), ready.desc.width,
                                            ready.desc.height, ready.format, err, sizeof(err));
          } else if (api_.set_car_livery_rgba) {
            rc = api_.set_car_livery_rgba(ctx_, ready.stable_id, ready.payload.data(),
                                          ready.desc.width, ready.desc.height, err, sizeof(err));
          }
          if (rc == 0) {
            last_liveries_by_id_[ready.stable_id] = ready.desc;
          }
        }
      }

      // 2. Non-blockingly enqueue newly dirty/baked liveries onto the background untile worker.
      for (uint32_t ci = 0u; ci < latest.car_count; ++ci) {
        const LiveryMirrorEntry& liv = latest.liveries[ci];
        if (!liv.stable_id) continue;
        const auto it = last_liveries_by_id_.find(liv.stable_id);
        const LiveryMirrorEntry prev = (it != last_liveries_by_id_.end()) ? it->second : LiveryMirrorEntry{};
        const bool need_clear = ShouldClearFh2CarLiveryCache(
            prev.has_baked, prev.car_id, prev.track_id, liv.has_baked, liv.car_id, liv.track_id);
        if (need_clear && api_.clear_car_livery) {
          livery_worker_.CancelCar(liv.stable_id);
          api_.clear_car_livery(ctx_, liv.stable_id);
          if (!liv.has_baked) {
            last_liveries_by_id_[liv.stable_id] = liv;
            continue;
          }
        }
        const bool hash_changed =
            (liv.content_hash != 0ull && prev.content_hash != 0ull &&
             liv.content_hash != prev.content_hash);
        const bool changed = (need_clear || liv.has_baked != prev.has_baked ||
                              liv.generation != prev.generation ||
                              liv.car_id != prev.car_id || liv.base_addr != prev.base_addr ||
                              liv.data_format != prev.data_format || liv.width != prev.width ||
                              liv.height != prev.height || liv.pitch_px != prev.pitch_px ||
                              liv.tiled != prev.tiled || hash_changed);
        if (!changed) continue;
        if (liv.has_baked) {
          // Skip queuing CPU Xenos untiling while this car's async .carbin bake is still in flight.
          if (api_.has_car_asset && api_.has_car_asset(ctx_, liv.stable_id) == 0) continue;
          const LiveryJobKey key{liv.generation, liv.car_id,      liv.track_id,  liv.base_addr,
                                 liv.data_format, liv.width,     liv.height,
                                 liv.pitch_px,    liv.tiled,     liv.content_hash};
          (void)livery_worker_.Enqueue(liv.stable_id, liv, key);
        } else if (api_.clear_car_livery && prev.has_baked) {
          livery_worker_.CancelCar(liv.stable_id);
          api_.clear_car_livery(ctx_, liv.stable_id);
          last_liveries_by_id_[liv.stable_id] = liv;
        }
      }
    }
  }

  bool OnPrepareSwap(const rex::system::NativePreSwapRequest& req,
                     rex::system::NativePreSwapResult& out) {
    if (g_native_fmv_active.load(std::memory_order_acquire)) {
      const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count());
      if (ShouldCloseNativeFmv(g_native_fmv_finished.load(std::memory_order_acquire),
                               g_bypass_active.load(std::memory_order_acquire),
                               g_guest_movie_poll_seen.load(std::memory_order_acquire), now_ns,
                               g_last_guest_movie_poll_ns.load(std::memory_order_acquire))) {
        std::lock_guard<std::mutex> flock(fmv_mutex_);
        CloseNativeFmvLocked();
      }
    }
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
          payload.snap_hold.reset();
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
    const bool parity_lockstep = ShouldForceLockstepForParity(req.frame_sequence);
    const uint32_t cvar_compare =
        parity_lockstep ? 3u : REXCVAR_GET(lavender_native_renderer_compare);
    const bool renderer_native = (REXCVAR_GET(lavender_native_renderer) == "native");
    const bool hold_exit = !renderer_native && cvar_compare == 0u && cap_st == 0u &&
                           (req.frame_sequence <= exit_hold_until_seq_.load(std::memory_order_acquire));
    if (!renderer_native && cvar_compare == 0u && cap_st == 0u && !hold_exit) return false;
    const bool phase2_ready = g_renderer_ready.load(std::memory_order_acquire);
    const bool phase1_ready = g_phase1_ready.load(std::memory_order_acquire);
    if (!phase2_ready && !phase1_ready) return false;
    uint32_t wr = 0u;
    bool latest_ring_valid_3d = false;
    {
      std::lock_guard<std::mutex> slk(snap_ring_mutex_);
      wr = ring_write_;
      if (wr > 0u) {
        const auto& newest = snap_ring_[(wr - 1u) & (kRingSize - 1u)];
        latest_ring_valid_3d = newest && newest->valid_3d;
      }
    }
    const bool ui4_native_elide_active =
        lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance()
            .IsNativeElideActive();
    const bool ui4_owns_hud = (api_.submit_ui4_stream != nullptr) && ui4_native_elide_active;
    const bool pre_scene_ui4_lockstep = (cvar_compare != 0u || cap_st != 0u);
    const bool has_ui4_pre_scene =
        (api_.submit_ui4_stream != nullptr) &&
        (cvar_compare == 4u || cvar_compare == 5u || ui4_owns_hud) &&
        ui4_stream_latch_.HasFrame(req.frame_sequence, pre_scene_ui4_lockstep);
    const bool pre_scene_2d_only =
        !phase2_ready || (wr == 0u) ||
        (!scene_primed_.load(std::memory_order_acquire) &&
         (!has_primed_focus_.load(std::memory_order_acquire) || !latest_ring_valid_3d));
    const bool ui4_zero_xenos_swap = ui4_owns_hud && cvar_compare == 0u && cap_st == 0u;
    if (pre_scene_2d_only && !has_ui4_pre_scene && !ui4_zero_xenos_swap) return false;
    uint32_t compare_mode = cvar_compare;
    if (!pre_scene_2d_only) {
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
    }

    const bool host_ui_open = rex::kernel::xam::xeXamIsUIActive();
    const bool ui4_lockstep = (compare_mode != 0u || cap_st != 0u);
    std::shared_ptr<const SceneSnapshot> use_snap_sp;
    bool allow_2d_ui4_only = pre_scene_2d_only;
    if (!pre_scene_2d_only) {
      // BF-3: Snapshot selection under snap_ring_mutex_, capped to kRingSize - 1,
      // holding immutable shared_ptr references for both ring slots and last_valid_snap_.
      std::shared_ptr<const SceneSnapshot> latest_snap;
      std::shared_ptr<const SceneSnapshot> last_valid_copy;
      {
        std::lock_guard<std::mutex> slk(snap_ring_mutex_);
        const uint32_t cur_wr = ring_write_;
        const uint32_t avail = std::min(cur_wr, kRingSize - 1u);
        std::shared_ptr<const SceneSnapshot> chosen;
        std::shared_ptr<const SceneSnapshot> best_le;
        for (uint32_t k = 0u; k < avail; ++k) {
          const auto& s = snap_ring_[(cur_wr - 1u - k) & (kRingSize - 1u)];
          if (!s) continue;
          if (s->seq == req.frame_sequence) {
            chosen = s;
            break;
          }
          if (s->seq <= req.frame_sequence && (!best_le || s->seq > best_le->seq)) {
            best_le = s;
          }
        }
        if (chosen) {
          latest_snap = std::move(chosen);
        } else if (best_le) {
          latest_snap = std::move(best_le);
        } else if (cur_wr > 0u) {
          latest_snap = snap_ring_[(cur_wr - 1u) & (kRingSize - 1u)];
        }
        last_valid_copy = last_valid_snap_;
      }
      if (!latest_snap) return false;
      const bool holding_exit =
          ((req.frame_sequence <= exit_hold_until_seq_.load(std::memory_order_acquire)) ||
           host_ui_open) &&
          (last_valid_copy != nullptr);
      use_snap_sp = (!latest_snap->valid_3d && holding_exit) ? last_valid_copy : latest_snap;
      allow_2d_ui4_only = ShouldAllow2dUi4Only(
          use_snap_sp->valid_3d, ui4_owns_hud, compare_mode, api_.submit_ui4_stream != nullptr,
          ui4_stream_latch_.HasFrame(req.frame_sequence, ui4_lockstep));
      if (!use_snap_sp->valid_3d && !allow_2d_ui4_only) return false;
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
    // BF-3: Zero-copy immutable snapshot handoff via recycled shared_ptr pool.
    if (allow_2d_ui4_only) {
      payload.snap_hold.reset();
      payload.snap = {};
      payload.snap.seq = req.frame_sequence;
    } else if (host_ui_open) {
      const bool live_preview = g_host_ui_live_preview.load(std::memory_order_acquire);
      payload.snap_hold.reset();
      payload.snap = *use_snap_sp;
      payload.snap.is_paused = ShouldApplyPauseBlur(use_snap_sp->is_paused, true, live_preview);
      payload.snap.host_ui_open = true;
    } else {
      payload.snap_hold = std::move(use_snap_sp);
    }
    const SceneSnapshot& use_snap = payload.snap_hold ? *payload.snap_hold : payload.snap;
    payload.target = targets_[slot];
    payload.want_motion = allow_2d_ui4_only ? false : ((compare_mode == 0u) && req.want_motion_vectors);
    payload.is_fmv = false;
    const bool holding_stage4_exit =
        (req.frame_sequence <= stage4_exit_hold_seq_.load(std::memory_order_acquire));
    const bool ui4_stream_active = ui4_native_elide_active || ui4_stream_latch_.HasAnyPublished();
    payload.ui4_lockstep_exact = ui4_lockstep;
    payload.ui4_frame_seq = req.frame_sequence;
    payload.hud_only_diff = allow_2d_ui4_only || (compare_mode == 4u || compare_mode == 5u);
    payload.ui4_owns_hud = ui4_owns_hud;
    payload.draw_native_hud =
        allow_2d_ui4_only
            ? false
            : ShouldDrawNativeHud(compare_mode, cap_st != 0u,
                                  REXCVAR_GET(lavender_native_renderer_bypass_stage),
                                  g_full_bypass_active.load(std::memory_order_acquire),
                                  holding_stage4_exit, use_snap.pure_driving_stage4, req.has_hud,
                                  use_snap.hud.enabled != 0u, ui4_stream_active);
    payload.separate_hud_overlay = false;
    payload.hud_target = {};
    if (ShouldUseSeparateLegacyHudOverlay(
            compare_mode == 0u, host_ui_open, payload.draw_native_hud,
            api_.record_hud_overlay != nullptr,
            IsTemporalUpscalerActive() || IsAnyFrameGenActive(), ui4_owns_hud)) {
      if (EnsureTargetLocked(hud_targets_[slot], sizing.render_w, sizing.render_h,
                             VK_FORMAT_R8G8B8A8_UNORM)) {
        payload.separate_hud_overlay = true;
        payload.hud_target = hud_targets_[slot];
      }
    }
    payload.jitter_x = req.jitter_x;
    payload.jitter_y = req.jitter_y;

    bool camera_cut = false;
    if (!allow_2d_ui4_only) {
      const double dx = use_snap.eye_d[0] - prev_eye_d_[0];
      const double dy = use_snap.eye_d[1] - prev_eye_d_[1];
      const double dz = use_snap.eye_d[2] - prev_eye_d_[2];
      const double fwd_dot = use_snap.cam_fwd_d[0] * prev_fwd_d_[0] +
                             use_snap.cam_fwd_d[1] * prev_fwd_d_[1] +
                             use_snap.cam_fwd_d[2] * prev_fwd_d_[2];
      const bool angle_jump = has_prev_eye_ && (fwd_dot < 0.85);
      const bool fov_jump =
          has_prev_eye_ && (std::fabs(use_snap.fov_y - prev_fov_y_) > 0.12f);
      camera_cut = !has_prev_eye_ || (dx * dx + dy * dy + dz * dz > 100.0) || angle_jump ||
                   fov_jump || use_snap.camera_mode != prev_camera_mode_ ||
                   use_snap.is_rewinding != prev_rewinding_ ||
                   use_snap.is_showroom != prev_showroom_;
      prev_eye_d_[0] = use_snap.eye_d[0];
      prev_eye_d_[1] = use_snap.eye_d[1];
      prev_eye_d_[2] = use_snap.eye_d[2];
      prev_fwd_d_[0] = use_snap.cam_fwd_d[0];
      prev_fwd_d_[1] = use_snap.cam_fwd_d[1];
      prev_fwd_d_[2] = use_snap.cam_fwd_d[2];
      prev_fov_y_ = use_snap.fov_y;
      prev_camera_mode_ = use_snap.camera_mode;
      prev_rewinding_ = use_snap.is_rewinding;
      prev_showroom_ = use_snap.is_showroom;
      has_prev_eye_ = true;
    }
    payload.camera_cut = camera_cut;

    out.active = true;
    out.skip_hud_composite =
        ShouldSkipXenosHudComposite(host_ui_open, compare_mode, ui4_native_elide_active);
    out.record_callback = &RecordCallbackThunk;
    out.record_user = &payload;
    out.color_image = reinterpret_cast<uint64_t>(targets_[slot].image);
    out.color_view = reinterpret_cast<uint64_t>(targets_[slot].view);
    out.native_hud_view =
        payload.separate_hud_overlay ? reinterpret_cast<uint64_t>(hud_targets_[slot].view) : 0u;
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
    if (!allow_2d_ui4_only && compare_mode == 0u && req.want_motion_vectors &&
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
          dual_cap_meta_.car_procedural_fallbacks = last_debug_stats_.car_procedural_fallbacks;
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
    if (IsParityBundleConfigured() || IsParityTraceEnabled()) {
      std::lock_guard<std::mutex> plk(parity_snap_mutex_);
      last_parity_snap_ = use_snap;
      last_parity_compare_mode_ = compare_mode;
      last_parity_render_w_ = sizing.render_w;
      last_parity_render_h_ = sizing.render_h;
      last_parity_seq_ = req.frame_sequence;
      has_last_parity_snap_ = true;
    }
    {
      std::lock_guard<std::mutex> slk(session_tel_mutex_);
      session_tel_.frame_seq = req.frame_sequence;
      session_tel_.track_id = use_snap.track_id;
      session_tel_.game_mode = use_snap.game_mode;
      session_tel_.camera_mode = use_snap.camera_mode;
      session_tel_.tod_hours = use_snap.time_of_day_sec / 3600.0f;
      session_tel_.is_paused = use_snap.is_paused;
      session_tel_.is_showroom = use_snap.is_showroom;
      session_tel_.valid_3d = use_snap.valid_3d;
      std::memcpy(session_tel_.world_pos, use_snap.eye_d, sizeof(session_tel_.world_pos));
      std::snprintf(session_tel_.world_name, sizeof(session_tel_.world_name), "%s",
                    active_world_name_.c_str());
      if (use_snap.car_count > 0u) {
        session_tel_.car_id = uint32_t(use_snap.cars[0].car_id);
        std::snprintf(session_tel_.car_media, sizeof(session_tel_.car_media), "%s",
                      use_snap.cars[0].media_name);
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
    if ((IsParityBundleConfigured() || IsParityTraceEnabled()) &&
        !shutting_down_.load(std::memory_order_acquire) &&
        !prime_running_.load(std::memory_order_acquire)) {
      std::filesystem::path bundle_dir;
      std::string bundle_label;
      const bool want_bundle =
          IsParityBundleConfigured() && ConsumePendingBundleDir(seq, bundle_dir, bundle_label);
      const bool want_trace = IsParityTraceEnabled();
      if (want_bundle || want_trace) {
        SceneSnapshot snap_copy{};
        uint32_t cmp_mode = 0u, rw = 0u, rh = 0u;
        bool has_snap = false;
        {
          std::lock_guard<std::mutex> plk(parity_snap_mutex_);
          if (has_last_parity_snap_ && (last_parity_seq_ == seq || want_bundle)) {
            snap_copy = last_parity_snap_;
            cmp_mode = last_parity_compare_mode_;
            rw = last_parity_render_w_;
            rh = last_parity_render_h_;
            has_snap = true;
          }
        }
        if (has_snap && snap_copy.valid_3d) {
          GuestParityBundleInput gin{};
          gin.frame_seq = seq;
          gin.track_id = snap_copy.track_id;
          gin.game_mode = snap_copy.game_mode;
          gin.camera_mode = snap_copy.camera_mode;
          gin.frame_flags = snap_copy.frame_flags;
          gin.compare_mode = cmp_mode;
          gin.render_w = rw;
          gin.render_h = rh;
          gin.valid_3d = snap_copy.valid_3d;
          gin.is_paused = snap_copy.is_paused;
          gin.is_rewinding = snap_copy.is_rewinding;
          gin.is_showroom = snap_copy.is_showroom;
          gin.race_started = snap_copy.race_started;
          gin.pure_driving_stage4 = snap_copy.pure_driving_stage4;
          gin.time_of_day_sec = snap_copy.time_of_day_sec;
          gin.real_time_sec = snap_copy.real_time_sec;
          gin.near_plane = snap_copy.near_plane;
          gin.far_plane = snap_copy.far_plane;
          gin.fov_y = snap_copy.fov_y;
          gin.proj00 = snap_copy.proj00;
          gin.proj11 = snap_copy.proj11;
          std::memcpy(gin.view_proj_d, snap_copy.view_proj_d, sizeof(gin.view_proj_d));
          std::memcpy(gin.eye_d, snap_copy.eye_d, sizeof(gin.eye_d));
          gin.car_count = snap_copy.car_count;
          gin.cars = snap_copy.cars;
          gin.animated_object_count =
              snap_copy.animated_objects_ptr
                  ? std::min(snap_copy.animated_object_count,
                             uint32_t(snap_copy.animated_objects_ptr->size()))
                  : 0u;
          gin.animated_objects = (gin.animated_object_count > 0u)
                                     ? snap_copy.animated_objects_ptr->data()
                                     : nullptr;
          gin.anim_bone_count = snap_copy.anim_bone_count;
          gin.crowd_spectator_count = snap_copy.crowd_spectator_count;
          gin.crowd_layout_hash = snap_copy.crowd_layout_hash;
          gin.skid_quad_count = snap_copy.skid_quad_count;
          gin.skid_layout_hash = snap_copy.skid_layout_hash;
          gin.particle_emitter_count = snap_copy.particle_emitter_count;
          gin.particle_emitters = snap_copy.particle_emitters.empty()
                                      ? nullptr
                                      : snap_copy.particle_emitters.data();
          gin.particle_count = snap_copy.particle_count;
          gin.particles = snap_copy.particles.empty() ? nullptr : snap_copy.particles.data();
          gin.particle_layout_hash = snap_copy.particle_layout_hash;
          gin.smashable_body_count = snap_copy.smashable_body_count;
          gin.guest_smashables_authoritative = snap_copy.guest_smashables_authoritative;
          gin.hidden_world_object_count = 0u;
          gin.hidden_world_oid_count = snap_copy.hidden_world_oid_count;
          gin.hidden_world_oids_hash = snap_copy.hidden_world_oids_hash;
          gin.hidden_world_oids = snap_copy.hidden_world_oids;
          gin.pvs_oid_total = snap_copy.pvs_oid_total;
          gin.pvs_visible_count = snap_copy.pvs_visible_count;
          gin.pvs_route_tag_count = snap_copy.pvs_route_tag_count;
          gin.raceline_vertex_count = snap_copy.driving_line_count;
          gin.raceline_total_nodes = snap_copy.raceline_total_nodes;
          gin.auth_lighting = snap_copy.auth_lighting;
          std::memcpy(gin.auth_c216, snap_copy.auth_c216, sizeof(gin.auth_c216));
          std::memcpy(gin.auth_c222, snap_copy.auth_c222, sizeof(gin.auth_c222));
          std::memcpy(gin.auth_c223, snap_copy.auth_c223, sizeof(gin.auth_c223));
          std::memcpy(gin.auth_c247, snap_copy.auth_c247, sizeof(gin.auth_c247));
          gin.has_auth_constant_bank = snap_copy.has_auth_constant_bank;
          gin.hud = snap_copy.hud;
          gin.horizon_hud_ext = snap_copy.horizon_hud_ext;
          gin.hud_blip_count = snap_copy.hud.blip_count;
          gin.hud_blips = snap_copy.hud_blips;
          gin.hud_gps_route_count = snap_copy.hud_gps_route_count;
          gin.world_marker_count =
              snap_copy.world_markers_ptr ? uint32_t(snap_copy.world_markers_ptr->size()) : 0u;
          gin.world_markers = (gin.world_marker_count > 0u)
                                  ? snap_copy.world_markers_ptr->data()
                                  : nullptr;
          if (want_bundle) {
            bool native_ok = false;
            std::string native_err;
            {
              std::lock_guard<std::mutex> cl(ctx_mutex_);
              if (ctx_ && api_.dump_frame_manifest) {
                char err[256]{};
                const int32_t rc = api_.dump_frame_manifest(
                    ctx_, bundle_dir.string().c_str(),
                    SHIFT_PARITY_DUMP_MANIFEST | SHIFT_PARITY_DUMP_DEPTH, err, sizeof(err));
                native_ok = (rc == 0);
                if (!native_ok) native_err = err;
              } else {
                native_err = "shift_render_dump_frame_manifest unavailable";
              }
            }
            WriteGuestParityBundleFiles(bundle_dir, bundle_label, gin, native_ok, native_err);
          }
          if (want_trace) {
            ShiftParityManifestSummary sum{};
            bool got_sum = false;
            {
              std::lock_guard<std::mutex> cl(ctx_mutex_);
              if (ctx_ && api_.get_parity_summary) {
                got_sum = (api_.get_parity_summary(ctx_, &sum) == 0);
              }
            }
            if (got_sum) {
              AppendTemporalTraceRow(gin, sum);
            }
          }
        }
      }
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
    out.quality_preset = uint8_t(REXCVAR_GET(lavender_native_renderer_quality));
    std::lock_guard<std::mutex> dlock(debug_stats_mutex_);
    out.has_stats = has_debug_stats_;
    if (has_debug_stats_) {
      out.streaming_active = last_debug_stats_.streaming_active != 0u;
      out.has_tod = last_debug_stats_.has_tod != 0u;
      out.has_lut = last_debug_stats_.has_lut != 0u;
#if defined(SHIFT_STATS_XB1_MOUNTED)
      out.xb1_hd_tex_count = last_debug_stats_.xb1_hd_tex_count;
      const uint8_t xb1_meta = last_debug_stats_.xb1_pack_meta;
      out.xb1_pack_mounted = (xb1_meta & SHIFT_STATS_XB1_MOUNTED) != 0u;
      out.xb1_hd_lut_count =
          uint8_t((xb1_meta >> SHIFT_STATS_XB1_LUT_SHIFT) & SHIFT_STATS_XB1_LUT_MASK);
#else
      out.xb1_hd_tex_count = last_debug_stats_.reserved[0];
      const uint8_t xb1_meta = last_debug_stats_.reserved[1];
      out.xb1_pack_mounted = (xb1_meta & 0x01u) != 0u;
      out.xb1_hd_lut_count = uint8_t((xb1_meta >> 1u) & 0x0Fu);
#endif
#if defined(SHIFT_STATS_HAS_XB1_EXT_COUNTS)
      out.xb1_world_hd_tex_count = last_debug_stats_.xb1_world_hd_tex_count;
      out.xb1_car_model_count = last_debug_stats_.xb1_car_model_count;
#else
      static_assert(offsetof(ShiftRenderDebugStats, broken_props) == 80u &&
                        offsetof(ShiftRenderDebugStats, vram_used_bytes) == 88u,
                    "ShiftRenderDebugStats ABI v30 pad slot mismatch");
      const auto* raw_stats = reinterpret_cast<const uint8_t*>(&last_debug_stats_);
      std::memcpy(&out.xb1_world_hd_tex_count, raw_stats + 84u, sizeof(uint16_t));
      std::memcpy(&out.xb1_car_model_count, raw_stats + 86u, sizeof(uint16_t));
#endif
      out.quality_preset = applied_quality_atomic_.load(std::memory_order_relaxed);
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
      out.car_procedural_fallbacks = last_debug_stats_.car_procedural_fallbacks;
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

  void SetSessionRecording(bool enabled) {
    session_recording_enabled_.store(enabled, std::memory_order_release);
    std::lock_guard<std::mutex> cl(ctx_mutex_);
    if (ctx_ && api_.set_session_recording) {
      api_.set_session_recording(ctx_, enabled ? 1u : 0u);
    }
  }

  uint32_t DrainMissingRenderEvents(MissingEventRecord* out_events, uint32_t max_events) {
    if (!out_events || max_events == 0u) return 0u;
    std::lock_guard<std::mutex> cl(ctx_mutex_);
    if (!ctx_ || !api_.drain_missing_events) return 0u;
    std::vector<ShiftMissingEvent> tmp(max_events);
    const uint32_t n = api_.drain_missing_events(ctx_, tmp.data(), max_events);
    for (uint32_t i = 0u; i < n; ++i) {
      out_events[i].category = tmp[i].category;
      out_events[i].count = tmp[i].count;
      out_events[i].first_frame = tmp[i].first_frame;
      out_events[i].last_frame = tmp[i].last_frame;
      out_events[i].car_id = tmp[i].car_id;
      std::memcpy(out_events[i].world_pos, tmp[i].world_pos, sizeof(out_events[i].world_pos));
      std::memcpy(out_events[i].key, tmp[i].key, sizeof(out_events[i].key));
      out_events[i].key[sizeof(out_events[i].key) - 1u] = '\0';
      std::memcpy(out_events[i].detail, tmp[i].detail, sizeof(out_events[i].detail));
      out_events[i].detail[sizeof(out_events[i].detail) - 1u] = '\0';
    }
    return n;
  }

  bool DumpCurrentFrameManifest(const std::filesystem::path& out_dir, bool include_depth,
                                std::string* err_out) {
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    std::lock_guard<std::mutex> cl(ctx_mutex_);
    if (!ctx_ || !api_.dump_frame_manifest) {
      if (err_out) *err_out = "shift_render_dump_frame_manifest unavailable";
      return false;
    }
    const uint32_t flags =
        SHIFT_PARITY_DUMP_MANIFEST | (include_depth ? SHIFT_PARITY_DUMP_DEPTH : 0u);
    char err[256]{};
    const int32_t rc = api_.dump_frame_manifest(ctx_, out_dir.string().c_str(), flags, err,
                                                sizeof(err));
    if (rc != 0) {
      if (err_out) *err_out = err;
      return false;
    }
    return true;
  }

  void GetSessionTelemetry(BridgeSessionTelemetry& out) {
    {
      std::lock_guard<std::mutex> slk(session_tel_mutex_);
      out = session_tel_;
    }
    out.native_active = g_bypass_active.load(std::memory_order_acquire);
    out.full_bypass = g_full_bypass_active.load(std::memory_order_acquire);
    const std::string want_renderer = REXCVAR_GET(lavender_native_renderer);
    const int32_t want_stage = REXCVAR_GET(lavender_native_renderer_bypass_stage);
    const bool expect_native = (want_renderer == "native") && (want_stage >= 4);
    out.unexpected_xenos_fallback =
        expect_native && out.valid_3d && !out.native_active && !IsDualCaptureActive() &&
        !g_map_view_active.load(std::memory_order_acquire) && !IsNativeFmvActive();
    if (out.unexpected_xenos_fallback) {
      std::snprintf(out.fallback_reason, sizeof(out.fallback_reason), "%s",
                    g_renderer_ready.load(std::memory_order_acquire) ? "native_inactive_in_3d"
                                                                     : "renderer_not_ready");
    } else {
      out.fallback_reason[0] = '\0';
    }
    std::lock_guard<std::mutex> dlock(debug_stats_mutex_);
    if (has_debug_stats_) {
      out.upload_queue = last_debug_stats_.upload_queue;
      out.car_procedural_fallbacks = last_debug_stats_.car_procedural_fallbacks;
      out.draws_drawn = last_debug_stats_.draws_drawn;
      out.resident_draws = last_debug_stats_.resident_draws;
      out.vram_used_bytes = last_debug_stats_.vram_used_bytes;
      out.vram_budget_bytes = last_debug_stats_.vram_budget_bytes;
      out.gpu_frame_ms = last_debug_stats_.gpu_frame_ms;
      if (out.tod_hours <= 0.0f && last_debug_stats_.has_tod) {
        out.tod_hours = last_debug_stats_.tod_hours;
      }
    }
  }

 public:
  void ObserveMovieOpened(std::string_view guest_path, bool skip_requested) {
    std::lock_guard<std::mutex> flock(fmv_mutex_);
    if (!skip_requested && REXCVAR_GET(lavender_native_fmv) &&
        g_native_fmv_active.load(std::memory_order_acquire) &&
        !g_native_fmv_finished.load(std::memory_order_acquire) &&
        !active_fmv_rel_path_.empty()) {
      if (NormalizeFmvRelPath(guest_path) == active_fmv_rel_path_) {
        return;  // Already playing this exact FMV; avoid closing and restarting it.
      }
    }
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
    ImGui::Text("  Tris %.1fK  Chunks %u  Cars %u (Fb %u)  Cap %.2fms",
                double(ds.world_triangles) * 0.001, ds.world_chunks, ds.loaded_cars,
                ds.car_procedural_fallbacks, last_capture_ms_.load(std::memory_order_relaxed));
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
        {4u, "Retail Pure"}, {7u, "Retail NG"}, {0u, "Low"},      {1u, "Med"},
        {2u, "High"},        {3u, "Ultra"},     {6u, "Next-Gen"},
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
  std::mutex readback_cvar_mutex_;
  bool readback_enclosing_captured_ = false;
  bool readback_enclosing_suppressed_ = false;
  std::string saved_readback_enclosing_sizes_;
  Ui4StreamLatchRing<ShiftUi4FixedFuncCommandStream> ui4_stream_latch_;
  std::mutex fmv_mutex_;
  ShiftRenderContext* fmv_ctx_ = nullptr;
  decltype(&shift_fmv_open_file) fmv_open_file_ = nullptr;
  decltype(&shift_fmv_open_vfs) fmv_open_vfs_ = nullptr;
  decltype(&shift_fmv_close) fmv_close_ = nullptr;
  decltype(&shift_fmv_update) fmv_update_ = nullptr;
  decltype(&shift_fmv_read_audio_stereo) fmv_read_audio_stereo_ = nullptr;
  decltype(&shift_fmv_record_frame) fmv_record_frame_ = nullptr;
  std::string pending_fmv_guest_path_;
  std::string active_fmv_rel_path_;
  std::mutex debug_stats_mutex_;
  ShiftRenderDebugStats last_debug_stats_{};
  bool has_debug_stats_ = false;
  std::atomic<bool> has_debug_stats_atomic_{false};
  std::atomic<bool> debug_overlay_visible_{false};
  std::atomic<bool> session_recording_enabled_{false};
  std::mutex session_tel_mutex_;
  BridgeSessionTelemetry session_tel_{};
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
  std::mutex prewarm_mutex_;
  std::unordered_set<int32_t> prewarmed_car_ids_;
  std::atomic<uint32_t> held_loading_renderer_{0u};
  std::atomic<uint64_t> held_loading_start_ns_{0ull};
  std::atomic<uint64_t> held_prime_start_ns_{0ull};
  std::atomic<double> last_primed_x_{0.0};
  std::atomic<double> last_primed_z_{0.0};
  std::atomic<bool> has_primed_focus_{false};
  std::atomic<double> loading_origin_x_{0.0};
  std::atomic<double> loading_origin_z_{0.0};
  std::atomic<bool> loading_reprime_armed_{false};
  std::atomic<uint32_t> last_primed_track_{0u};
  std::atomic<uint32_t> last_primed_mode_{0u};
  std::atomic<double> priming_focus_x_{0.0};
  std::atomic<double> priming_focus_z_{0.0};
  std::atomic<bool> has_priming_focus_{false};
  std::atomic<bool> prime_abort_requested_{false};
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
  TargetSlot hud_targets_[kTargetSlots]{};
  RecordPayload payloads_[kTargetSlots]{};
  uint32_t target_index_ = 0;
  std::mutex parity_snap_mutex_;
  SceneSnapshot last_parity_snap_{};
  uint32_t last_parity_compare_mode_ = 0u;
  uint32_t last_parity_render_w_ = 0u;
  uint32_t last_parity_render_h_ = 0u;
  uint64_t last_parity_seq_ = 0u;
  bool has_last_parity_snap_ = false;
  bool prev_race_started_vfx_ = false;
  Fh2RaceLineAnchorState raceline_anchor_{};
  GuestSmashableTracker guest_smashable_tracker_{};
  GuestHiddenWorldOidCache hidden_world_oid_cache_{};
  WorldAnimProbeCache world_anim_probe_cache_{};
  Fh2MapPoiProbeCache map_poi_probe_cache_{};
  SkidmarkRingCache skidmark_ring_cache_{};
  uint32_t last_notify_status_ptr_ = 0u;
  uint32_t notify_seq_ = 0u;
  float notify_age_s_ = 0.0f;

  std::mutex snap_ring_mutex_;
  std::array<std::shared_ptr<SceneSnapshot>, kSnapPoolCapacity> snap_pool_{};
  uint32_t snap_pool_cursor_ = 0u;
  std::array<std::shared_ptr<const SceneSnapshot>, kRingSize> snap_ring_{};
  uint32_t ring_write_ = 0u;
  std::shared_ptr<const SceneSnapshot> last_valid_snap_;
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
  std::atomic<uint8_t> applied_quality_atomic_{4u};
  ShiftNativeGraphicsDesc applied_gfx_desc_{};
  bool has_applied_gfx_desc_ = false;
  uint32_t gfx_poll_counter_ = 0u;
  GfxPresetDebouncer<ShiftNativeGraphicsDesc> gfx_debouncer_;
  struct CapturedLiveryHashCache {
    int32_t car_id = 0;
    uint32_t base_addr = 0;
    uint64_t content_hash = 0;
  };
  struct LiveryJobKey {
    uint64_t generation = 0u;
    int32_t car_id = 0;
    uint32_t track_id = 0u;
    uint32_t base_addr = 0u;
    uint32_t data_format = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t pitch_px = 0u;
    bool tiled = false;
    uint64_t content_hash = 0ull;
    bool operator==(const LiveryJobKey&) const = default;
  };
  uint64_t last_seen_pass9_count_ = 0u;
  uint64_t last_pass9_seq_ = 0u;
  uint32_t last_synced_track_id_ = 0u;
  std::unordered_map<uint64_t, CapturedLiveryHashCache> last_captured_livery_hash_;
  std::unordered_map<uint64_t, LiveryMirrorEntry> last_liveries_by_id_;
  AsyncLiveryWorker<LiveryMirrorEntry, LiveryJobKey> livery_worker_;
  std::unordered_map<uint64_t, DamageMirrorState> last_damage_by_id_;
  std::unordered_map<uint64_t, double> car_cg_height_;
  std::unordered_map<uint64_t, double> car_cg_fwd_;
  std::unordered_map<uint64_t, std::array<float, 4>> car_wheel_spin_;
  std::unordered_map<uint64_t, float> car_rotor_heat_;
  int8_t prev_player_gear_ = 0;
  int32_t last_aero_car_id_ = -1;
  float last_aero_deploy_ = -1.0f;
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
  double prev_fwd_d_[3]{0.0, 0.0, 1.0};
  float prev_fov_y_ = 1.0472f;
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
  g_auth_lighting_store.Invalidate();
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

bool IsNarrowView() { return g_narrow_view.load(std::memory_order_relaxed); }

void SetGameViewActive(bool active) {
  g_game_view_active.store(active, std::memory_order_relaxed);
}

void SetMapViewActive(bool active) { g_map_view_active.store(active, std::memory_order_relaxed); }

void SetPauseMenuOpen(bool open) { g_pause_menu_open.store(open, std::memory_order_relaxed); }

void ObserveMovieOpened(std::string_view guest_path, bool skip_requested) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  g_guest_movie_poll_seen.store(false, std::memory_order_release);
  g_last_guest_movie_poll_ns.store(0u, std::memory_order_release);
  State().ObserveMovieOpened(guest_path, skip_requested);
#else
  (void)guest_path;
  (void)skip_requested;
#endif
}

void NoteGuestMoviePoll() {
  const uint64_t now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count());
  g_last_guest_movie_poll_ns.store(now_ns, std::memory_order_release);
  g_guest_movie_poll_seen.store(true, std::memory_order_release);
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

bool IsNativePureDrivingActive() { return g_pure_driving_active.load(std::memory_order_acquire); }

bool IsNativeUi4ExecutorReady() {
  if (!g_renderer_ready.load(std::memory_order_acquire) &&
      !g_phase1_ready.load(std::memory_order_acquire)) {
    return false;
  }
  if (REXCVAR_GET(lavender_native_renderer) != "native") return false;
  if (REXCVAR_GET(lavender_native_renderer_compare) != 0u) return false;
  if (IsDualCaptureActive()) return false;
  if (IsParityBundleConfigured()) return false;
  return true;
}

uint32_t GetRenderAbiVersion() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return SHIFT_FORZATECH_RENDER_ABI_VERSION;
#else
  return 0u;
#endif
}

void SetHostUiSuppressingGuestUi4(bool suppress) noexcept {
  g_host_ui_suppress_guest_ui4.store(suppress, std::memory_order_release);
}

bool IsHostUiSuppressingGuestUi4() noexcept {
  return g_host_ui_suppress_guest_ui4.load(std::memory_order_acquire);
}

void SetHostUiLivePreview(bool active) noexcept {
  g_host_ui_live_preview.store(active, std::memory_order_release);
}

bool IsHostUiLivePreview() noexcept {
  return g_host_ui_live_preview.load(std::memory_order_acquire);
}

std::string FormatLivePreviewStats() {
  lavender_shift::diagnostics::ProfilerUiSnapshot prof{};
  lavender_shift::diagnostics::GetProfilerUiSnapshot(prof);
  NativeRenderUiSnapshot nr{};
  GetNativeRenderUiSnapshot(nr);

  float fps = 0.0f;
  if (prof.history_count > 0u) {
    const uint32_t window = std::min<uint32_t>(prof.history_count, 20u);
    const uint32_t start = prof.history_count - window;
    double sum_ms = 0.0;
    uint32_t valid = 0u;
    for (uint32_t i = start; i < prof.history_count; ++i) {
      const float ms = prof.frame_ms_history[i];
      if (ms > 0.1f && ms < 2000.0f) {
        sum_ms += double(ms);
        ++valid;
      }
    }
    if (valid > 0u) {
      fps = float(1000.0 / (sum_ms / double(valid)));
    }
  } else if (prof.has_frame && prof.latest.frame_ms > 0.1f) {
    fps = 1000.0f / prof.latest.frame_ms;
  }

  float gpu_ms = 0.0f;
  if (prof.has_frame && prof.latest.total_gpu_ms > 0.01f) {
    gpu_ms = prof.latest.total_gpu_ms;
  } else if (prof.has_frame && prof.latest.native_scene_gpu_ms > 0.01f) {
    gpu_ms = prof.latest.native_scene_gpu_ms;
  } else if (nr.has_stats && nr.gpu_frame_ms > 0.01f) {
    gpu_ms = nr.gpu_frame_ms;
  }

  char buf[64]{};
  if (fps >= 1.0f && gpu_ms > 0.01f) {
    std::snprintf(buf, sizeof(buf), "%.0f FPS | %.1f MS GPU", fps, gpu_ms);
  } else if (fps >= 1.0f) {
    std::snprintf(buf, sizeof(buf), "%.0f FPS", fps);
  } else if (gpu_ms > 0.01f) {
    std::snprintf(buf, sizeof(buf), "%.1f MS GPU", gpu_ms);
  }
  return std::string(buf);
}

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

void SetSessionRecording(bool enabled) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().SetSessionRecording(enabled);
#else
  (void)enabled;
#endif
}

uint32_t DrainMissingRenderEvents(MissingEventRecord* out_events, uint32_t max_events) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().DrainMissingRenderEvents(out_events, max_events);
#else
  (void)out_events;
  (void)max_events;
  return 0u;
#endif
}

bool DumpCurrentFrameManifest(const std::filesystem::path& out_dir, bool include_depth,
                              std::string* err_out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().DumpCurrentFrameManifest(out_dir, include_depth, err_out);
#else
  (void)out_dir;
  (void)include_depth;
  if (err_out) *err_out = "Native ForzaTech renderer not built";
  return false;
#endif
}

void GetSessionTelemetry(BridgeSessionTelemetry& out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().GetSessionTelemetry(out);
#else
  out = {};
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

void TriggerCollisionVfxEx(const double pos[3], const float normal[3], const float vel[3],
                           float rel_speed_mps, int32_t surface_index, bool is_scrape,
                           bool glass_shatter) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().TriggerCollisionVfxEx(pos, normal, vel, rel_speed_mps, surface_index, is_scrape,
                                glass_shatter);
#else
  (void)pos;
  (void)normal;
  (void)vel;
  (void)rel_speed_mps;
  (void)surface_index;
  (void)is_scrape;
  (void)glass_shatter;
#endif
}

void TriggerWorldVfx(uint32_t kind, const double pos[3], const float dir[3], float intensity) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().TriggerWorldVfx(kind, pos, dir, intensity);
#else
  (void)kind;
  (void)pos;
  (void)dir;
  (void)intensity;
#endif
}

void SubmitUi4CommandStream(const void* stream_ptr) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().SubmitUi4CommandStream(
      static_cast<const ShiftUi4FixedFuncCommandStream*>(stream_ptr));
#else
  (void)stream_ptr;
#endif
}

bool RenderNativeCarThumbnailRgba(const ::ShiftCarThumbnailDesc& desc,
                                  std::vector<uint8_t>& out_rgba, std::string* err_out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().RenderNativeCarThumbnailRgba(desc, out_rgba, err_out);
#else
  (void)desc;
  out_rgba.clear();
  if (err_out) *err_out = "native ForzaTech renderer disabled at compile time";
  return false;
#endif
}

bool SetCarDigitalGaugeRgba(uint64_t stable_id, const uint8_t* rgba, uint32_t width,
                            uint32_t height, std::string* err_out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().SetCarDigitalGaugeRgba(stable_id, rgba, width, height, err_out);
#else
  (void)stable_id;
  (void)rgba;
  (void)width;
  (void)height;
  if (err_out) *err_out = "native ForzaTech renderer disabled at compile time";
  return false;
#endif
}

bool SetCarDigitalGaugeBlocks(uint64_t stable_id, const uint8_t* data, size_t data_bytes,
                              uint32_t width, uint32_t height, uint32_t format,
                              std::string* err_out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  return State().SetCarDigitalGaugeBlocks(stable_id, data, data_bytes, width, height, format,
                                          err_out);
#else
  (void)stable_id;
  (void)data;
  (void)data_bytes;
  (void)width;
  (void)height;
  (void)format;
  if (err_out) *err_out = "native ForzaTech renderer disabled at compile time";
  return false;
#endif
}

void ClearCarDigitalGauge(uint64_t stable_id) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  State().ClearCarDigitalGauge(stable_id);
#else
  (void)stable_id;
#endif
}

void NotifyGuestLiveryBakeCompleted() noexcept {
  g_livery_bake_generation.fetch_add(1u, std::memory_order_release);
}

uint64_t GetGuestLiveryBakeGeneration() noexcept {
  return g_livery_bake_generation.load(std::memory_order_acquire);
}

void PublishCoherentSimPoseSnapshot() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  if (!g_renderer_ready.load(std::memory_order_acquire)) return;
  auto* ks = rex::system::kernel_state();
  auto* mem = ks ? ks->memory() : nullptr;
  if (!mem) return;
  ScopedReadablePageCache page_cache_scope(g_tl_page_cache, mem, mem->access_epoch(),
                                           mem->access_epochs());
  const uint32_t world_raw = lavender_shift::render_settings::World();
  const uint32_t world = (world_raw && GuestReadable(mem, world_raw, 0x104u)) ? world_raw : 0u;
  if (!world) return;
  const uint32_t session = ReadGuestPtr(mem, world + 124u, 68u);
  if (!session) return;
  const uint32_t mode = ReadBeU32(mem, session + 56u);
  const uint32_t track_id = ReadBeU32(mem, session + 60u);
  if (mode != 3u && mode != 17u && mode != 18u) return;
  bool is_showroom_track = false;
  bool is_thumbnail_track = false;
  (void)ResolveWorldName(track_id, is_showroom_track, is_thumbnail_track);
  if (is_showroom_track || is_thumbnail_track) return;

  const uint32_t controller = ReadGuestPtr(mem, world + 0xFCu, 0x140u);
  if (!controller) return;
  const uint32_t begin = ReadBeU32(mem, world + 128u);
  const uint32_t end = ReadBeU32(mem, world + 132u);
  if (end < begin || end - begin > 4u * 64u || !GuestReadable(mem, begin, end - begin)) return;

  CoherentSimPoseSnapshot snap{};
  snap.sim_step_seq = g_coherent_sim_step_seq.fetch_add(1u, std::memory_order_relaxed) + 1u;
  snap.steady_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
  snap.world_addr = world;
  snap.track_id = track_id;
  snap.game_mode = mode;
  snap.camera_mode = ReadBeU32(mem, controller + 8u);
  for (int i = 0; i < 16; ++i) {
    snap.v_guest[i] = ReadBeF32(mem, controller + 0xF0u + uint32_t(i * 4));
  }
  snap.fov_rad = ReadBeF32(mem, controller + 0x130u);
  snap.near_plane = ReadGuestCameraNearPlane(mem, controller, snap.camera_mode);
  const double rx_v = snap.v_guest[0], ry_v = snap.v_guest[4], rz_v = snap.v_guest[8], rt_v = snap.v_guest[12];
  const double ux_v = snap.v_guest[1], uy_v = snap.v_guest[5], uz_v = snap.v_guest[9], ut_v = snap.v_guest[13];
  const double fx_v = snap.v_guest[2], fy_v = snap.v_guest[6], fz_v = snap.v_guest[10], ft_v = snap.v_guest[14];
  const double eye_d[3] = {
      -(rt_v * rx_v + ut_v * ux_v + ft_v * fx_v),
      -(rt_v * ry_v + ut_v * uy_v + ft_v * fy_v),
      -(rt_v * rz_v + ut_v * uz_v + ft_v * fz_v),
  };
  snap.camera_valid = IsValidGuestViewMatrix(snap.v_guest, eye_d) ? 1u : 0u;
  if (!snap.camera_valid) return;

  constexpr uint32_t kWheelStride = 1040u;
  constexpr uint32_t kWheelContactOfs = 800u;
  constexpr uint32_t kWheelRadiusOfs = 832u;
  constexpr uint32_t kBodyCgOfs = 0x4EE0u;
  static constexpr uint32_t kGuestWheelForShift[4] = {0u, 1u, 3u, 2u};

  for (uint32_t entry = begin; entry < end && snap.car_count < CoherentSimPoseSnapshot::kMaxCars;
       entry += 4u) {
    const uint32_t car = ReadGuestPtr(mem, entry, 12448u);
    if (!car) continue;
    const uint32_t dyn = ReadGuestPtr(mem, car + 0x2D90u, 3936u + 4u * kWheelStride);
    if (!dyn) continue;
    const uint32_t body = dyn - 0xAD0u;
    if (!GuestReadable(mem, body, kBodyCgOfs + 0x20u)) continue;
    const double cg_x = double(ReadBeF32(mem, body + kBodyCgOfs));
    const double cg_y = double(ReadBeF32(mem, body + kBodyCgOfs + 4u));
    const double cg_z = double(ReadBeF32(mem, body + kBodyCgOfs + 8u));
    if (!std::isfinite(cg_x) || !std::isfinite(cg_y) || !std::isfinite(cg_z)) continue;

    CoherentCarPose& cp = snap.cars[snap.car_count];
    cp = {};
    cp.stable_id = car;
    if (ReadBeU32(mem, car + 11728u) == 0u) {
      snap.player_stable_id = car;
    }
    cp.rx[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRxOfs);
    cp.rx[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRxOfs + 4u);
    cp.rx[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRxOfs + 8u);
    cp.ry[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRyOfs);
    cp.ry[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRyOfs + 4u);
    cp.ry[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRyOfs + 8u);
    cp.rz[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRzOfs);
    cp.rz[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRzOfs + 4u);
    cp.rz[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyRzOfs + 8u);
    const double cg[3] = {cg_x, cg_y, cg_z};
    const float cg_off[3] = {ReadBeF32(mem, body + Fh2CarL4Layout::kBodyCgOffOfs),
                             ReadBeF32(mem, body + Fh2CarL4Layout::kBodyCgOffOfs + 4u),
                             ReadBeF32(mem, body + Fh2CarL4Layout::kBodyCgOffOfs + 8u)};
    if (ComputeFh2ExactChassisOrigin(cg, cp.rx, cp.ry, cp.rz, cg_off, cp.position)) {
      cp.exact_chassis_transform = 1u;
    } else {
      cp.position[0] = cg_x;
      cp.position[1] = cg_y;
      cp.position[2] = cg_z;
      cp.exact_chassis_transform = 0u;
    }
    cp.velocity[0] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyVelOfs);
    cp.velocity[1] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyVelOfs + 4u);
    cp.velocity[2] = ReadBeF32(mem, body + Fh2CarL4Layout::kBodyVelOfs + 8u);
    cp.speed_mps = ReadBeF32(mem, dyn + 3128u);
    cp.rpm_rads = ReadBeF32(mem, dyn + 324u);
    cp.red_rads = ReadBeF32(mem, dyn + 452u);
    cp.max_rads = ReadBeF32(mem, dyn + 456u);
    cp.raw_gear = ReadU8(mem, dyn + 2240u);
    cp.has_telemetry = 1u;

    const float steer_in = ReadBeF32(mem, dyn + 3904u + 8u);
    float front_steer_sum = 0.0f;
    uint32_t front_steer_n = 0u;
    for (uint32_t w = 0u; w < 4u; ++w) {
      const uint32_t gw = kGuestWheelForShift[w];
      const uint32_t wb = dyn + 3936u + gw * kWheelStride;
      CoherentWheelPose& wp = cp.wheels[w];
      wp.omega_rad_s = ReadBeF32(mem, wb + 12u);
      wp.spin_rad = ReadBeF32(mem, wb + 8u);
      wp.radius = ReadBeF32(mem, wb + kWheelRadiusOfs);
      wp.contact = ReadU8(mem, wb + kWheelContactOfs);
      if (w < 2u) {
        const float vfwd[3] = {ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelVisualFwdOfs),
                               ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelVisualFwdOfs + 4u),
                               ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelVisualFwdOfs + 8u)};
        const float ffwd[3] = {ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelFwdFallbackOfs),
                               ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelFwdFallbackOfs + 4u),
                               ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelFwdFallbackOfs + 8u)};
        if (ComputeFh2WheelSteerRad(vfwd, ffwd, cp.rx, cp.rz, steer_in, wp.steer_rad)) {
          front_steer_sum += wp.steer_rad;
          ++front_steer_n;
        }
      }
      if (cp.exact_chassis_transform != 0u) {
        const double vis_hub[3] = {
            double(ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelHubPosOfs)),
            double(ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelHubPosOfs + 4u)),
            double(ReadBeF32(mem, wb + Fh2CarL4Layout::kWheelHubPosOfs + 8u)),
        };
        if (ComputeFh2WheelLocalCentre(cp.position, vis_hub, cp.rx, cp.ry, cp.rz,
                                       wp.local_centre)) {
          wp.valid_vis_hub = 1u;
          ++cp.valid_vis_hubs;
        }
      }
      if (wp.contact != 0u) {
        const double cpx = double(ReadBeF32(mem, wb + 208u));
        const double cpy = double(ReadBeF32(mem, wb + 212u));
        const double cpz = double(ReadBeF32(mem, wb + 216u));
        if (std::isfinite(cpx) && std::isfinite(cpy) && std::isfinite(cpz)) {
          const double cdx = cpx - cp.position[0];
          const double cdy = cpy - cp.position[1];
          const double cdz = cpz - cp.position[2];
          if (cdx * cdx + cdy * cdy + cdz * cdz < 16.0) {
            wp.contact_pos[0] = float(cpx);
            wp.contact_pos[1] = float(cpy);
            wp.contact_pos[2] = float(cpz);
            wp.has_contact_pos = 1u;
          }
        }
      }
    }
    if (front_steer_n > 0u) {
      cp.front_steer_rad = front_steer_sum / float(front_steer_n);
      cp.has_front_steer = 1u;
    }
    ++snap.car_count;
  }
  if (snap.car_count > 0u && snap.player_stable_id != 0u) {
    snap.valid = 1u;
    g_coherent_pose_ring.Publish(snap);
  }
#endif
}

void RequestParityBundle(std::string_view name) {
  RequestNamedParityBundle(std::string(name));
}

void ObserveWorldDrawContext(uint32_t draw_ctx_guest_addr) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  g_observed_world_pass9_count.fetch_add(1u, std::memory_order_relaxed);
  if (draw_ctx_guest_addr < 0x10000u) return;
  auto* ks = rex::system::kernel_state();
  auto* mem = ks ? ks->memory() : nullptr;
  if (!mem) return;
  ScopedReadablePageCache page_cache_scope(g_tl_page_cache, mem, mem->access_epoch(),
                                           mem->access_epochs());
  if (!GuestReadable(mem, draw_ctx_guest_addr, Fh2DrawContextLayout::kMinSize)) return;
  const auto* raw = mem->TranslateVirtual<const uint8_t*>(draw_ctx_guest_addr);
  Fh2ObservedAuthLighting obs{};
  if (!ExtractFh2AuthLightingFromDrawContext(raw, Fh2DrawContextLayout::kMinSize, obs)) {
    return;
  }
  float live_tod_sec = -1.0f;
  uint32_t live_track_id = 0u;
  const uint32_t world_raw = lavender_shift::render_settings::World();
  const uint32_t world = (world_raw && GuestReadable(mem, world_raw, 0x104u)) ? world_raw : 0u;
  if (world) {
    const uint32_t tod = ReadGuestPtr(mem, world + 232u, 10512u);
    if (tod) {
      const float sec = ReadBeF32(mem, tod + 10488u);
      if (std::isfinite(sec) && sec >= 0.0f && sec <= 86400.0f) live_tod_sec = sec;
    }
    const uint32_t session = ReadGuestPtr(mem, world + 124u, 68u);
    if (session) live_track_id = ReadBeU32(mem, session + 60u);
  }
  const uint32_t pres_mgr =
      ReadGuestPtr(mem, kGuestUi4ForzaUiManagerPtrAddr, kPresMgrSlotsEndOfs + 4u);
  auto read_guest_mem = [](void* user, uint32_t guest_addr, void* dst, size_t size) -> bool {
    auto* m = static_cast<rex::memory::Memory*>(user);
    if (!m || !dst || size == 0u || size > 65536u) return false;
    if (!GuestReadable(m, guest_addr, uint32_t(size))) return false;
    const uint8_t* p = m->TranslateVirtual<const uint8_t*>(guest_addr);
    if (!p) return false;
    std::memcpy(dst, p, size);
    return true;
  };
  const uint64_t obs_now_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count());
  PresentationShowroomSnapshot sr_snap{};
  if (pres_mgr && DecodePresentationShowroom(read_guest_mem, mem, pres_mgr, draw_ctx_guest_addr,
                                             obs_now_ns, sr_snap)) {
    live_track_id = sr_snap.track_id;
    live_tod_sec = -1.0f;
    UpdateObservedPresentationShowroom(sr_snap);
  } else {
    ClearObservedPresentationShowroom();
  }
  obs.dctx_addr = draw_ctx_guest_addr;
  obs.track_id = live_track_id;
  obs.tod_sec = live_tod_sec;
  g_auth_lighting_store.Publish(obs);
#else
  (void)draw_ctx_guest_addr;
#endif
}

void ObserveParticleSystemManager(uint32_t pmgr_guest_addr) {
  if (pmgr_guest_addr >= 0x10010u && (pmgr_guest_addr & 3u) == 0u) {
    g_observed_particle_mgr.store(pmgr_guest_addr, std::memory_order_release);
  }
}

void ClearParticleSystemManager(uint32_t pmgr_guest_addr) {
  uint32_t expected = pmgr_guest_addr;
  g_observed_particle_mgr.compare_exchange_strong(expected, 0u, std::memory_order_acq_rel);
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

// FH2 TU2 Zero-Xenos Frame-0 boot prime:
// Verified via XXH3_64bits on default_tu2.bin: all 4 pre-VdSwap(0) draws
// (VS 1E6883FCCDE1F688 @ 0x820D3C00, PS A4A965C189287B99 @ 0x820D3BD8) are
// D3DDevice_ClearF (sub_8241E000) calls starting in sub_82DC6D20 -> sub_82476E58
// right after Direct3D_CreateDevice (sub_82B734A0 -> sub_82B80208) finishes.
// Because shiftglue-sdk Fh1NativeExecutor latches native_full_bypass_frame_ on
// OnSwap(), emitting a single zero-draw PM4_XE_SWAP immediately after
// Direct3D_CreateDevice (from sub_82464680 SetDepthStencilSurface inside
// sub_824656D0, right before D3DDevice_Clear #1) latches full bypass before
// any clear/surface executes on Xenos while leaving xenos/compare modes intact.
void TryPrimeZeroXenosBeforeFirstDraw(uint32_t device, uint32_t caller_lr, PPCContext& ctx,
                                      uint8_t* base);

}  // namespace lavender_shift::native_renderer::forzatech_bridge

extern "C" REX_FUNC(__imp__sub_8241D0C8);
extern "C" REX_FUNC(__imp__sub_8241CE38);
extern "C" REX_FUNC(__imp__sub_82464680);

namespace lavender_shift::native_renderer::forzatech_bridge {

void TryPrimeZeroXenosBeforeFirstDraw(uint32_t device, uint32_t caller_lr, PPCContext& ctx,
                                      uint8_t* base) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
  if (g_boot_zero_xenos_primed.load(std::memory_order_acquire)) return;
  if (!g_full_bypass_active.load(std::memory_order_acquire)) return;
  // Skip the mid-D3DDevice_Init call inside sub_82B7FF88 (LR 0x82B8013C); wait
  // for the first post-CreateDevice SetDepthStencilSurface (sub_824656D0 -> 0x82465764).
  if (!device || !base || caller_lr == 0x82B8013Cu) return;
  if (State().IsGraphicsSystemFullBypassLatched()) {
    g_boot_zero_xenos_primed.store(true, std::memory_order_release);
    return;
  }
  auto* ks = rex::system::kernel_state();
  auto* mem = ks ? ks->memory() : nullptr;
  if (!mem) return;
  ScopedReadablePageCache page_cache_scope(g_tl_page_cache, mem, mem->access_epoch(),
                                           mem->access_epochs());
  if (!GuestReadable(mem, device, 11072u)) return;
  const uint8_t record_flags = ReadU8(mem, device + 11068u);
  if ((record_flags & 0x81u) != 0u) return;  // Ignore command-buffer devices & occlusion queries.
  if (ReadBeU32(mem, device + 11024u) == 0u || ReadBeU32(mem, device + 48u) == 0u) return;
  if (g_boot_zero_xenos_primed.exchange(true, std::memory_order_acq_rel)) return;

  const auto t0 = std::chrono::steady_clock::now();
  const PPCContext saved_ctx = ctx;
  ctx.r3.u64 = device;
  ctx.r4.u64 = 64u;
  __imp__sub_8241D0C8(ctx, base);
  const uint32_t ring_ptr = ctx.r3.u32;
  if (ring_ptr != 0u && GuestReadable(mem, ring_ptr + 4u, 256u)) {
    auto* dwords = mem->TranslateVirtual<uint32_t*>(ring_ptr + 4u);
    // Match VdSwap_entry (PM4_XE_SWAP count=4, kSwapSignature='SWAP', frontbuffer=0, 1280x720)
    // padded with PM4 Type-2 NOPs to the 64-dword block reserved by sub_8241D0C8(device, 64).
    dwords[0] = rex::byte_swap(0xC0036400u);  // MakePacketType3(PM4_XE_SWAP=0x64, count=4)
    dwords[1] = rex::byte_swap(0x53574150u);  // kSwapSignature = make_fourcc("SWAP")
    dwords[2] = 0u;                           // frontbuffer_ptr=0 (skipped under skip_eager_swap_texture)
    dwords[3] = rex::byte_swap(1280u);        // frontbuffer_width
    dwords[4] = rex::byte_swap(720u);         // frontbuffer_height
    const uint32_t nop_be = rex::byte_swap(0x80000000u);  // MakePacketType2()
    for (uint32_t i = 5u; i < 64u; ++i) dwords[i] = nop_be;
    *mem->TranslateVirtual<uint32_t*>(device + 48u) = rex::byte_swap(ring_ptr + 256u);
    ctx.r3.u64 = device;
    __imp__sub_8241CE38(ctx, base);
  }
  ctx = saved_ctx;

  bool latched = State().IsGraphicsSystemFullBypassLatched();
  while (!latched) {
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    if (elapsed >= std::chrono::milliseconds(500)) break;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    latched = State().IsGraphicsSystemFullBypassLatched();
  }
  const double wait_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  REXLOG_INFO(
      "ForzaTech Zero-Xenos: primed Frame-0 bypass before first guest D3D clear "
      "(caller=0x{:08X} latched={} wait_ms={:.2f})",
      caller_lr, latched ? 1 : 0, wait_ms);
#else
  (void)device;
  (void)caller_lr;
  (void)ctx;
  (void)base;
#endif
}

}  // namespace lavender_shift::native_renderer::forzatech_bridge

// D3DDevice_SetDepthStencilSurface (0x82464680): never bypassed (mutates
// device depth-stencil shadow state), used once post-CreateDevice to latch
// Frame-0 Zero-Xenos full bypass before the first D3DDevice_Clear emits draws.
extern "C" REX_FUNC(sub_82464680) {
  const uint32_t device = ctx.r3.u32;
  const uint32_t caller_lr = static_cast<uint32_t>(ctx.lr);
  __imp__sub_82464680(ctx, base);
  lavender_shift::native_renderer::forzatech_bridge::TryPrimeZeroXenosBeforeFirstDraw(
      device, caller_lr, ctx, base);
}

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
