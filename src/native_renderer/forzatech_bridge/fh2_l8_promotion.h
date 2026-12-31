#pragma once

#include <cstdint>
#include <cstring>
#include <string_view>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Wave 5A Slice L8 desktop/Android promotion defaults and invariants.
struct Fh2PromotionDefaults {
  static constexpr std::string_view kDefaultRenderer = "native";
  static constexpr uint32_t kDefaultBypassStage = 4u;
  static constexpr std::string_view kReadbackEnclosingSizes = "2048x2048,1024x1024";
  static constexpr uint64_t kGfxDebounceNs = 300'000'000ull;             // 300 ms
  static constexpr uint64_t kLivePreviewGfxDebounceNs = 100'000'000ull;  // 100 ms
  static constexpr uint32_t kAndroidHighTargetWidth = 1920u;
  static constexpr uint32_t kAndroidHighTargetHeight = 1080u;
  static constexpr std::string_view kAndroidHighUpscaler = "bilinear";
  static constexpr uint32_t kAndroidHighRenderScalePct = 100u;
  static constexpr uint32_t kAndroidHighMsaa = 2u;
  static constexpr uint32_t kAndroidHighQuality = 2u;
  static constexpr uint32_t kAndroidHighAnisotropy = 8u;
  static constexpr uint32_t kAndroidTargetFps = 60u;
};

// Coalesces rapid graphics preset/knob changes from F6 menu navigation into a single
// shift_render_set_graphics call once the settings stay stable for kDebounceNs (300 ms).
template <typename DescT, uint64_t kDebounceNs = Fh2PromotionDefaults::kGfxDebounceNs>
class GfxPresetDebouncer {
 public:
  void SeedApplied(const DescT& applied) {
    applied_ = applied;
    has_applied_ = true;
    has_pending_ = false;
    pending_changed_ns_ = 0u;
  }

  // Evaluate whether `candidate` should be applied at `now_ns`.
  // Returns true on the first apply (!has_applied_) or once a differing `candidate`
  // has remained unchanged for at least `debounce_ns` (defaults to `kDebounceNs`).
  bool ShouldApply(const DescT& candidate, uint64_t now_ns,
                   uint64_t debounce_ns = kDebounceNs) {
    if (!has_applied_) {
      has_pending_ = false;
      return true;
    }
    if (std::memcmp(&candidate, &applied_, sizeof(DescT)) == 0) {
      has_pending_ = false;
      return false;
    }
    if (!has_pending_ || std::memcmp(&candidate, &pending_, sizeof(DescT)) != 0) {
      pending_ = candidate;
      has_pending_ = true;
      pending_changed_ns_ = now_ns;
      return false;
    }
    if (now_ns >= pending_changed_ns_ && (now_ns - pending_changed_ns_) >= debounce_ns) {
      has_pending_ = false;
      return true;
    }
    return false;
  }

  void MarkApplied(const DescT& applied) {
    applied_ = applied;
    has_applied_ = true;
    has_pending_ = false;
  }

  bool HasApplied() const { return has_applied_; }
  bool HasPending() const { return has_pending_; }
  const DescT& Applied() const { return applied_; }

 private:
  DescT applied_{};
  DescT pending_{};
  bool has_applied_ = false;
  bool has_pending_ = false;
  uint64_t pending_changed_ns_ = 0u;
};

}  // namespace lavender_shift::native_renderer::forzatech_bridge
