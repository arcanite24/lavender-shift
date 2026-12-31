#include "native_audio/forzatech_audio_bridge.h"

#include "diagnostics.h"
#include "guest_native/guest_native.h"
#include "native_audio/fh2_audio_l7.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/logging/macros.h>
#include <rex/ui/overlay/debug_overlay.h>

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
#include <shift/forzatech_audio_api.h>
static_assert(SHIFT_FORZATECH_AUDIO_ABI_VERSION >= 10u,
              "lavender-shift native audio bridge requires ForzaTech Audio ABI v10+");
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

REXCVAR_DEFINE_BOOL(
    lavender_native_audio, true, "Audio",
    "Replace guest FMOD/XMA2 driving audio with Shift Engine native "
    "shift_forzatech_audio.dll (toggleable live in F3 debug overlay)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(
    lavender_native_audio_dll, "", "Audio",
    "Optional explicit path to shift_forzatech_audio.dll / libshift_forzatech_audio.so")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(
    lavender_audio_audit, false, "Audio",
    "Log live guest CAudioDynamics snapshot transitions and native audio cue dispatches to JSONL")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(
    lavender_audio_stem_log, "", "Audio",
    "Optional JSONL output path for per-frame audio stem & telemetry logging (runs in both "
    "Xenos guest FMOD and Native audio modes for paired audio parity diffing)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

REXCVAR_DECLARE(bool, lavender_music);
REXCVAR_DECLARE(int32_t, lavender_mix_engine);
REXCVAR_DECLARE(int32_t, lavender_mix_opponents);
REXCVAR_DECLARE(int32_t, lavender_mix_tyres);
REXCVAR_DECLARE(int32_t, lavender_mix_wind);
REXCVAR_DECLARE(int32_t, lavender_mix_ambience);
REXCVAR_DECLARE(int32_t, lavender_mix_music);

namespace lavender_shift::native_audio::forzatech_audio_bridge {
namespace {

std::atomic<bool> g_ready{false};
std::atomic<bool> g_active{false};

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO

struct AudioApi {
#if defined(_WIN32)
  HMODULE handle = nullptr;
#else
  void* handle = nullptr;
#endif
  decltype(&shift_audio_create) create = nullptr;
  decltype(&shift_audio_destroy) destroy = nullptr;
  decltype(&shift_audio_mount_and_open) mount_and_open = nullptr;
  decltype(&shift_audio_set_world) set_world = nullptr;
  decltype(&shift_audio_swap_car) swap_car = nullptr;
  decltype(&shift_audio_push_vehicle_frame) push_vehicle_frame = nullptr;
  decltype(&shift_audio_push_other_cars) push_other_cars = nullptr;
  decltype(&shift_audio_set_snapshot_mode) set_snapshot_mode = nullptr;
  decltype(&shift_audio_set_race_audio_state) set_race_audio_state = nullptr;
  decltype(&shift_audio_set_master_gain) set_master_gain = nullptr;
  decltype(&shift_audio_set_bus_gains) set_bus_gains = nullptr;
  decltype(&shift_audio_set_full_dynamic_range) set_full_dynamic_range = nullptr;
  decltype(&shift_audio_radio_press) radio_press = nullptr;
  decltype(&shift_audio_radio_select) radio_select = nullptr;
  decltype(&shift_audio_radio_select_track) radio_select_track = nullptr;
  decltype(&shift_audio_set_radio_off) set_radio_off = nullptr;
  decltype(&shift_audio_trigger_ui) trigger_ui = nullptr;
  decltype(&shift_audio_play_ui_event) play_ui_event = nullptr;
  decltype(&shift_audio_trigger_vo) trigger_vo = nullptr;
  decltype(&shift_audio_trigger_satnav) trigger_satnav = nullptr;
  decltype(&shift_audio_trigger_freeroam_stinger) trigger_freeroam_stinger = nullptr;
  decltype(&shift_audio_set_homespace_mode) set_homespace_mode = nullptr;
  decltype(&shift_audio_set_rewinding) set_rewinding = nullptr;
  decltype(&shift_audio_radio_trigger) radio_trigger = nullptr;
  decltype(&shift_audio_trigger_collision) trigger_collision = nullptr;
  decltype(&shift_audio_trigger_landing) trigger_landing = nullptr;
  decltype(&shift_audio_sync_dynamics_snapshots) sync_dynamics_snapshots = nullptr;
  decltype(&shift_audio_sync_auth_mix) sync_auth_mix = nullptr;
  decltype(&shift_audio_set_dialog_ducking) set_dialog_ducking = nullptr;
  decltype(&shift_audio_set_ambience_state) set_ambience_state = nullptr;
  decltype(&shift_audio_push_showcase) push_showcase = nullptr;
  decltype(&shift_audio_trigger_firework) trigger_firework = nullptr;
  decltype(&shift_audio_set_pa_emitter) set_pa_emitter = nullptr;
  void (*set_weather_intensity)(ShiftAudioContext*, float, float) = nullptr;
  void (*set_xb1_quality)(ShiftAudioContext*, uint32_t) = nullptr;
  decltype(&shift_audio_render_stereo) render_stereo = nullptr;
  decltype(&shift_audio_get_stats) get_stats = nullptr;
  decltype(&shift_audio_set_session_recording) set_session_recording = nullptr;
  decltype(&shift_audio_copy_recent_pcm) copy_recent_pcm = nullptr;
  decltype(&shift_audio_drain_missing_events) drain_missing_events = nullptr;

  bool Load() {
    if (handle) return true;
    std::vector<std::filesystem::path> candidates;
    const std::string override_path = REXCVAR_GET(lavender_native_audio_dll);
    if (!override_path.empty()) candidates.emplace_back(override_path);
#if defined(_WIN32)
    wchar_t exe_buf[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
      candidates.push_back(std::filesystem::path(exe_buf).parent_path() /
                           "shift_forzatech_audio.dll");
    }
    if (const char* env = std::getenv("LAVENDER_SHIFT_FORZATECH_AUDIO_DLL"); env && *env) {
      candidates.emplace_back(env);
    }
#if defined(LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL)
    candidates.emplace_back(LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL);
#endif
#else
    if (const char* env = std::getenv("LAVENDER_SHIFT_FORZATECH_AUDIO_DLL"); env && *env) {
      candidates.emplace_back(env);
    }
    candidates.emplace_back("libshift_forzatech_audio.so");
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
          REXLOG_INFO("ForzaTech native audio loaded: {}", path.string());
          break;
        }
#if !defined(_WIN32)
        if (const char* err = dlerror()) {
          REXLOG_WARN("ForzaTech native audio dlopen({}) failed: {}", path.string(), err);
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
    create = reinterpret_cast<decltype(create)>(sym("shift_audio_create"));
    destroy = reinterpret_cast<decltype(destroy)>(sym("shift_audio_destroy"));
    mount_and_open = reinterpret_cast<decltype(mount_and_open)>(sym("shift_audio_mount_and_open"));
    set_world = reinterpret_cast<decltype(set_world)>(sym("shift_audio_set_world"));
    swap_car = reinterpret_cast<decltype(swap_car)>(sym("shift_audio_swap_car"));
    push_vehicle_frame =
        reinterpret_cast<decltype(push_vehicle_frame)>(sym("shift_audio_push_vehicle_frame"));
    push_other_cars =
        reinterpret_cast<decltype(push_other_cars)>(sym("shift_audio_push_other_cars"));
    set_snapshot_mode =
        reinterpret_cast<decltype(set_snapshot_mode)>(sym("shift_audio_set_snapshot_mode"));
    set_race_audio_state =
        reinterpret_cast<decltype(set_race_audio_state)>(sym("shift_audio_set_race_audio_state"));
    set_master_gain =
        reinterpret_cast<decltype(set_master_gain)>(sym("shift_audio_set_master_gain"));
    set_bus_gains =
        reinterpret_cast<decltype(set_bus_gains)>(sym("shift_audio_set_bus_gains"));
    set_full_dynamic_range = reinterpret_cast<decltype(set_full_dynamic_range)>(
        sym("shift_audio_set_full_dynamic_range"));
    radio_press = reinterpret_cast<decltype(radio_press)>(sym("shift_audio_radio_press"));
    radio_select = reinterpret_cast<decltype(radio_select)>(sym("shift_audio_radio_select"));
    radio_select_track = reinterpret_cast<decltype(radio_select_track)>(
        sym("shift_audio_radio_select_track"));
    set_radio_off = reinterpret_cast<decltype(set_radio_off)>(sym("shift_audio_set_radio_off"));
    trigger_ui = reinterpret_cast<decltype(trigger_ui)>(sym("shift_audio_trigger_ui"));
    play_ui_event =
        reinterpret_cast<decltype(play_ui_event)>(sym("shift_audio_play_ui_event"));
    trigger_vo = reinterpret_cast<decltype(trigger_vo)>(sym("shift_audio_trigger_vo"));
    trigger_satnav =
        reinterpret_cast<decltype(trigger_satnav)>(sym("shift_audio_trigger_satnav"));
    trigger_freeroam_stinger = reinterpret_cast<decltype(trigger_freeroam_stinger)>(
        sym("shift_audio_trigger_freeroam_stinger"));
    set_homespace_mode =
        reinterpret_cast<decltype(set_homespace_mode)>(sym("shift_audio_set_homespace_mode"));
    set_rewinding = reinterpret_cast<decltype(set_rewinding)>(sym("shift_audio_set_rewinding"));
    radio_trigger = reinterpret_cast<decltype(radio_trigger)>(sym("shift_audio_radio_trigger"));
    trigger_collision =
        reinterpret_cast<decltype(trigger_collision)>(sym("shift_audio_trigger_collision"));
    trigger_landing =
        reinterpret_cast<decltype(trigger_landing)>(sym("shift_audio_trigger_landing"));
    sync_dynamics_snapshots = reinterpret_cast<decltype(sync_dynamics_snapshots)>(
        sym("shift_audio_sync_dynamics_snapshots"));
    sync_auth_mix =
        reinterpret_cast<decltype(sync_auth_mix)>(sym("shift_audio_sync_auth_mix"));
    set_dialog_ducking =
        reinterpret_cast<decltype(set_dialog_ducking)>(sym("shift_audio_set_dialog_ducking"));
    set_ambience_state =
        reinterpret_cast<decltype(set_ambience_state)>(sym("shift_audio_set_ambience_state"));
    push_showcase =
        reinterpret_cast<decltype(push_showcase)>(sym("shift_audio_push_showcase"));
    trigger_firework =
        reinterpret_cast<decltype(trigger_firework)>(sym("shift_audio_trigger_firework"));
    set_pa_emitter =
        reinterpret_cast<decltype(set_pa_emitter)>(sym("shift_audio_set_pa_emitter"));
    set_weather_intensity =
        reinterpret_cast<decltype(set_weather_intensity)>(sym("shift_audio_set_weather_intensity"));
    set_xb1_quality =
        reinterpret_cast<decltype(set_xb1_quality)>(sym("shift_audio_set_xb1_quality"));
    render_stereo = reinterpret_cast<decltype(render_stereo)>(sym("shift_audio_render_stereo"));
    get_stats = reinterpret_cast<decltype(get_stats)>(sym("shift_audio_get_stats"));
    set_session_recording =
        reinterpret_cast<decltype(set_session_recording)>(sym("shift_audio_set_session_recording"));
    copy_recent_pcm =
        reinterpret_cast<decltype(copy_recent_pcm)>(sym("shift_audio_copy_recent_pcm"));
    drain_missing_events =
        reinterpret_cast<decltype(drain_missing_events)>(sym("shift_audio_drain_missing_events"));
    if (!create || !destroy || !mount_and_open || !push_vehicle_frame || !render_stereo) {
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
    mount_and_open = nullptr;
    set_world = nullptr;
    swap_car = nullptr;
    push_vehicle_frame = nullptr;
    push_other_cars = nullptr;
    set_snapshot_mode = nullptr;
    set_race_audio_state = nullptr;
    set_master_gain = nullptr;
    set_bus_gains = nullptr;
    set_full_dynamic_range = nullptr;
    radio_press = nullptr;
    radio_select = nullptr;
    radio_select_track = nullptr;
    set_radio_off = nullptr;
    trigger_ui = nullptr;
    play_ui_event = nullptr;
    trigger_vo = nullptr;
    trigger_satnav = nullptr;
    trigger_freeroam_stinger = nullptr;
    set_homespace_mode = nullptr;
    set_rewinding = nullptr;
    radio_trigger = nullptr;
    trigger_collision = nullptr;
    trigger_landing = nullptr;
    sync_dynamics_snapshots = nullptr;
    sync_auth_mix = nullptr;
    set_dialog_ducking = nullptr;
    set_ambience_state = nullptr;
    push_showcase = nullptr;
    trigger_firework = nullptr;
    set_pa_emitter = nullptr;
    set_weather_intensity = nullptr;
    set_xb1_quality = nullptr;
    render_stereo = nullptr;
    get_stats = nullptr;
    set_session_recording = nullptr;
    copy_recent_pcm = nullptr;
    drain_missing_events = nullptr;
  }
};

class AudioBridgeState {
 public:
  void Install(const MountConfig& mount) {
    std::lock_guard<std::mutex> lock(mutex_);
    mount_ = mount;
    installed_ = true;
    shutting_down_.store(false, std::memory_order_release);
  }

  void Uninstall() {
    shutting_down_.store(true, std::memory_order_release);
    FlushStemLog();
    SetOwned(false);
    lavender_shift::guest_native::SetNativeAudioEngineSource(nullptr, nullptr);
    g_ready.store(false, std::memory_order_release);
    JoinThreads();
    std::lock_guard<std::mutex> lock(mutex_);
    if (ctx_ && api_.destroy) {
      api_.destroy(ctx_);
      ctx_ = nullptr;
    }
    api_.Unload();
    installed_ = false;
  }

  void UpdateFromGuestScene(const DrivingAudioInput& in) {
    LogAudioStemFrame(in);
    if (!REXCVAR_GET(lavender_native_audio) || shutting_down_.load(std::memory_order_acquire)) {
      SetOwned(false);
      return;
    }
    if (!in.valid_driving) {
      const int32_t hmode = (in.track_id == 300u)
                                ? 1
                                : ((in.track_id == 301u) ? 2 : ((in.track_id == 304u) ? 3 : 0));
      if (g_ready.load(std::memory_order_acquire) && ctx_) {
        SyncAudioWorldLocked(in.track_id, in.position);
        if (api_.set_homespace_mode && hmode != last_homespace_mode_) {
          api_.set_homespace_mode(ctx_, hmode);
          last_homespace_mode_ = hmode;
        }
        if (hmode > 0 && !in.is_paused &&
            !lavender_shift::native_renderer::forzatech_bridge::IsNativeFmvActive()) {
          if (api_.set_snapshot_mode && last_snap_ != SHIFT_AUDIO_SNAP_UI_INTERIOR) {
            api_.set_snapshot_mode(ctx_, SHIFT_AUDIO_SNAP_UI_INTERIOR);
            last_snap_ = SHIFT_AUDIO_SNAP_UI_INTERIOR;
          }
          if (in.has_auth_mix && api_.sync_auth_mix) {
            PushAuthMixLocked(in);
          } else if (api_.sync_dynamics_snapshots && in.has_dyn_snapshots) {
            api_.sync_dynamics_snapshots(ctx_, in.dyn_snapshots);
          }
          SetOwned(true);
          return;
        }
      }
      SetOwned(false);
      return;
    }
    if (!init_started_.load(std::memory_order_acquire) && installed_) {
      StartAsyncInit(in);
      return;
    }
    if (!g_ready.load(std::memory_order_acquire)) {
      SetOwned(false);
      return;
    }

    if (!in.car_media.empty() && in.car_media != last_car_media_ &&
        !swap_busy_.load(std::memory_order_acquire)) {
      last_car_media_ = in.car_media;
      StartAsyncCarSwap(in.car_media, in.idle_rpm, in.redline_rpm, in.has_turbo,
                        in.has_supercharger);
    }
    SyncAudioWorldLocked(in.track_id, in.position);

    ShiftAudioVehicleFrame vf{};
    for (int i = 0; i < 3; ++i) {
      vf.position[i] = in.position[i];
      vf.velocity[i] = in.velocity[i];
      vf.right[i] = in.right[i];
      vf.forward[i] = in.forward[i];
    }
    vf.rpm = in.rpm;
    vf.idle_rpm = in.idle_rpm;
    vf.redline_rpm = in.redline_rpm;
    vf.throttle = in.throttle;
    vf.speed_mps = in.speed_mps;
    vf.gear = in.gear;
    vf.shifting = in.shifting ? 1u : 0u;
    vf.has_turbo = in.has_turbo ? 1u : 0u;
    vf.has_supercharger = in.has_supercharger ? 1u : 0u;
    vf.turbo_psi = in.turbo_psi;
    vf.turbo_norm_rpm = in.turbo_norm_rpm;
    vf.bov_open = in.bov_open ? 1u : 0u;
    vf.supercharger_norm_rpm = in.supercharger_norm_rpm;
    vf.sc_is_centrifugal = in.sc_is_centrifugal ? 1u : 0u;
    vf.clutch_pos = in.clutch_pos;
    vf.gear_ratio = in.gear_ratio;
    vf.top_speed_mph = in.top_speed_mph;
    vf.in_race = in.in_race ? 1u : 0u;
    vf.is_paused = in.is_paused ? 1u : 0u;
    vf.is_cockpit = in.is_cockpit ? 1u : 0u;
    vf.camera_view = in.camera_view;
    vf.is_electric = in.is_electric ? 1u : 0u;
    vf.time_of_day_hours = in.time_of_day_sec / 3600.0f;
    vf.engine_damage = in.engine_damage;
    vf.drivetrain_damage = in.drivetrain_damage;
    vf.active_aero_deploy = in.active_aero_deploy;
    vf.has_camera_pose = in.has_camera_pose ? 1u : 0u;
    if (in.has_camera_pose) {
      for (int i = 0; i < 3; ++i) {
        vf.camera_position[i] = in.camera_position[i];
        vf.camera_right[i] = in.camera_right[i];
        vf.camera_forward[i] = in.camera_forward[i];
      }
    }
    vf.engine_torque = in.has_engine_torque ? in.engine_torque : 0.0f;
    vf.has_engine_torque = in.has_engine_torque ? 1u : 0u;
    for (int w = 0; w < 4; ++w) {
      vf.wheels[w].slip_ratio = in.wheels[w].slip_ratio;
      vf.wheels[w].slip_angle = in.wheels[w].slip_angle;
      vf.wheels[w].wheel_rpm = in.wheels[w].wheel_rpm;
      vf.wheels[w].load = in.wheels[w].load;
      vf.wheels[w].bottom_out_force = in.wheels[w].bottom_out_force;
      vf.wheels[w].susp_vel = in.wheels[w].susp_vel;
      vf.wheels[w].surface_index = in.wheels[w].surface_index;
      vf.wheels[w].surface_group = in.wheels[w].surface_group;
      vf.wheels[w].contact = in.wheels[w].contact;
    }

    if (ctx_ && api_.push_vehicle_frame) {
      api_.push_vehicle_frame(ctx_, &vf);
      if (api_.push_other_cars) {
        const size_t n = std::min<size_t>(in.other_cars.size(), 32u);
        other_scratch_.resize(n);
        for (size_t i = 0; i < n; ++i) {
          const auto& s = in.other_cars[i];
          auto& d = other_scratch_[i];
          d = {};
          d.car_id = s.car_id;
          if (s.media_name[0] != '\0') {
            std::snprintf(d.media_name, sizeof(d.media_name), "%s", s.media_name);
          }
          d.idle_rpm = s.idle_rpm;
          d.redline_rpm = s.redline_rpm;
          for (int k = 0; k < 3; ++k) {
            d.position[k] = s.position[k];
            d.velocity[k] = s.velocity[k];
          }
          d.rpm = s.rpm;
          d.speed_mph = s.speed_mph;
          d.throttle = s.throttle;
          d.slip = s.slip;
          d.is_traffic = s.is_traffic;
          d.archetype = s.archetype;
          d.surface_group = s.surface_group;
        }
        api_.push_other_cars(ctx_, other_scratch_.data(), uint32_t(n));
      }
      // Single Authority Rule: when live TU2 CAudioDynamics 10x22 category gains are present,
      // shift_audio_sync_auth_mix owns all 22 category gains, 10 snapshot groups, and car-bus DSP
      // mode exclusively — never run competing set_snapshot_mode / set_race_audio_state /
      // set_dialog_ducking overrides on top.
      if (in.has_auth_mix && api_.sync_auth_mix) {
        PushAuthMixLocked(in);
        if (api_.set_master_gain && std::fabs(last_applied_duck_ - 1.0f) > 0.01f) {
          api_.set_master_gain(ctx_, 1.0f);
          last_applied_duck_ = 1.0f;
          duck_gain_ = 1.0f;
        }
        if (api_.set_dialog_ducking) api_.set_dialog_ducking(ctx_, 0u);
        last_snap_ = UINT32_MAX;
        last_race_mode_ = -1;
      } else {
        if (api_.set_snapshot_mode) {
          const uint32_t snap = in.is_paused ? SHIFT_AUDIO_SNAP_PAUSED
                                             : (in.in_race ? SHIFT_AUDIO_SNAP_RACE
                                                           : SHIFT_AUDIO_SNAP_FREEROAM);
          if (snap != last_snap_) {
            api_.set_snapshot_mode(ctx_, snap);
            last_snap_ = snap;
          }
        }
        if (api_.set_race_audio_state && in.in_race) {
          const int32_t rmode = in.pre_event ? 1 : 3;
          if (rmode != last_race_mode_) {
            api_.set_race_audio_state(ctx_, rmode, 0, 0, -1.0);
            last_race_mode_ = rmode;
          }
        } else {
          last_race_mode_ = -1;
        }
        if (api_.sync_dynamics_snapshots && in.has_dyn_snapshots) {
          api_.sync_dynamics_snapshots(ctx_, in.dyn_snapshots);
          if (api_.set_master_gain && std::fabs(last_applied_duck_ - 1.0f) > 0.01f) {
            api_.set_master_gain(ctx_, 1.0f);
            last_applied_duck_ = 1.0f;
            duck_gain_ = 1.0f;
          }
          if (api_.set_dialog_ducking) api_.set_dialog_ducking(ctx_, 0u);
          if (REXCVAR_GET(lavender_audio_audit)) {
            for (int g = 0; g < 9; ++g) {
              if (in.dyn_snapshots[g] != last_audit_snaps_[g]) {
                last_audit_snaps_[g] = in.dyn_snapshots[g];
                diagnostics::RecordEvent("audio.dynamics_snapshot",
                                         {{"group", std::to_string(g)},
                                          {"snapshot_id", std::to_string(in.dyn_snapshots[g])}});
              }
            }
          }
        } else if (api_.set_dialog_ducking) {
          api_.set_dialog_ducking(ctx_, in.vo_ducking ? 1u : 0u);
        }
      }
      if (api_.set_ambience_state) {
        const float cam_t = in.is_cockpit ? 1.0f : 0.0f;
        api_.set_ambience_state(ctx_, in.in_race ? 1.0f : 0.0f, in.pre_event ? 1.0f : 0.0f,
                                cam_t, in.in_race ? 0.85f : 0.25f);
      }
      if (api_.set_xb1_quality && in.xb1_quality_preset != last_xb1_quality_) {
        api_.set_xb1_quality(ctx_, in.xb1_quality_preset);
        last_xb1_quality_ = in.xb1_quality_preset;
      }
      if (api_.set_weather_intensity) {
        api_.set_weather_intensity(ctx_, in.weather_rain_intensity, in.weather_storm_weight);
      }
      if (api_.set_pa_emitter) {
        if (in.has_radio_3d_source && in.radio_3d_active) {
          api_.set_pa_emitter(ctx_, 1u, in.radio_3d_pos, in.radio_3d_min_dist,
                              in.radio_3d_max_dist);
        } else {
          api_.set_pa_emitter(ctx_, 0u, nullptr, 0.0f, 0.0f);
        }
      }
      if (api_.set_homespace_mode) {
        const int32_t hmode = (in.track_id == 300u)
                                  ? 1
                                  : ((in.track_id == 301u) ? 2 : ((in.track_id == 304u) ? 3 : 0));
        if (hmode != last_homespace_mode_) {
          api_.set_homespace_mode(ctx_, hmode);
          last_homespace_mode_ = hmode;
        }
      }
      DrainAuthoritativeGuestCollisions(in);
      DetectPhysicsImpulses(in);
      SyncMixAndRadioLocked(in);
    }

    const bool want_own =
        in.pure_driving && !in.is_paused &&
        !lavender_shift::native_renderer::forzatech_bridge::IsNativeFmvActive();
    if (want_own) {
      if (stable_frames_ < 4u) ++stable_frames_;
    } else {
      stable_frames_ = 0u;
    }
    SetOwned(want_own && stable_frames_ >= 4u);
  }

  void NotifyNotDriving() {
    stable_frames_ = 0u;
    have_prev_vel_ = false;
    airborne_s_ = 0.0f;
    SetOwned(false);
  }

  void TriggerUiCue(uint32_t cue) {
    RecordStemEvent("ui:cue_" + std::to_string(cue));
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.trigger_ui) return;
    api_.trigger_ui(ctx_, cue);
  }

  void PlayUiEvent(const char* play_name, const char* scene, float gain) {
    RecordStemEvent(play_name ? std::string("ui:") + play_name : std::string("ui:event"));
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.play_ui_event) return;
    api_.play_ui_event(ctx_, play_name, scene, gain);
  }

  void TriggerVo(const char* trigger_id, bool interrupt, int32_t variant) {
    RecordStemEvent(trigger_id ? std::string("vo:") + trigger_id : std::string("vo:trigger"));
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.trigger_vo) return;
    api_.trigger_vo(ctx_, trigger_id, interrupt ? 1u : 0u, variant);
  }

  void TriggerCollision(float rel_speed_mps, const float pos[3], bool is_car_on_car, bool is_break,
                        int16_t surface_type_index, const char* prop_stem) {
    RecordStemEvent(is_break ? "sfx:smash_break"
                             : (is_car_on_car ? "sfx:collision_car" : "sfx:collision_world"));
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.trigger_collision) return;
    collision_cooldown_s_ = std::max(collision_cooldown_s_, 0.14f);
    api_.trigger_collision(ctx_, rel_speed_mps, pos, is_car_on_car ? 1u : 0u, is_break ? 1u : 0u,
                           surface_type_index, prop_stem);
  }

  void TriggerLanding(float impact_speed_mps, float air_time_s, const float pos[3],
                      uint8_t surface_hint) {
    RecordStemEvent("sfx:landing");
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.trigger_landing) return;
    api_.trigger_landing(ctx_, impact_speed_mps, air_time_s, pos, surface_hint);
  }

  void TriggerFreeroamStinger(uint32_t kind) {
    RecordStemEvent("stinger:" + std::to_string(kind));
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.trigger_freeroam_stinger) return;
    api_.trigger_freeroam_stinger(ctx_, kind);
  }

  void PushShowcase(const ShowcaseAudioInput& sc) {
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.push_showcase) return;
    ShiftAudioShowcaseState st{};
    st.active = sc.active ? 1u : 0u;
    st.kind = sc.kind;
    for (int k = 0; k < 3; ++k) {
      st.position[k] = sc.position[k];
      st.velocity[k] = sc.velocity[k];
    }
    st.speed_mps = sc.speed_mps;
    st.bank_rad = sc.bank_rad;
    st.pitch_rad = sc.pitch_rad;
    api_.push_showcase(ctx_, &st);
  }

  void TriggerFirework(float dist_m, float pan_lr, float gain) {
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.trigger_firework) return;
    api_.trigger_firework(ctx_, dist_m, pan_lr, gain);
  }

  bool GetRadioHudSnapshot(RadioHudSnapshot& out) {
    out = {};
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.get_stats) return false;
    ShiftAudioStats st{};
    if (api_.get_stats(ctx_, &st) != 0) return false;
    out.station_id = st.radio_station;
    out.off = (st.radio_off != 0u);
    out.popup_alpha = std::clamp(st.radio_popup_alpha, 0.0f, 1.0f);
    out.popup_visible = (out.popup_alpha > 0.005f);
    out.is_press = (st.radio_popup_is_press != 0u);
    std::snprintf(out.station_name, sizeof(out.station_name), "%s", st.radio_station_name);
    std::snprintf(out.track, sizeof(out.track), "%s", st.radio_track);
    std::snprintf(out.artist, sizeof(out.artist), "%s", st.radio_artist);
    return true;
  }

  void DrawDebugOverlaySection() {
    const bool enabled = REXCVAR_GET(lavender_native_audio);
    const bool ready = g_ready.load(std::memory_order_acquire);
    const bool active = g_active.load(std::memory_order_acquire);
    ImGui::Separator();
    const char* status = !enabled ? "OFF (RETAIL FMOD)"
                                  : (active ? "ACTIVE (FMOD IDLE)" : (ready ? "STANDBY" : "LOADING"));
    const ImVec4 col = !enabled ? ImVec4(0.65f, 0.72f, 0.80f, 1.0f)
                                : (active ? ImVec4(0.35f, 0.92f, 0.52f, 1.0f)
                                          : ImVec4(0.95f, 0.75f, 0.30f, 1.0f));
    ImGui::TextColored(col, "Shift Engine Native Audio [%s]", status);
    ImGui::SameLine();
    if (ImGui::SmallButton(enabled ? "Switch to Retail FMOD##na" : "Enable Native Audio##na")) {
      REXCVAR_SET(lavender_native_audio, !enabled);
    }
    if (enabled && ready && ctx_ && api_.get_stats) {
      ShiftAudioStats st{};
      if (api_.get_stats(ctx_, &st) == 0) {
        ImGui::Text("  Car %s  Blocks %llu  Peak %.2f  Avg %.2fms",
                    st.active_car[0] ? st.active_car : "?",
                    static_cast<unsigned long long>(st.blocks_rendered), st.peak, st.avg_block_ms);
        if (st.now_playing[0]) ImGui::Text("  Radio: %s", st.now_playing);
        if (api_.radio_press) {
          ImGui::SameLine();
          if (ImGui::SmallButton("<##rad_prev")) api_.radio_press(ctx_, -1);
          ImGui::SameLine();
          if (ImGui::SmallButton(">##rad_next")) api_.radio_press(ctx_, +1);
        }
      }
    }
  }

  void GetDebugUiSnapshot(AudioDebugUiSnapshot& out) {
    out = {};
    out.enabled = REXCVAR_GET(lavender_native_audio);
    out.ready = g_ready.load(std::memory_order_acquire);
    out.active = g_active.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lock(mutex_);
    if (out.ready && ctx_ && api_.get_stats) {
      ShiftAudioStats st{};
      if (api_.get_stats(ctx_, &st) == 0) {
        out.has_stats = true;
        out.blocks_rendered = st.blocks_rendered;
        out.peak = st.peak;
        out.avg_block_ms = st.avg_block_ms;
        std::snprintf(out.active_car, sizeof(out.active_car), "%s", st.active_car);
        std::snprintf(out.now_playing, sizeof(out.now_playing), "%s", st.now_playing);
      }
    }
  }

  void PressRadioFromUi(int dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (g_ready.load(std::memory_order_acquire) && ctx_ && api_.radio_press) {
      api_.radio_press(ctx_, dir < 0 ? -1 : +1);
    }
  }

  void FlushStemLog() {
    std::lock_guard<std::mutex> lk(stem_mutex_);
    stem_log_flushed_ = true;
    stem_armed_started_ = false;
    if (stem_ofs_.is_open()) {
      stem_ofs_.flush();
      stem_ofs_.close();
    }
  }

  void SetSessionRecording(bool enabled) {
    session_recording_enabled_.store(enabled, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mutex_);
    if (ctx_ && api_.set_session_recording) {
      api_.set_session_recording(ctx_, enabled ? 1u : 0u);
    }
  }

  uint32_t CopyRecentNativePcm(float* out_interleaved_lr, uint32_t max_frames,
                               uint32_t* out_sample_rate) {
    if (out_sample_rate) *out_sample_rate = 48000u;
    if (!out_interleaved_lr || max_frames == 0u) return 0u;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.copy_recent_pcm) return 0u;
    return api_.copy_recent_pcm(ctx_, out_interleaved_lr, max_frames, out_sample_rate);
  }

  uint32_t DrainMissingAudioEvents(AudioMissingEventRecord* out_events, uint32_t max_events) {
    if (!out_events || max_events == 0u) return 0u;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!g_ready.load(std::memory_order_acquire) || !ctx_ || !api_.drain_missing_events) return 0u;
    std::vector<ShiftAudioMissingEvent> tmp(max_events);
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

  void GetSessionState(AudioSessionState& out) {
    out = {};
    out.ready = g_ready.load(std::memory_order_acquire);
    out.active = g_active.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lock(mutex_);
    if (out.ready && ctx_ && api_.get_stats) {
      ShiftAudioStats st{};
      if (api_.get_stats(ctx_, &st) == 0) {
        out.in_tunnel = st.in_tunnel != 0u;
        out.radio_off = st.radio_off != 0u;
        out.radio_station = st.radio_station;
        out.blocks_rendered = st.blocks_rendered;
        out.stalls = st.stalls;
        out.underruns = st.underruns;
        out.peak = st.peak;
        out.avg_block_ms = st.avg_block_ms;
        std::snprintf(out.active_car, sizeof(out.active_car), "%s", st.active_car);
        std::snprintf(out.now_playing, sizeof(out.now_playing), "%s", st.now_playing);
        std::snprintf(out.radio_station_name, sizeof(out.radio_station_name), "%s",
                      st.radio_station_name);
        std::snprintf(out.radio_track, sizeof(out.radio_track), "%s", st.radio_track);
        std::snprintf(out.radio_artist, sizeof(out.radio_artist), "%s", st.radio_artist);
      }
    }
  }

 private:
  void RecordStemEvent(std::string ev) {
    if (REXCVAR_GET(lavender_audio_stem_log).empty()) return;
    std::lock_guard<std::mutex> lk(stem_mutex_);
    if (pending_stem_events_.size() < 16u) {
      pending_stem_events_.push_back(std::move(ev));
    }
  }

  void LogAudioStemFrame(const DrivingAudioInput& in) {
    const std::string log_path = REXCVAR_GET(lavender_audio_stem_log);
    if (log_path.empty()) return;
    float out_rms_l = 0.0f;
    float out_rms_r = 0.0f;
    lavender_shift::guest_native::GetRecentAudioBlockRms(out_rms_l, out_rms_r);
    const float out_rms = std::sqrt(0.5f * (out_rms_l * out_rms_l + out_rms_r * out_rms_r));
    int32_t off_idx = Fh2AudioL7Layout::kRadioOffIndex;
    const int32_t guest_st = lavender_shift::guest_native::GetGuestRadioStation(&off_idx);
    uint8_t in_tunnel = 0u;
    if (g_ready.load(std::memory_order_acquire) && ctx_ && api_.get_stats) {
      ShiftAudioStats st{};
      if (api_.get_stats(ctx_, &st) == 0) in_tunnel = st.in_tunnel;
    }
    float max_slip = 0.0f;
    uint8_t surf_grp = 0u;
    for (int w = 0; w < 4; ++w) {
      max_slip = std::max(max_slip, std::fabs(in.wheels[w].slip_ratio));
      max_slip = std::max(max_slip, std::fabs(in.wheels[w].slip_angle));
      if (in.wheels[w].contact != 0u) surf_grp = in.wheels[w].surface_group;
    }

    std::lock_guard<std::mutex> lk(stem_mutex_);
    if (stem_log_flushed_) return;
    if (!stem_ofs_.is_open()) {
      const std::filesystem::path p(log_path);
      std::error_code ec;
      if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
      const auto mode = std::ios::binary | (stem_log_opened_once_ ? std::ios::app : std::ios::trunc);
      stem_ofs_.open(p, mode);
      if (!stem_ofs_.is_open()) return;
      stem_log_opened_once_ = true;
    }
    const uint64_t fidx = ++stem_frame_seq_;
    const bool armed_now = lavender_shift::guest_native::IsAudioDumpWavArmed();
    double armed_elapsed_s = -1.0;
    if (armed_now) {
      const auto now_tp = std::chrono::steady_clock::now();
      if (!stem_armed_started_) {
        stem_armed_started_ = true;
        stem_armed_t0_ = now_tp;
      }
      armed_elapsed_s = std::chrono::duration<double>(now_tp - stem_armed_t0_).count();
    }
    char buf[1024];
    std::snprintf(
        buf, sizeof(buf),
        "{\"frame\":%llu,\"native_enabled\":%s,\"native_active\":%s,\"valid_driving\":%s,"
        "\"audio_capture_armed\":%s,\"armed_elapsed_s\":%.4f,\"fmod_mode\":\"%s\","
        "\"rpm\":%.2f,\"idle_rpm\":%.1f,\"redline_rpm\":%.1f,\"throttle\":%.4f,"
        "\"engine_torque\":%.4f,\"has_engine_torque\":%s,"
        "\"speed_mps\":%.3f,\"gear\":%d,\"shifting\":%s,\"other_car_count\":%zu,"
        "\"max_wheel_slip\":%.4f,\"surface_group\":%u,\"in_tunnel\":%u,"
        "\"radio_station\":%d,\"radio_off\":%s,"
        "\"radio_3d_pa_active\":%s,\"radio_3d_pos\":[%.2f,%.2f,%.2f],"
        "\"radio_3d_dist\":[%.1f,%.1f],\"guest_collision_hook_active\":%s,"
        "\"output_rms_l\":%.6f,\"output_rms_r\":%.6f,\"output_rms\":%.6f,"
        "\"bus_gains\":[",
        static_cast<unsigned long long>(fidx),
        REXCVAR_GET(lavender_native_audio) ? "true" : "false",
        g_active.load(std::memory_order_acquire) ? "true" : "false",
        in.valid_driving ? "true" : "false",
        armed_now ? "true" : "false",
        armed_elapsed_s,
        lavender_shift::guest_native::IsFmodOutputInNativeMode() ? "native" : "guest",
        in.rpm, in.idle_rpm, in.redline_rpm, in.throttle,
        in.engine_torque, in.has_engine_torque ? "true" : "false",
        in.speed_mps, in.gear, in.shifting ? "true" : "false", in.other_cars.size(), max_slip,
        unsigned(surf_grp), unsigned(in_tunnel), guest_st,
        (guest_st < 0 || guest_st == off_idx) ? "true" : "false",
        (in.has_radio_3d_source && in.radio_3d_active) ? "true" : "false",
        in.radio_3d_pos[0], in.radio_3d_pos[1], in.radio_3d_pos[2],
        in.radio_3d_min_dist, in.radio_3d_max_dist,
        lavender_shift::guest_native::IsGuestCollisionAudioHookActive() ? "true" : "false",
        out_rms_l, out_rms_r, out_rms);
    std::string line(buf);
    for (int i = 0; i < 22; ++i) {
      if (i) line.push_back(',');
      char gb[24];
      std::snprintf(gb, sizeof(gb), "%.4f", in.has_auth_mix ? in.auth_category_gains[i] : 1.0f);
      line += gb;
    }
    line += "],\"active_fev_events\":[";
    for (size_t i = 0; i < pending_stem_events_.size(); ++i) {
      if (i) line.push_back(',');
      line.push_back('"');
      for (char c : pending_stem_events_[i]) {
        if (c == '"' || c == '\\') line.push_back('\\');
        if (static_cast<unsigned char>(c) >= 0x20u) line.push_back(c);
      }
      line.push_back('"');
    }
    pending_stem_events_.clear();
    line += "]}\n";
    stem_ofs_.write(line.data(), static_cast<std::streamsize>(line.size()));
  }
  static int RenderStereoThunk(void* user, float* out_lr, int frames) {
    auto* self = static_cast<AudioBridgeState*>(user);
    if (!self || !g_ready.load(std::memory_order_acquire) || !self->ctx_ ||
        !self->api_.render_stereo) {
      return 0;
    }
    return self->api_.render_stereo(self->ctx_, out_lr, frames);
  }

  void SetOwned(bool own) {
    const bool prev = g_active.exchange(own, std::memory_order_acq_rel);
    if (prev != own) {
      lavender_shift::guest_native::SetNativeAudioEngineSource(own ? &RenderStereoThunk : nullptr,
                                                               this);
      diagnostics::RecordEvent("audio.forzatech_native_mode", {{"active", own ? "1" : "0"}});
    }
  }

  void StartAsyncInit(const DrivingAudioInput& in) {
    if (init_started_.exchange(true, std::memory_order_acq_rel)) return;
    MountConfig mount_copy;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      mount_copy = mount_;
    }
    const std::string car = in.car_media.empty() ? std::string("LAM_Huracan_15") : in.car_media;
    const std::string_view resolved_world = ResolveFh2AudioWorldName(in.track_id);
    const std::string world = resolved_world.empty() ? std::string("anthem")
                                                     : std::string(resolved_world);
    const double idle = in.idle_rpm;
    const double red = in.redline_rpm;
    const float sx = in.position[0], sy = in.position[1], sz = in.position[2];
    last_car_media_ = car;
    last_world_name_ = world;
    init_thread_ = std::thread([this, mount_copy, car, world, idle, red, sx, sy, sz]() {
      if (shutting_down_.load(std::memory_order_acquire)) return;
      if (!api_.Load()) {
        REXLOG_WARN("ForzaTech native audio DLL not found; keeping guest FMOD");
        return;
      }
      ShiftAudioContext* c = nullptr;
      char err[256]{};
      if (api_.create(SHIFT_FORZATECH_AUDIO_ABI_VERSION, &c, err, sizeof(err)) != 0 || !c) {
        REXLOG_WARN("ForzaTech shift_audio_create failed: {}", err);
        return;
      }
      const std::string game_u8 = mount_copy.game_root.string();
      const std::string tu_u8 = mount_copy.tu_path.string();
      const std::string dlc_u8 = mount_copy.dlc_dir.string();
      const std::string cache_u8 = mount_copy.cache_dir.string();
      std::vector<std::string> mod_u8;
      std::vector<const char*> mod_ptrs;
      for (const auto& m : mount_copy.mod_roots) {
        if (mod_u8.size() >= SHIFT_AUDIO_MAX_EXTRA_ROOTS) break;
        mod_u8.push_back(m.string());
      }
      for (const auto& s : mod_u8) mod_ptrs.push_back(s.c_str());

      ShiftAudioMountDesc md{};
      md.abi_version = SHIFT_FORZATECH_AUDIO_ABI_VERSION;
      md.sample_rate = 48000u;
      md.game_root = game_u8.c_str();
      md.tu_path = tu_u8.empty() ? nullptr : tu_u8.c_str();
      md.dlc_dir = dlc_u8.empty() ? nullptr : dlc_u8.c_str();
      md.cache_dir = cache_u8.empty() ? nullptr : cache_u8.c_str();
      md.world_name = world.c_str();
      md.initial_car_media = car.c_str();
      md.idle_rpm = idle;
      md.redline_rpm = red;
      md.spawn_pos[0] = sx;
      md.spawn_pos[1] = sy;
      md.spawn_pos[2] = sz;
      md.mod_root_count = uint32_t(mod_ptrs.size());
      for (size_t i = 0; i < mod_ptrs.size(); ++i) md.mod_roots[i] = mod_ptrs[i];
      md.game_id = "fh2";
      md.title_id = 2u;  // SHIFT_TITLE_FH2 (Xbox 360 FH2 TU2)
      md.disc2_path = nullptr;

      if (api_.mount_and_open(c, &md, err, sizeof(err)) != 0) {
        REXLOG_WARN("ForzaTech shift_audio_mount_and_open failed: {}", err);
        api_.destroy(c);
        return;
      }
      if (shutting_down_.load(std::memory_order_acquire)) {
        api_.destroy(c);
        return;
      }
      ctx_ = c;
      if (api_.set_session_recording &&
          session_recording_enabled_.load(std::memory_order_acquire)) {
        api_.set_session_recording(ctx_, 1u);
      }
      g_ready.store(true, std::memory_order_release);
      REXLOG_INFO("ForzaTech native audio ready (game=fh2, world={}, car={})", world, car);
      diagnostics::RecordEvent("audio.forzatech_native_ready", {{"world", world}, {"car", car}});
    });
  }

  void StartAsyncCarSwap(const std::string& car, double idle, double red, bool turbo, bool sc) {
    if (swap_busy_.exchange(true, std::memory_order_acq_rel)) return;
    if (swap_thread_.joinable()) swap_thread_.join();
    swap_thread_ = std::thread([this, car, idle, red, turbo, sc]() {
      if (!shutting_down_.load(std::memory_order_acquire) && ctx_ && api_.swap_car) {
        char err[256]{};
        (void)api_.swap_car(ctx_, car.c_str(), idle, red, turbo ? 1u : 0u, sc ? 1u : 0u, err,
                            sizeof(err));
      }
      swap_busy_.store(false, std::memory_order_release);
    });
  }

  void SyncMixAndRadioLocked(const DrivingAudioInput& in) {
    if (!ctx_) return;
    const int32_t m_eng = REXCVAR_GET(lavender_mix_engine);
    const int32_t m_opp = REXCVAR_GET(lavender_mix_opponents);
    const int32_t m_tyr = REXCVAR_GET(lavender_mix_tyres);
    const int32_t m_wnd = REXCVAR_GET(lavender_mix_wind);
    const int32_t m_amb = REXCVAR_GET(lavender_mix_ambience);
    const int32_t m_mus = REXCVAR_GET(lavender_mix_music);
    if (!mix_synced_ || m_eng != last_mix_[0] || m_opp != last_mix_[1] || m_tyr != last_mix_[2] ||
        m_wnd != last_mix_[3] || m_amb != last_mix_[4] || m_mus != last_mix_[5]) {
      mix_synced_ = true;
      last_mix_[0] = m_eng;
      last_mix_[1] = m_opp;
      last_mix_[2] = m_tyr;
      last_mix_[3] = m_wnd;
      last_mix_[4] = m_amb;
      last_mix_[5] = m_mus;
      if (api_.set_bus_gains) {
        auto pct = [](int32_t v) { return std::clamp(float(v) * 0.01f, 0.0f, 2.0f); };
        api_.set_bus_gains(ctx_, pct(m_eng), pct(m_opp), pct(m_tyr), pct(m_wnd), pct(m_amb),
                           pct(m_mus));
      }
    }
    const bool custom_music = REXCVAR_GET(lavender_music);
    if (api_.set_radio_off && custom_music != last_custom_music_) {
      last_custom_music_ = custom_music;
      api_.set_radio_off(ctx_, custom_music ? 1u : 0u);
      if (!custom_music) {
        last_guest_station_ = -2;
        last_guest_track_key_[0] = '\0';
        last_guest_track_index_ = -2;
      }
    }
    if (!custom_music) {
      int32_t off_idx = Fh2AudioL7Layout::kRadioOffIndex;
      const int32_t guest_st = lavender_shift::guest_native::GetGuestRadioStation(&off_idx);
      lavender_shift::guest_native::GuestRadioTrack track_snap{};
      const bool have_track = lavender_shift::guest_native::GetGuestRadioTrack(track_snap);
      const int32_t eff_st = (have_track && track_snap.station >= 0) ? track_snap.station : guest_st;
      const int32_t eff_off =
          (have_track && track_snap.station >= 0) ? track_snap.off_index : off_idx;
      bool should_send = false;
      bool user_change = false;
      Fh2GuestRadioTrackSelection sel{};
      if (eff_st >= 0 &&
          ResolveFh2RadioTrackSyncDecision(
              eff_st, eff_off, have_track ? track_snap.track_key : nullptr,
              have_track ? track_snap.track_index : -1,
              have_track ? track_snap.hud_title : nullptr,
              have_track ? track_snap.hud_station : -1, last_guest_station_,
              last_guest_track_key_, last_guest_track_index_, should_send, user_change, sel,
              have_track ? track_snap.position_ms : 0u)) {
        if (should_send) {
          const bool st_changed = (sel.station != last_guest_station_);
          last_guest_station_ = sel.station;
          std::snprintf(last_guest_track_key_, sizeof(last_guest_track_key_), "%s", sel.track_key);
          last_guest_track_index_ = sel.track_index;
          int32_t rc = 0;
          if (api_.radio_select_track &&
              (sel.is_off != 0u || sel.track_key[0] != '\0' || sel.track_index >= 0)) {
            // Audio ABI v9: lock deterministic station + track key/index + verified TU2 position_ms.
            rc = api_.radio_select_track(ctx_, sel.station,
                                         sel.track_key[0] != '\0' ? sel.track_key : nullptr,
                                         sel.track_index, sel.position_ms, user_change ? 1u : 0u);
            if (rc < 0 && st_changed && api_.radio_select) {
              api_.radio_select(ctx_, sel.station, user_change ? 1u : 0u);
            }
          } else if (st_changed && api_.radio_select) {
            api_.radio_select(ctx_, sel.station, user_change ? 1u : 0u);
          } else if (st_changed && api_.set_radio_off) {
            // Verified TU2 RadioSystem: stations 4..8 are active 3D PA feeds, NEVER silent.
            api_.set_radio_off(ctx_, sel.is_off);
          }
          diagnostics::RecordEvent("audio.forzatech_radio_sync",
                                   {{"station", std::to_string(sel.station)},
                                    {"track_key", sel.track_key},
                                    {"track_index", std::to_string(sel.track_index)},
                                    {"position_ms", std::to_string(sel.position_ms)},
                                    {"track_src", have_track ? track_snap.track_src : ""},
                                    {"off_index", std::to_string(eff_off)},
                                    {"is_off", sel.is_off ? "1" : "0"},
                                    {"is_3d_pa", sel.is_3d_pa ? "1" : "0"},
                                    {"rc", std::to_string(rc)}});
        }
      } else if (api_.radio_press && mount_.input_system && in.pure_driving && !in.is_paused) {
        rex::input::X_INPUT_STATE st{};
        if (mount_.input_system->GetState(0u, &st) == 0u) {
          const uint16_t btns = static_cast<uint16_t>(st.gamepad.buttons);
          const uint16_t rising = static_cast<uint16_t>(btns & ~prev_buttons_);
          prev_buttons_ = btns;
          if (rising & rex::input::X_INPUT_GAMEPAD_DPAD_RIGHT) {
            api_.radio_press(ctx_, +1);
          } else if (rising & rex::input::X_INPUT_GAMEPAD_DPAD_LEFT) {
            api_.radio_press(ctx_, -1);
          }
        }
      }
    }
  }

  void SyncAudioWorldLocked(uint32_t track_id, const float pos[3]) {
    if (!ctx_ || !api_.set_world) return;
    const std::string_view world = ResolveFh2AudioWorldName(track_id);
    if (world.empty() || world == last_world_name_) return;
    const std::string world_s(world);
    if (api_.set_world(ctx_, world_s.c_str(), "Ribbon_00", pos) == 0) {
      last_world_name_ = world_s;
      diagnostics::RecordEvent("audio.forzatech_world_sync",
                               {{"world", world_s}, {"track_id", std::to_string(track_id)}});
    }
  }

  void PushAuthMixLocked(const DrivingAudioInput& in) {
    if (!ctx_ || !api_.sync_auth_mix) return;
    const uint32_t car_dsp_mode =
        in.is_rewinding ? 1u : ((in.pre_event && in.in_race) ? 2u : (in.is_cockpit ? 3u : 0u));
    ShiftAudioAuthMixDesc desc{};
    if (!BuildFh2AuthMixDesc(in.auth_category_gains, in.dyn_snapshots, car_dsp_mode, desc)) {
      return;
    }
    api_.sync_auth_mix(ctx_, &desc);
    if (REXCVAR_GET(lavender_audio_audit)) {
      for (int g = 0; g < 10; ++g) {
        if (in.dyn_snapshots[g] != last_audit_snaps_[g]) {
          last_audit_snaps_[g] = in.dyn_snapshots[g];
          diagnostics::RecordEvent("audio.dynamics_snapshot",
                                   {{"group", std::to_string(g)},
                                    {"snapshot_id", std::to_string(in.dyn_snapshots[g])}});
        }
      }
    }
  }

  void JoinThreads() {
    if (init_thread_.joinable()) init_thread_.join();
    if (swap_thread_.joinable()) swap_thread_.join();
  }

  void DrainAuthoritativeGuestCollisions(const DrivingAudioInput& in) {
    lavender_shift::guest_native::GuestCollisionEvent evs[16]{};
    const size_t n = lavender_shift::guest_native::DrainGuestCollisionEvents(evs, 16u);
    if (n == 0u || in.is_paused) return;
    for (size_t i = 0u; i < n; ++i) {
      const auto& ev = evs[i];
      RecordStemEvent(ev.from_slot16 ? "sfx:guest_collision_slot16"
                                     : (ev.is_car_on_car ? "sfx:guest_collision_car"
                                                         : "sfx:guest_collision_world"));
      if (api_.trigger_collision && ctx_) {
        api_.trigger_collision(ctx_, ev.rel_speed_mps, ev.pos, ev.is_car_on_car, ev.is_break,
                               in.wheels[0].surface_index, nullptr);
      }
      const double pos_d[3] = {double(ev.pos[0]), double(ev.pos[1]), double(ev.pos[2])};
      const float nrm[3] = {0.0f, 1.0f, 0.0f};
      lavender_shift::native_renderer::forzatech_bridge::TriggerCollisionVfx(
          pos_d, nrm, in.velocity, ev.rel_speed_mps,
          ev.is_car_on_car != 0u || ev.rel_speed_mps >= 4.5f, ev.rel_speed_mps >= 11.0f);
      collision_cooldown_s_ = std::max(collision_cooldown_s_, 0.10f);
    }
  }

  void DetectPhysicsImpulses(const DrivingAudioInput& in) {
    const float dt = std::clamp(in.dt_sec, 0.001f, 0.1f);
    if (collision_cooldown_s_ > 0.0f) {
      collision_cooldown_s_ = std::max(0.0f, collision_cooldown_s_ - dt);
    }
    if (in.is_paused) {
      have_prev_vel_ = false;
      return;
    }
    int grounded_wheels = 0;
    for (int w = 0; w < 4; ++w) {
      if (in.wheels[w].contact != 0u) ++grounded_wheels;
    }
    if (grounded_wheels == 0) {
      airborne_s_ += dt;
    } else {
      if (airborne_s_ >= 0.25f && api_.trigger_landing && ctx_) {
        const float impact_vy = std::max(2.0f, std::fabs(in.velocity[1]));
        api_.trigger_landing(ctx_, impact_vy, airborne_s_, in.position,
                             in.wheels[0].surface_group <= 3u ? in.wheels[0].surface_group : 0u);
      }
      airborne_s_ = 0.0f;
    }
    // Single Authority Rule: once TU2 CCollisionAudio (slots 9 & 16) hooks have observed live
    // guest collision calls, retire heuristic velocity-delta collision guessing completely.
    const bool guest_coll_auth = lavender_shift::guest_native::IsGuestCollisionAudioHookActive();
    if (!guest_coll_auth && have_prev_vel_ && collision_cooldown_s_ <= 0.0f &&
        api_.trigger_collision && ctx_) {
      const float dvx = in.velocity[0] - prev_vel_[0];
      const float dvy = in.velocity[1] - prev_vel_[1];
      const float dvz = in.velocity[2] - prev_vel_[2];
      const float dv = std::sqrt(dvx * dvx + dvy * dvy + dvz * dvz);
      const float decel = dv / std::max(dt, 0.004f);
      if (decel >= 32.0f && dv >= 1.2f && dv < 90.0f) {
        bool near_car = false;
        for (const auto& oc : in.other_cars) {
          const float dx = oc.position[0] - in.position[0];
          const float dy = oc.position[1] - in.position[1];
          const float dz = oc.position[2] - in.position[2];
          if (dx * dx + dy * dy + dz * dz < 25.0f) {
            near_car = true;
            break;
          }
        }
        api_.trigger_collision(ctx_, dv, in.position, near_car ? 1u : 0u, 0u,
                               in.wheels[0].surface_index, nullptr);
        const double pos_d[3] = {double(in.position[0]), double(in.position[1]) + 0.6,
                                 double(in.position[2])};
        const float inv_dv = 1.0f / std::max(dv, 1e-3f);
        const float nrm[3] = {dvx * inv_dv, std::max(0.25f, dvy * inv_dv), dvz * inv_dv};
        lavender_shift::native_renderer::forzatech_bridge::TriggerCollisionVfx(
            pos_d, nrm, in.velocity, dv, near_car || dv >= 4.5f, dv >= 11.0f);
        collision_cooldown_s_ = 0.14f;
      }
    }
    prev_vel_[0] = in.velocity[0];
    prev_vel_[1] = in.velocity[1];
    prev_vel_[2] = in.velocity[2];
    have_prev_vel_ = true;
  }

  std::mutex mutex_;
  MountConfig mount_{};
  bool installed_ = false;
  AudioApi api_{};
  ShiftAudioContext* ctx_ = nullptr;
  std::thread init_thread_;
  std::thread swap_thread_;
  std::atomic<bool> init_started_{false};
  std::atomic<bool> swap_busy_{false};
  std::atomic<bool> shutting_down_{false};
  std::atomic<bool> session_recording_enabled_{false};
  std::string last_car_media_;
  std::string last_world_name_;
  uint32_t last_snap_ = UINT32_MAX;
  int32_t last_race_mode_ = -1;
  int32_t last_homespace_mode_ = -1;
  uint32_t last_xb1_quality_ = UINT32_MAX;
  int32_t last_audit_snaps_[10]{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
  float duck_gain_ = 1.0f;
  float last_applied_duck_ = 1.0f;
  bool have_prev_vel_ = false;
  float prev_vel_[3]{};
  float airborne_s_ = 0.0f;
  float collision_cooldown_s_ = 0.0f;
  uint32_t stable_frames_ = 0u;
  uint16_t prev_buttons_ = 0u;
  int32_t last_guest_station_ = -2;
  char last_guest_track_key_[96]{};
  int32_t last_guest_track_index_ = -2;
  bool mix_synced_ = false;
  int32_t last_mix_[6]{};
  bool last_custom_music_ = false;
  std::vector<ShiftAudioOtherCar> other_scratch_;
  std::mutex stem_mutex_;
  std::ofstream stem_ofs_;
  bool stem_log_opened_once_ = false;
  bool stem_log_flushed_ = false;
  bool stem_armed_started_ = false;
  std::chrono::steady_clock::time_point stem_armed_t0_{};
  uint64_t stem_frame_seq_ = 0u;
  std::vector<std::string> pending_stem_events_;
};

