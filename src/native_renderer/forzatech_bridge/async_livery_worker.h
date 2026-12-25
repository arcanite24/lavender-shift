#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lavender_shift::native_renderer::forzatech_bridge {

// Lock-free-to-swap background worker for CPU Xenos 2D untiling + endian swapping of baked car
// liveries. Keeps OnPrepareSwap / bridge mutex completely free of multi-hundred-millisecond
// livery extraction stalls while guaranteeing zero stale uploads across world/track or car swaps.
template <typename DescT, typename KeyT>
class AsyncLiveryWorker {
 public:
  struct CompletedJob {
    uint64_t stable_id = 0u;
    DescT desc{};
    KeyT key{};
    uint64_t generation = 0u;
    uint64_t car_generation = 0u;
    uint32_t format = 0u;
    bool is_rgba_fallback = false;
    std::vector<uint8_t> payload;
  };

  using ExtractFn =
      std::function<bool(const DescT& desc, std::vector<uint8_t>& out_payload, uint32_t& out_format,
                         bool& out_is_rgba_fallback)>;

  AsyncLiveryWorker() = default;
  ~AsyncLiveryWorker() { Stop(); }

  AsyncLiveryWorker(const AsyncLiveryWorker&) = delete;
  AsyncLiveryWorker& operator=(const AsyncLiveryWorker&) = delete;

  void Start(ExtractFn extract_fn) {
    std::lock_guard<std::mutex> lock(mu_);
    if (running_) return;
    extract_fn_ = std::move(extract_fn);
    stop_ = false;
    running_ = true;
    worker_ = std::thread([this]() { WorkerLoop(); });
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!running_ && !worker_.joinable()) return;
      stop_ = true;
      ++generation_;
      pending_.clear();
      completed_.clear();
      active_keys_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
    std::lock_guard<std::mutex> lock(mu_);
    running_ = false;
    extract_fn_ = nullptr;
  }

  bool IsRunning() const {
    std::lock_guard<std::mutex> lock(mu_);
    return running_;
  }

  // Non-blocking enqueue. Deduplicates identical (stable_id, key) requests already queued,
  // in-flight, or awaiting consumption in completed_. Replaces older pending jobs for the same
  // stable_id when the livery key changes (e.g. paintshop rebake).
  bool Enqueue(uint64_t stable_id, const DescT& desc, const KeyT& key) {
    if (stable_id == 0u) return false;
    std::lock_guard<std::mutex> lock(mu_);
    if (!running_ || stop_) return false;
    if (const auto it = active_keys_.find(stable_id); it != active_keys_.end() && it->second == key) {
      return false;
    }
    const uint64_t car_gen = ++car_generations_[stable_id];
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (it->stable_id == stable_id) {
        it = pending_.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = completed_.begin(); it != completed_.end();) {
      if (it->stable_id == stable_id) {
        it = completed_.erase(it);
      } else {
        ++it;
      }
    }
    PendingJob job{};
    job.stable_id = stable_id;
    job.desc = desc;
    job.key = key;
    job.generation = generation_;
    job.car_generation = car_gen;
    pending_.push_back(std::move(job));
    active_keys_[stable_id] = key;
    cv_.notify_one();
    return true;
  }

  // Non-blocking cancellation of all pending, in-flight, and completed jobs (world/track swap).
  void CancelAll() {
    std::lock_guard<std::mutex> lock(mu_);
    ++generation_;
    pending_.clear();
    completed_.clear();
    active_keys_.clear();
    car_generations_.clear();
  }

  // Non-blocking cancellation for a single car (car_id swap or livery clear).
  void CancelCar(uint64_t stable_id) {
    if (stable_id == 0u) return;
    std::lock_guard<std::mutex> lock(mu_);
    ++car_generations_[stable_id];
    active_keys_.erase(stable_id);
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (it->stable_id == stable_id) {
        it = pending_.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = completed_.begin(); it != completed_.end();) {
      if (it->stable_id == stable_id) {
        it = completed_.erase(it);
      } else {
        ++it;
      }
    }
  }

  // Non-blocking pop of one ready untiled payload matching the current world + car generation.
  bool TakeCompleted(CompletedJob& out) {
    std::lock_guard<std::mutex> lock(mu_);
    while (!completed_.empty()) {
      CompletedJob job = std::move(completed_.front());
      completed_.pop_front();
      if (job.generation != generation_) continue;
      const auto git = car_generations_.find(job.stable_id);
      if (git == car_generations_.end() || git->second != job.car_generation) continue;
      active_keys_.erase(job.stable_id);
      out = std::move(job);
      return true;
    }
    return false;
  }

  uint64_t Generation() const {
    std::lock_guard<std::mutex> lock(mu_);
    return generation_;
  }

  size_t PendingCount() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pending_.size();
  }

  size_t CompletedCount() const {
    std::lock_guard<std::mutex> lock(mu_);
    return completed_.size();
  }

 private:
  struct PendingJob {
    uint64_t stable_id = 0u;
    DescT desc{};
    KeyT key{};
    uint64_t generation = 0u;
    uint64_t car_generation = 0u;
  };

  void WorkerLoop() {
    for (;;) {
      PendingJob job{};
      ExtractFn fn;
      {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this]() { return stop_ || !pending_.empty(); });
        if (stop_) return;
        job = std::move(pending_.front());
        pending_.pop_front();
        fn = extract_fn_;
      }

      std::vector<uint8_t> payload;
      uint32_t fmt = 0u;
      bool is_rgba_fallback = false;
      const bool ok = fn && fn(job.desc, payload, fmt, is_rgba_fallback) && !payload.empty();

      std::lock_guard<std::mutex> lock(mu_);
      if (stop_) return;
      const auto git = car_generations_.find(job.stable_id);
      const bool still_valid =
          (job.generation == generation_) && (git != car_generations_.end()) &&
          (git->second == job.car_generation);
      if (!still_valid) {
        continue;
      }
      if (ok) {
        CompletedJob done{};
        done.stable_id = job.stable_id;
        done.desc = std::move(job.desc);
        done.key = std::move(job.key);
        done.generation = job.generation;
        done.car_generation = job.car_generation;
        done.format = fmt;
        done.is_rgba_fallback = is_rgba_fallback;
        done.payload = std::move(payload);
        completed_.push_back(std::move(done));
      } else {
        // Clear active key so a subsequent frame can retry once guest texture pages settle.
        if (const auto kit = active_keys_.find(job.stable_id);
            kit != active_keys_.end() && kit->second == job.key) {
          active_keys_.erase(kit);
        }
      }
    }
  }

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::thread worker_;
  ExtractFn extract_fn_;
  bool running_ = false;
  bool stop_ = false;
  uint64_t generation_ = 0u;
  std::deque<PendingJob> pending_;
  std::deque<CompletedJob> completed_;
  std::unordered_map<uint64_t, KeyT> active_keys_;
  std::unordered_map<uint64_t, uint64_t> car_generations_;
};

}  // namespace lavender_shift::native_renderer::forzatech_bridge
