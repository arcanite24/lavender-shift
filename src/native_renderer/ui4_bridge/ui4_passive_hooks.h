// Opt-in passive hook & guest-memory decoder bridge for Wave P2-5 FH2 TU2
// Anark UI4 command-stream capture. Strictly disabled by default
// (lavender_ui4_passive_capture=false) so runtime behavior is 100% unchanged.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "native_renderer/ui4_bridge/ui4_command_recorder.h"
#include "native_renderer/ui4_bridge/ui4_texture_registry.h"

namespace lavender_shift::native_renderer::ui4_bridge {

// Clean-room big-endian guest struct decoders matching Wave P2-5 verified FH2 TU2 layouts.
struct DecodedGuestLight9 {
  uint32_t light_type = 0;  // 1=POINT, 2=SPOT, 3=DIRECTIONAL
  float diffuse[4]{};
  float specular[4]{};
  float ambient[4]{};
  float pos[3]{};
  float dir[3]{};
  float falloff = 1.0f;
  float atten[3]{1.0f, 0.0f, 0.0f};
  float theta = 0.0f;
  float phi = 0.0f;
};

// Decodes a 64-byte big-endian row-major float4x4 matrix.
bool DecodeBigEndianMat44(const uint8_t* guest_bytes, size_t available_bytes,
                          float out_mat[16]) noexcept;

// Decodes a 104-byte big-endian D3DLIGHT9 struct.
bool DecodeBigEndianLight9(const uint8_t* guest_bytes, size_t available_bytes,
                           DecodedGuestLight9& out) noexcept;

// Decodes an FH2 TU2 188-byte big-endian TextRenderInfo struct (59-byte FBF
// drop-shadow / outline / bevel effect block at +136..+179, FH2-specific
// u8 clip_to_box at +180, and cached CR1Font* at +184), populating both UTF-8
// and UTF-16LE code units.
bool DecodeBigEndianTextRenderInfo(const uint8_t* guest_bytes, size_t available_bytes,
                                   const char* resolved_font_name,
                                   const uint16_t* resolved_utf16be_text,
                                   size_t utf16_code_units,
                                   RecordedTextDraw& out) noexcept;

// Decodes an FH2 TU2 268-byte big-endian DrawTextCompleteParams struct
// (verified from sub_82DDA5E0 / sub_82460158: +0 predication, +16..+79 world
// mat4, +80..+267 188-byte TextRenderInfo, +140/+144 box_w/box_h -> xy_offset).
bool DecodeBigEndianDrawTextCompleteParams(const uint8_t* params_bytes, size_t available_bytes,
                                           const char* resolved_font_name,
                                           const uint16_t* resolved_utf16be_text,
                                           size_t utf16_code_units,
                                           uint32_t& out_predication,
                                           float out_world[16],
                                           RecordedTextDraw& out_text) noexcept;

// Converts big-endian Xbox 360 UI4 32-byte POS3+NORM3+UV2 vertices (stride >= 32)
// into packed little-endian 32-byte vertices for ShiftUi4CmdDrawFfMesh.
bool DecodeBigEndianVbToLe(const uint8_t* src_be, size_t src_bytes, uint32_t stride,
                           uint32_t vertex_count, std::vector<uint8_t>& out_le) noexcept;

// Converts big-endian Xbox 360 UI4 u16 or u32 indices into little-endian bytes
// and reports the maximum vertex index referenced.
bool DecodeBigEndianIbToLe(const uint8_t* src_be, size_t src_bytes, uint32_t index_count,
                           bool index32, std::vector<uint8_t>& out_le,
                           uint32_t& out_max_idx) noexcept;

// Clean-room metadata decoded from a guest CTextureResource object (+40/+41 state,
// +76 kind, +84 path std::string, +120/+124 dimensions, +144 flags, +168 CTexture*).
struct DecodedGuestTextureResource {
  bool ready = false;
  uint32_t resource_mode = 0;  // 1=file(.xds/.xpr), 2=memory, 3=render_target
  uint16_t width = 0;
  uint16_t height = 0;
  bool is_srgb = false;
  uint32_t ctexture_ptr = 0;
  std::string path;
};

bool DecodeBigEndianTextureResource(const uint8_t* guest_bytes, size_t available_bytes,
                                    const char* resolved_heap_path,
                                    DecodedGuestTextureResource& out) noexcept;

class Ui4PassiveBridge {
 public:
  static Ui4PassiveBridge& Instance();

