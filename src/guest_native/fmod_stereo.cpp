// FMOD mixes in stereo instead of 5.1 (ported from Pinyon Shift's
// src/guest_native/fmod_stereo.cpp).
//
// The title keeps FMOD Ex's default speaker mode, 5.1, so the mixer and its
// effects (ParamEQ, echo, the high/low-pass unit) run six channels, and the
// host then folds them to stereo on stereo devices. FMOD's public speaker-mode
// setter (FH2 TU2 sub_83070450) is never called; it is allowed only before
// init. This replaces the title's System::init wrapper (FH2 TU2 sub_83070650):
// when lavender_fmod_stereo is on (or auto-detected on <=2 channel output), it
// first calls the setter with stereo (FMOD_SPEAKERMODE_STEREO, 2) on the same
// system handle, then runs the original init, which builds the output voices
// with two channels. The host's fold then passes the two channels through.

#include <atomic>
#include <cstdint>
#include <string>

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_init.h>

#include <rex/audio/downmix.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

#include "diagnostics.h"
#include "guest_native/guest_native.h"

// On by default on Android and Linux (the Steam Deck); on Windows and macOS,
// auto-detection below enables stereo whenever the default playback device has
// <= 2 channels so stereo headphones/speakers skip 5.1 DSP work.
REXCVAR_DEFINE_BOOL(lavender_fmod_stereo, REX_PLATFORM_LINUX, "Lavender Shift",
                    "Force the game's audio to mix in stereo instead of 5.1 (FMOD's speaker "
                    "mode, set before it starts). Saves mixer CPU on stereo devices; a 5.1 "
                    "speaker setup loses its surround channels")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(lavender_fmod_stereo_auto, true, "Lavender Shift",
                    "Automatically mix FMOD in stereo when the host audio output device has "
                    "at most 2 channels, keeping 5.1 on surround setups")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

extern "C" REX_FUNC(__imp__sub_83070450);

namespace lavender_shift::guest_native {
namespace {

constexpr uint32_t kSpeakerModeStereo = 2;

bool Never() { return false; }
bool Decline(PPCContext&, uint8_t*) { return false; }

// Check-only contract for System::setSpeakerMode (0x83070450, 68B) so its
// guest code hash is verified before InitInStereo invokes it.
Replacement set_speaker_mode_check = {
    .name = "fmod.set_speaker_mode",
    .guest_address = 0x83070450u,
    .guest_code_size = 68,
    .guest_code_fnv1a = 0x7FC8437930FC7C2Dull,
    .returns = kReturnR3,
    .enabled = Never,
    .native = Decline,
    .written = nullptr,
};
Declared set_speaker_mode_declared{set_speaker_mode_check};

bool SetSpeakerModeMatches(uint8_t* base) {
  int state = set_speaker_mode_check.code_state.load(std::memory_order_acquire);
  if (state != 0) return state > 0;
  const bool ok = HashGuestCode(base + set_speaker_mode_check.guest_address,
                                set_speaker_mode_check.guest_code_size) ==
                  set_speaker_mode_check.guest_code_fnv1a;
  set_speaker_mode_check.code_state.store(ok ? 1 : -1, std::memory_order_release);
  return ok;
}

bool InitInStereo(PPCContext& ctx, uint8_t* base) {
  if (!SetSpeakerModeMatches(base)) return false;
  // The init arguments (handle, max channels, flags, extra driver data) and
  // the link register, kept across the setter call.
  const uint64_t r3 = ctx.r3.u64;
  const uint64_t r4 = ctx.r4.u64;
  const uint64_t r5 = ctx.r5.u64;
  const uint64_t r6 = ctx.r6.u64;
  const uint64_t lr = ctx.lr;
  ctx.r4.u64 = kSpeakerModeStereo;
  __imp__sub_83070450(ctx, base);
  const uint32_t result = ctx.r3.u32;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.lr = lr;
  diagnostics::RecordEvent("audio.fmod_speaker_mode",
                           {{"mode", "stereo"}, {"result", std::to_string(result)}});
  if (result == 0) {
    // FMOD's output is two channels now: pass them through at unity.
    rex::audio::StereoFold fold = rex::audio::GetStereoFold();
    fold.scale = 1.0f;
    rex::audio::SetStereoFold(fold);
  }
  // Decline, so the original init runs with the arguments restored.
  return false;
}

bool HostOutputIsStereo() {
  const bool was_init = (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0;
  if (!was_init && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    return false;
  }
  SDL_AudioSpec spec{};
  const bool ok =
      SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr) &&
      spec.channels > 0;
  return ok && spec.channels <= 2;
}

bool StereoEnabled() {
  if (REXCVAR_GET(lavender_fmod_stereo)) return true;
  if (!REXCVAR_GET(lavender_fmod_stereo_auto)) return false;
  static const bool auto_stereo = HostOutputIsStereo();
  return auto_stereo;
}

Replacement fmod_init_replacement = {
    .name = "fmod.init_stereo",
    .guest_address = 0x83070650u,
    .guest_code_size = 68,
    .guest_code_fnv1a = 0xC354C63A2D0B96DEull,
    .returns = kReturnR3,
    .enabled = StereoEnabled,
    .native = InitInStereo,
    .written = nullptr,
};

}  // namespace
}  // namespace lavender_shift::guest_native

LAVENDER_GUEST_NATIVE(83070650, ::lavender_shift::guest_native::fmod_init_replacement)
