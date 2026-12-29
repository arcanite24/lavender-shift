#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace lavender_shift::diagnostics {

// Lock-free single-producer / concurrent-reader stereo float32 ringbuffer
// (e.g. 480,000 frames @ 48 kHz = 10 seconds) for zero-block audio-thread taps.
class StereoFloatRingBuffer {
 public:
  explicit StereoFloatRingBuffer(uint32_t capacity_frames = 480000u)
      : capacity_frames_(std::max<uint32_t>(capacity_frames, 1u)),
        samples_(size_t(std::max<uint32_t>(capacity_frames, 1u)) * 2u, 0.0f) {}

  uint32_t capacity_frames() const noexcept { return capacity_frames_; }
  uint64_t total_written_frames() const noexcept {
    return write_frames_.load(std::memory_order_acquire);
  }

  void Reset() noexcept { write_frames_.store(0u, std::memory_order_release); }

  // Producer (audio thread): never blocks, never allocates.
  void PushInterleaved(const float* lr, uint32_t frames) noexcept {
    if (!lr || frames == 0u) return;
    if (frames >= capacity_frames_) {
      lr += size_t(frames - capacity_frames_) * 2u;
      frames = capacity_frames_;
    }
    const uint64_t w = write_frames_.load(std::memory_order_relaxed);
    const uint32_t pos = static_cast<uint32_t>(w % capacity_frames_);
    const uint32_t first = std::min(frames, capacity_frames_ - pos);
    const uint32_t second = frames - first;
    std::memcpy(samples_.data() + size_t(pos) * 2u, lr, size_t(first) * 2u * sizeof(float));
    if (second > 0u) {
      std::memcpy(samples_.data(), lr + size_t(first) * 2u, size_t(second) * 2u * sizeof(float));
    }
    write_frames_.store(w + frames, std::memory_order_release);
  }

  // Consumer (capture/worker thread): copies the most recent up to max_frames
  // chronologically (oldest -> newest) into out_lr. Retries once if overlapped.
  uint32_t CopyRecent(float* out_lr, uint32_t max_frames) const noexcept {
    if (!out_lr || max_frames == 0u) return 0u;
    for (int attempt = 0; attempt < 2; ++attempt) {
      const uint64_t w0 = write_frames_.load(std::memory_order_acquire);
      const uint32_t avail = static_cast<uint32_t>(std::min<uint64_t>(w0, capacity_frames_));
      const uint32_t count = std::min(max_frames, avail);
      if (count == 0u) return 0u;
      const uint64_t start = w0 - count;
      const uint32_t pos = static_cast<uint32_t>(start % capacity_frames_);
      const uint32_t first = std::min(count, capacity_frames_ - pos);
      const uint32_t second = count - first;
      std::memcpy(out_lr, samples_.data() + size_t(pos) * 2u, size_t(first) * 2u * sizeof(float));
      if (second > 0u) {
        std::memcpy(out_lr + size_t(first) * 2u, samples_.data(),
                    size_t(second) * 2u * sizeof(float));
      }
      const uint64_t w1 = write_frames_.load(std::memory_order_acquire);
      if (w1 - start <= capacity_frames_) return count;
    }
    // Producer lapped twice during copy; return whatever was captured.
    const uint64_t w = write_frames_.load(std::memory_order_acquire);
    return static_cast<uint32_t>(std::min<uint64_t>(max_frames, std::min<uint64_t>(w, capacity_frames_)));
  }

 private:
  uint32_t capacity_frames_ = 1u;
  std::vector<float> samples_;
  std::atomic<uint64_t> write_frames_{0u};
};

// Writes standard 16-bit PCM stereo RIFF/WAVE readable by diff-audio.py & DAWs.
inline bool WritePcm16StereoWav(const std::filesystem::path& path, const float* interleaved_lr,
                                uint32_t frames, uint32_t sample_rate = 48000u) {
  if (!interleaved_lr || frames == 0u || sample_rate == 0u) return false;
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) return false;

  const uint16_t channels = 2u;
  const uint16_t bits_per_sample = 16u;
  const uint16_t audio_fmt = 1u;  // PCM
  const uint32_t fmt_size = 16u;
  const uint16_t block_align = channels * (bits_per_sample / 8u);
  const uint32_t byte_rate = sample_rate * block_align;
  const uint64_t data_bytes64 = uint64_t(frames) * block_align;
  if (data_bytes64 > 0xFFFFF000ull) return false;
  const uint32_t data_bytes = static_cast<uint32_t>(data_bytes64);
  const uint32_t riff_size = 36u + data_bytes;

  uint8_t hdr[44]{};
  std::memcpy(hdr + 0, "RIFF", 4);
  std::memcpy(hdr + 4, &riff_size, 4);
  std::memcpy(hdr + 8, "WAVEfmt ", 8);
  std::memcpy(hdr + 16, &fmt_size, 4);
  std::memcpy(hdr + 20, &audio_fmt, 2);
  std::memcpy(hdr + 22, &channels, 2);
  std::memcpy(hdr + 24, &sample_rate, 4);
  std::memcpy(hdr + 28, &byte_rate, 4);
  std::memcpy(hdr + 32, &block_align, 2);
  std::memcpy(hdr + 34, &bits_per_sample, 2);
  std::memcpy(hdr + 36, "data", 4);
  std::memcpy(hdr + 40, &data_bytes, 4);
  ofs.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));

  std::vector<int16_t> chunk(1024u * 2u);
  uint32_t offset = 0u;
  while (offset < frames) {
    const uint32_t batch = std::min<uint32_t>(1024u, frames - offset);
    for (uint32_t i = 0u; i < batch * 2u; ++i) {
      float v = interleaved_lr[size_t(offset) * 2u + i];
      if (!std::isfinite(v)) v = 0.0f;
      v = std::clamp(v, -1.0f, 1.0f);
      chunk[i] = static_cast<int16_t>(std::lrint(v * 32767.0f));
    }
    ofs.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(batch * 2u * 2u));
    offset += batch;
  }
  ofs.flush();
  return bool(ofs);
}

}  // namespace lavender_shift::diagnostics