  bool IsCaptureEnabled() const noexcept;
  bool IsNativeElideEnabled() const noexcept;
  bool IsNativeElideActive() const noexcept;
  bool IsCaptureOrElideActive() const noexcept;
  bool ShouldElideGuestUi4Draw(bool native_executor_ready) const noexcept;
  void SetNativeExecutorReady(bool ready) noexcept {
    native_executor_ready_.store(ready, std::memory_order_release);
  }
  bool IsNativeExecutorReady() const noexcept {
    return native_executor_ready_.load(std::memory_order_acquire);
  }
  // Called by elidable Xenos UI4 draw hooks using cached native_executor_ready_.
  bool ShouldElideXenosUi4Draw() noexcept;
  // Formats/emits the exact H1 Ui4Elide log line parsed by verify-zero-xenos-lifecycle.py:
  //   "Ui4Elide (frame=<N>): elided=<E> submitted=<S>"
  std::string FormatUi4ElideLogLine(uint32_t frame_index) const;
  void MaybeLogElideStats(uint32_t frame_index) const noexcept;
  std::filesystem::path DumpDirectory() const;

  void SetUserDataRoot(const std::filesystem::path& root) {
    std::lock_guard<std::mutex> lock(path_mutex_);
    user_data_root_ = root;
  }
  std::filesystem::path UserDataRoot() const {
    std::lock_guard<std::mutex> lock(path_mutex_);
    return user_data_root_;
  }

  // Test-only override: -1 = follow lavender_ui4_native_elide cvar, 0 = force off, 1 = force on.
  void SetNativeElideOverrideForTest(int mode) noexcept {
    elide_test_override_.store(mode, std::memory_order_release);
  }
  void SetNativeElideOverrideForTests(int mode) noexcept {
    SetNativeElideOverrideForTest(mode);
  }
  void RecordGuestUi4DrawElided() noexcept {
    xenos_ui4_draws_elided_.fetch_add(1u, std::memory_order_relaxed);
  }
  void RecordGuestUi4DrawSubmitted() noexcept {
    xenos_ui4_draws_submitted_.fetch_add(1u, std::memory_order_relaxed);
  }
  void ResetElideCounters() noexcept {
    xenos_ui4_draws_elided_.store(0u, std::memory_order_relaxed);
    xenos_ui4_draws_submitted_.store(0u, std::memory_order_relaxed);
  }
  uint64_t xenos_ui4_draws_elided() const noexcept {
    return xenos_ui4_draws_elided_.load(std::memory_order_relaxed);
  }
  uint64_t xenos_ui4_draws_submitted() const noexcept {
    return xenos_ui4_draws_submitted_.load(std::memory_order_relaxed);
  }

  Ui4TextureRegistry& textures() noexcept { return textures_; }
  Ui4CommandRecorder& recorder() noexcept { return recorder_; }

  // Called once per frame boundary when passive capture is enabled; writes
  // frame_XXXX/xenos_ui4_stream.json + ui4_stream.bin and appends ui4_frames.jsonl.
  bool FlushFrameDump(uint32_t frame_index, uint8_t projection_mode = 0);

 private:
  Ui4PassiveBridge();
  Ui4TextureRegistry textures_;
  Ui4CommandRecorder recorder_;
  std::atomic<bool> native_executor_ready_{false};
  std::atomic<int> elide_test_override_{-1};
  std::atomic<uint64_t> xenos_ui4_draws_elided_{0u};
  std::atomic<uint64_t> xenos_ui4_draws_submitted_{0u};
  mutable std::mutex path_mutex_;
  std::filesystem::path user_data_root_;
};

}  // namespace lavender_shift::native_renderer::ui4_bridge