AudioBridgeState& State() {
  static AudioBridgeState s;
  return s;
}

#endif  // LAVENDER_SHIFT_HAS_FORZATECH_AUDIO

}  // namespace

void Install(const MountConfig& mount) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().Install(mount);
  rex::ui::RegisterDebugOverlaySection("shift_audio", [] { State().DrawDebugOverlaySection(); });
#else
  (void)mount;
#endif
}

void Uninstall() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  rex::ui::UnregisterDebugOverlaySection("shift_audio");
  State().Uninstall();
#endif
}

void UpdateFromGuestScene(const DrivingAudioInput& input) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().UpdateFromGuestScene(input);
#else
  (void)input;
#endif
}

void NotifyNotDriving() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().NotifyNotDriving();
#endif
}

void TriggerUiCue(uint32_t cue) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().TriggerUiCue(cue);
#else
  (void)cue;
#endif
}

void PlayUiEvent(const char* play_name, const char* scene, float gain) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().PlayUiEvent(play_name, scene, gain);
#else
  (void)play_name;
  (void)scene;
  (void)gain;
#endif
}

void TriggerVo(const char* trigger_id, bool interrupt, int32_t variant) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().TriggerVo(trigger_id, interrupt, variant);
#else
  (void)trigger_id;
  (void)interrupt;
  (void)variant;
