// Thread-safe registry mapping guest CTexture* / D3D texture handles to
// clean-room ShiftUi4TextureRef tokens (zero silent fallbacks).
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "native_renderer/ui4_bridge/ui4_command_stream_abi.h"

namespace lavender_shift::native_renderer::ui4_bridge {

// Classifies verified FH2 TU2 UI4 render-target paths into ABI texture kinds.
// Car DigitalGaugeTexture (512x288) maps to SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE;
// DigitalGaugeTextureUI (1024x576) stays SHIFT_UI4_TEX_RTT_PRESENTATION.
ShiftUi4TextureKind ClassifyFh2Ui4RttKind(std::string_view path, uint16_t width = 0u,
                                          uint16_t height = 0u) noexcept;

struct RegisteredUi4Texture {
  uint64_t guest_key = 0;
  ShiftUi4TextureKind kind = SHIFT_UI4_TEX_NONE;
  bool is_srgb = false;
  uint16_t width = 0;
  uint16_t height = 0;
  std::string vfs_path;
};

class Ui4TextureRegistry {
 public:
  void RegisterXds(uint64_t guest_key, std::string vfs_path, bool is_srgb,
                   uint16_t width = 0, uint16_t height = 0);
  void RegisterRtt(uint64_t guest_key, ShiftUi4TextureKind kind, std::string debug_label,
                   bool is_srgb, uint16_t width, uint16_t height);
  void Unregister(uint64_t guest_key);
  void Clear();

  // Resolves a guest CTexture* / IDirect3DBaseTexture9* handle.
  // Returns false and increments unresolved_count() when guest_key != 0 is unknown
  // (zero silent fallback).
  bool Resolve(uint64_t guest_key, RegisteredUi4Texture& out) const;

  uint64_t unresolved_count() const noexcept {
    return unresolved_lookups_.load(std::memory_order_relaxed);
  }
  void ResetDiagnostics() noexcept {
    unresolved_lookups_.store(0, std::memory_order_relaxed);
  }
  size_t size() const;

 private:
  mutable std::mutex mutex_;
  std::unordered_map<uint64_t, RegisteredUi4Texture> entries_;
  mutable std::atomic<uint64_t> unresolved_lookups_{0};
};

}  // namespace lavender_shift::native_renderer::ui4_bridge
