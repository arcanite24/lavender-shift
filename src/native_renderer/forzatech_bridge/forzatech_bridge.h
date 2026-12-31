#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace rex::system {
class IGraphicsSystem;
}

struct ShiftCarThumbnailDesc;

namespace lavender_shift::native_renderer::forzatech_bridge {

struct MountConfig {
  std::filesystem::path game_root;
  std::filesystem::path tu_path;
  std::filesystem::path dlc_dir;
  std::filesystem::path cache_dir;
  std::vector<std::filesystem::path> mod_roots;
};

void Install(rex::system::IGraphicsSystem* graphics_system, const MountConfig& mount);
void Uninstall(rex::system::IGraphicsSystem* graphics_system);

void ObserveVdSwap(uint64_t source_frame_seq);

bool ShouldBypassGuest3dDisplayLists();
bool ShouldBypassGuestDirect3dDraws();
bool ShouldSkipDirect3dDraw(uint32_t device, const uint8_t* base);

void SetViewportAspectScale(float scale);
void SetNarrowView(bool narrow);
bool IsNarrowView();
void SetGameViewActive(bool active);
void SetMapViewActive(bool active);
void SetPauseMenuOpen(bool open);

void ObserveMovieOpened(std::string_view guest_path, bool skip_requested);
void NoteGuestMoviePoll();
bool IsNativeFmvActive();
bool ConsumeNativeFmvFinished();
void CloseNativeFmv();

bool IsDllLoaded();
bool IsNativeActive();
bool IsNativeFullBypassActive();
bool IsNativePureDrivingActive();
bool IsNativeUi4ExecutorReady();
uint32_t GetRenderAbiVersion();

void NotifySaveDecrypted();
void PrewarmPlayerCar(int32_t car_id, const char* media_name, uint64_t stable_id);
bool ShouldHoldLoadingScreenForPriming();
void RegisterLoadingScreenDeadline(uint32_t renderer_guest_addr);
void TriggerCollisionVfx(const double pos[3], const float normal[3], const float vel[3],
                         float rel_speed_mps, bool should_spark, bool glass_shatter);
void TriggerCollisionVfxEx(const double pos[3], const float normal[3], const float vel[3],
                           float rel_speed_mps, int32_t surface_index, bool is_scrape,
                           bool glass_shatter);
void TriggerWorldVfx(uint32_t kind, const double pos[3], const float dir[3], float intensity);

struct GuestRaceStatsSnapshot {
  double race_time_s = 0.0;
  double final_time_s = 0.0;
  float progress_01 = 0.0f;
  uint32_t place = 0u;
  uint32_t total_cars = 0u;
  uint8_t ended = 0u;
  uint8_t valid = 0u;
};
void PublishGuestRaceStats(const GuestRaceStatsSnapshot& stats);

struct GuestProfileHudSettings {
  uint8_t metric_units = 1u;
  uint8_t tcs_enabled = 1u;
  uint8_t stm_enabled = 0u;
  uint8_t valid = 0u;
};
void PublishGuestProfileSettings(const GuestProfileHudSettings& settings);

struct DualCaptureMeta {
  uint64_t frame_seq = 0u;
  uint32_t track_id = 0u;
  uint32_t game_mode = 0u;
  uint32_t camera_mode = 0u;
  uint32_t car_id = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t resident_draws = 0u;
  uint32_t draws_drawn = 0u;
  uint32_t draws_culled = 0u;
  uint32_t hiz_culled = 0u;
  uint32_t shadow_draws = 0u;
  uint32_t world_chunks = 0u;
  uint32_t world_tex_count = 0u;
  uint32_t upload_queue = 0u;
  uint32_t loaded_cars = 0u;
  uint32_t car_procedural_fallbacks = 0u;
  uint32_t msaa = 0u;
  uint64_t vram_used_bytes = 0u;
  uint64_t vram_budget_bytes = 0u;
  float time_of_day_sec = 0.0f;
  float adapted_luminance = 0.0f;
  float gpu_frame_ms = 0.0f;
  double eye_world[3]{};
  double car_world[3]{};
  bool is_paused = false;
  bool is_showroom = false;
  bool valid = false;
  char car_media_name[64]{};
  char world_name[32]{};
  char prior_renderer[16]{};
  char device_name[128]{};
};

bool BeginDualCapture(std::string* reason_out = nullptr);
bool WaitForDualCaptureReady(DualCaptureMeta& out_meta, uint32_t timeout_ms = 5000u);
void EndDualCapture();
bool IsDualCaptureActive();

struct NativeRenderUiSnapshot {
  bool dll_loaded = false;
  bool renderer_ready = false;
  bool native_active = false;
  bool full_bypass = false;
  bool has_stats = false;
  bool streaming_active = false;
  bool has_tod = false;
  bool has_lut = false;
  bool xb1_pack_mounted = false;
  uint8_t xb1_hd_tex_count = 0u;
  uint8_t xb1_hd_lut_count = 0u;
  uint16_t xb1_world_hd_tex_count = 0u;
  uint16_t xb1_car_model_count = 0u;
  uint8_t quality_preset = 4u;
  uint32_t render_w = 0u;
  uint32_t render_h = 0u;
  uint32_t output_w = 0u;
  uint32_t output_h = 0u;
  uint32_t msaa = 0u;
  uint32_t resident_draws = 0u;
  uint32_t draws_drawn = 0u;
  uint32_t draws_culled = 0u;
  uint32_t hiz_culled = 0u;
  uint32_t shadow_draws = 0u;
  uint32_t world_triangles = 0u;
  uint32_t world_chunks = 0u;
  uint32_t world_tex_count = 0u;
  uint32_t upload_queue = 0u;
  uint32_t loaded_cars = 0u;
  uint32_t car_procedural_fallbacks = 0u;
  uint32_t live_particles = 0u;
  uint32_t skid_segments = 0u;
  uint32_t crowd_spectators = 0u;
  uint32_t active_debris = 0u;
  uint32_t broken_props = 0u;
  uint64_t vram_used_bytes = 0u;
  uint64_t vram_budget_bytes = 0u;
  uint64_t world_tex_bytes = 0u;
  float tod_hours = 0.0f;
  float adapted_luminance = 0.0f;
  float gpu_frame_ms = 0.0f;
  double capture_ms = 0.0;
  double world_pos[3]{};
  char device_name[128]{};
  char features[96]{};
};
void GetNativeRenderUiSnapshot(NativeRenderUiSnapshot& out);
void NotifyDebugOverlayVisible(bool visible);

// FH2 TU2 main/sim-thread post-step coherent pose snapshot (loc_823FDD80 inside
// sub_823FDBF8). Captures camera view matrix, FOV, and all active vehicles'
// CG/basis/wheel hubs together into a wait-free 4-slot seqlock ring before the
// next simulation step begins.
void PublishCoherentSimPoseSnapshot();

// Requests a named Paired Parity Bundle dump when lavender_parity_bundle_dir is set.
void RequestParityBundle(std::string_view name);

// Live FH2 TU2 main-view CDrawContext (self + 59792) observed from sub_82449A58
// (pass_id == 9, sub_pass == 0) right after sub_82423C78 populates c196..c251.
void ObserveWorldDrawContext(uint32_t draw_ctx_guest_addr);

// Live FH2 TU2 CParticleSystemManagerNew* (comp + 16) observed from sub_82E97368
// and sub_82F76C00, cleared on sub_82F768E8 (~CParticleManagerComponent).
void ObserveParticleSystemManager(uint32_t pmgr_guest_addr);
void ClearParticleSystemManager(uint32_t pmgr_guest_addr);

// Opt-in Wave P2-5: forwards a packed ShiftUi4FixedFuncCommandStream to
// shift_render_submit_ui4_stream when lavender_ui4_passive_capture is enabled.
void SubmitUi4CommandStream(const void* stream_ptr);

// Slice 6: offscreen native car thumbnail render (UIThumbnail 302 / UIThumBig 303)
// and per-car digital gauge texture bindings (Render ABI v30).
bool RenderNativeCarThumbnailRgba(const ::ShiftCarThumbnailDesc& desc,
                                  std::vector<uint8_t>& out_rgba,
                                  std::string* err_out = nullptr);
bool SetCarDigitalGaugeRgba(uint64_t stable_id, const uint8_t* rgba, uint32_t width,
                            uint32_t height, std::string* err_out = nullptr);
bool SetCarDigitalGaugeBlocks(uint64_t stable_id, const uint8_t* data, size_t data_bytes,
                              uint32_t width, uint32_t height, uint32_t format,
                              std::string* err_out = nullptr);
void ClearCarDigitalGauge(uint64_t stable_id);

// Slice 5: guest livery bake completion generation counter for immediate showroom/world refresh.
void NotifyGuestLiveryBakeCompleted() noexcept;
uint64_t GetGuestLiveryBakeGeneration() noexcept;

// When HostUi displays a full-screen native retail UI4 menu (e.g., Settings),
// suppress guest UI4 stream playback (and legacy HUD overlay) so the guest
// pause menu does not bleed underneath; restore immediately on close.
void SetHostUiSuppressingGuestUi4(bool suppress) noexcept;
bool IsHostUiSuppressingGuestUi4() noexcept;

// When HostUi displays a live 3D world preview (e.g., F6 -> Graphics Split View
// or Fullscreen Peek), keep `is_paused = false` (skipping heavy Gaussian pause
// blur) and apply live graphics toggles with a shorter (~100 ms) debounce.
void SetHostUiLivePreview(bool active) noexcept;
bool IsHostUiLivePreview() noexcept;

// Read-only formatted live FPS / GPU ms summary for the HostUi Live Preview pill.
std::string FormatLivePreviewStats();

// Wave 2 Desktop Playtest Session Recorder (Render ABI v28+).
struct MissingEventRecord {
  uint32_t category = 0u;
  uint32_t count = 0u;
  uint64_t first_frame = 0u;
  uint64_t last_frame = 0u;
  int32_t car_id = 0;
  float world_pos[3]{};
  char key[128]{};
  char detail[128]{};
};

struct BridgeSessionTelemetry {
  uint64_t frame_seq = 0u;
  uint32_t track_id = 0u;
  uint32_t game_mode = 0u;
  uint32_t camera_mode = 0u;
  uint32_t car_id = 0u;
  uint32_t upload_queue = 0u;
  uint32_t car_procedural_fallbacks = 0u;
  uint32_t draws_drawn = 0u;
  uint32_t resident_draws = 0u;
  uint64_t vram_used_bytes = 0u;
  uint64_t vram_budget_bytes = 0u;
  float tod_hours = 0.0f;
  float gpu_frame_ms = 0.0f;
  double world_pos[3]{};
  bool is_paused = false;
  bool is_showroom = false;
  bool valid_3d = false;
  bool native_active = false;
  bool full_bypass = false;
  bool unexpected_xenos_fallback = false;
  char world_name[32]{};
  char car_media[64]{};
  char fallback_reason[64]{};
};

void SetSessionRecording(bool enabled);
uint32_t DrainMissingRenderEvents(MissingEventRecord* out_events, uint32_t max_events);
bool DumpCurrentFrameManifest(const std::filesystem::path& out_dir, bool include_depth,
                              std::string* err_out = nullptr);
void GetSessionTelemetry(BridgeSessionTelemetry& out);

}  // namespace lavender_shift::native_renderer::forzatech_bridge