#endif
}

void TriggerCollision(float rel_speed_mps, const float pos[3], bool is_car_on_car, bool is_break,
                      int16_t surface_type_index, const char* prop_stem) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().TriggerCollision(rel_speed_mps, pos, is_car_on_car, is_break, surface_type_index,
                           prop_stem);
#else
  (void)rel_speed_mps;
  (void)pos;
  (void)is_car_on_car;
  (void)is_break;
  (void)surface_type_index;
  (void)prop_stem;
#endif
}

void TriggerLanding(float impact_speed_mps, float air_time_s, const float pos[3],
                    uint8_t surface_hint) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().TriggerLanding(impact_speed_mps, air_time_s, pos, surface_hint);
#else
  (void)impact_speed_mps;
  (void)air_time_s;
  (void)pos;
  (void)surface_hint;
#endif
}

void TriggerFreeroamStinger(uint32_t kind) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().TriggerFreeroamStinger(kind);
#else
  (void)kind;
#endif
}

void PushShowcase(const ShowcaseAudioInput& showcase) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().PushShowcase(showcase);
#else
  (void)showcase;
#endif
}

void TriggerFirework(float dist_m, float pan_lr, float gain) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().TriggerFirework(dist_m, pan_lr, gain);
#else
  (void)dist_m;
  (void)pan_lr;
  (void)gain;
