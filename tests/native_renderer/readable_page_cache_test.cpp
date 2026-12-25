#include "native_renderer/forzatech_bridge/readable_page_cache.h"
#include "native_renderer/resource_cache_budget.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <set>

using lavender_shift::native_renderer::IsIdleFor;
using lavender_shift::native_renderer::NativeResourceCacheBudget;
using lavender_shift::native_renderer::forzatech_bridge::ReadablePageCache;
using lavender_shift::native_renderer::forzatech_bridge::ScopedReadablePageCache;

namespace {

struct MockMemory {
  std::set<uint32_t> mapped_pages;
  uint64_t query_calls = 0;
  uint32_t last_low = 0;
  uint32_t last_high = 0;

  bool Query(uint32_t low, uint32_t high) {
    ++query_calls;
    last_low = low;
    last_high = high;
    const uint32_t p0 = low >> 12;
    const uint32_t p1 = high >> 12;
    for (uint32_t p = p0;; ++p) {
      if (mapped_pages.find(p) == mapped_pages.end()) return false;
      if (p == p1) break;
    }
    return true;
  }
};

void TestSamePageCaching() {
  MockMemory mem;
  mem.mapped_pages.insert(0x82000u);
  ReadablePageCache cache;
  {
    ScopedReadablePageCache scope(cache);
    auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };
    for (uint32_t off = 0; off < 4096; off += 16) {
      assert(cache.CheckReadable(0x82000000u + off, 4u, q));
    }
    assert(mem.query_calls == 1u);
    assert(cache.GetStats().misses == 1u);
    assert(cache.GetStats().hits == 255u);
  }
  assert(!cache.IsActive());
}

void TestNegativeControlUnmappedAndDecommit() {
  MockMemory mem;
  mem.mapped_pages.insert(0x82000u);
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };
  {
    ScopedReadablePageCache scope(cache);
    assert(!cache.CheckReadable(0x82005000u, 4u, q));
    assert(!cache.CheckReadable(0x82005000u, 4u, q));
    assert(mem.query_calls == 2u);
    assert(cache.GetStats().rejects == 2u);

    mem.mapped_pages.insert(0x82005u);
    assert(cache.CheckReadable(0x82005000u, 4u, q));
    assert(cache.CheckReadable(0x82005100u, 4u, q));
    assert(mem.query_calls == 3u);
  }
  // Decommit between frames: ScopedReadablePageCache resets on entry.
  mem.mapped_pages.erase(0x82005u);
  {
    ScopedReadablePageCache frame2(cache);
    assert(!cache.CheckReadable(0x82005000u, 4u, q));
    assert(mem.query_calls == 4u);
  }
}

void TestMultiPageBoundsAndEviction() {
  MockMemory mem;
  for (uint32_t p = 0x85000u; p <= 0x85005u; ++p) mem.mapped_pages.insert(p);
  mem.mapped_pages.insert(0xFFFFFu);
  ReadablePageCache cache;
  ScopedReadablePageCache scope(cache);
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  assert(cache.CheckReadable(0x85000000u, 6u * 4096u, q));
  assert(mem.query_calls == 1u);
  assert(!cache.CheckReadable(0x85000000u, 7u * 4096u, q));
  assert(mem.query_calls == 2u);
  assert(mem.last_low == 0x85006000u);
  assert(mem.last_high == 0x85006FFFu);

  // Bounds & overflow negative controls.
  assert(!cache.CheckReadable(0u, 4u, q));
  assert(!cache.CheckReadable(0x0FFFCu, 4u, q));
  assert(!cache.CheckReadable(0x82000000u, 0u, q));
  assert(!cache.CheckReadable(0xFFFFFFF8u, 16u, q));
  assert(mem.query_calls == 2u);
  assert(cache.CheckReadable(0xFFFFFFFCu, 4u, q));
  assert(mem.query_calls == 3u);

  const uint32_t count = uint32_t(ReadablePageCache::kSlotCount) * 2u;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t p = 0x90000u + i;
    mem.mapped_pages.insert(p);
    assert(cache.CheckReadable(p << 12, 4u, q));
  }
  assert(cache.GetStats().evictions > 0u);
}

void TestPerHeapEpochIsolationAndGlobalReset() {
  MockMemory mem;
  mem.mapped_pages.insert(0x82000u);  // Bucket 2
  mem.mapped_pages.insert(0xE0000u);  // Bucket 4
  ReadablePageCache cache;
  auto q = [&](uint32_t l, uint32_t h) { return mem.Query(l, h); };

  const int owner = 1;
  std::array<uint64_t, ReadablePageCache::kHeapBucketCount> epochs{1u, 1u, 1u, 1u, 1u};
  {
    ScopedReadablePageCache f1(cache, &owner, 1u, epochs);
    assert(cache.CheckReadable(0x82000000u, 4u, q));
    assert(cache.CheckReadable(0xE0000000u, 4u, q));
    assert(mem.query_calls == 2u);
  }
  mem.mapped_pages.erase(0xE0000u);
  epochs[4] = 2u;
  {
    ScopedReadablePageCache f2(cache, &owner, 1u, epochs);
    assert(cache.CheckReadable(0x82000000u, 4u, q));
    assert(mem.query_calls == 2u);
    assert(!cache.CheckReadable(0xE0000000u, 4u, q));
    assert(mem.query_calls == 3u);
  }
  mem.mapped_pages.erase(0x82000u);
  {
    ScopedReadablePageCache f3(cache, &owner, 2u, epochs);
    assert(!cache.CheckReadable(0x82000000u, 4u, q));
    assert(mem.query_calls == 4u);
  }
}

void TestResourceCacheBudget() {
  NativeResourceCacheBudget budget{};
  budget.maximum_live_bytes = 0u;
  budget.maximum_live_count = 100u;
  budget.maximum_state_count = 10u;
  budget.normal_idle_frames = 30u;
  budget.pressure_idle_frames = 90u;
  budget.Normalize();
  assert(budget.maximum_live_bytes == 1u);
  assert(budget.maximum_state_count == 100u);
  assert(budget.pressure_idle_frames == 30u);
  assert(IsIdleFor(100u, 70u, 30u));
  assert(!IsIdleFor(100u, 71u, 30u));
  assert(!IsIdleFor(10u, 20u, 5u));
}

}  // namespace

int main() {
  TestSamePageCaching();
  TestNegativeControlUnmappedAndDecommit();
  TestMultiPageBoundsAndEviction();
  TestPerHeapEpochIsolationAndGlobalReset();
  TestResourceCacheBudget();
  return 0;
}