#endif
}

bool GetRadioHudSnapshot(RadioHudSnapshot& out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  return State().GetRadioHudSnapshot(out);
#else
  out = {};
  return false;
#endif
}

void GetAudioDebugUiSnapshot(AudioDebugUiSnapshot& out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().GetDebugUiSnapshot(out);
#else
  out = {};
#endif
}

void PressRadioFromUi(int dir) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().PressRadioFromUi(dir);
#else
  (void)dir;
#endif
}

bool IsReady() { return g_ready.load(std::memory_order_acquire); }
bool IsActive() { return g_active.load(std::memory_order_acquire); }

uint32_t GetAudioAbiVersion() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  return SHIFT_FORZATECH_AUDIO_ABI_VERSION;
#else
  return 0u;
#endif
}

void FlushAudioStemLog() {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().FlushStemLog();
#endif
}

void SetSessionRecording(bool enabled) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().SetSessionRecording(enabled);
#else
  (void)enabled;
#endif
}

uint32_t CopyRecentNativePcm(float* out_interleaved_lr, uint32_t max_frames,
                             uint32_t* out_sample_rate) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  return State().CopyRecentNativePcm(out_interleaved_lr, max_frames, out_sample_rate);
#else
  if (out_sample_rate) *out_sample_rate = 48000u;
  (void)out_interleaved_lr;
  (void)max_frames;
  return 0u;
#endif
}

uint32_t DrainMissingAudioEvents(AudioMissingEventRecord* out_events, uint32_t max_events) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  return State().DrainMissingAudioEvents(out_events, max_events);
#else
  (void)out_events;
  (void)max_events;
  return 0u;
#endif
}

void GetAudioSessionState(AudioSessionState& out) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO) && LAVENDER_SHIFT_HAS_FORZATECH_AUDIO
  State().GetSessionState(out);
#else
  out = {};
#endif
}

}  // namespace lavender_shift::native_audio::forzatech_audio_bridge
