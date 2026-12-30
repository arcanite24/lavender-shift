// Opt-in passive FH2 TU2 PPC observation hooks for Anark Gameface 4.0.7 (UI4)
// CFixedFunctionRendererX360 (VT 0x820031F4, immediate + 12-slot command-group
// *Command bank), COverlayRenderer (VT 0x82237F9C), CTextureResource, and
// CUI4PresentationRenderer (VT 0x8205ED64).
//
// Strictly gated behind lavender_ui4_passive_capture (default: false).
// When disabled, every hook executes a single boolean check and immediately
// calls __imp__sub_XXXXXXXX with zero state mutation or overhead.

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/logging/macros.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "native_renderer/forzatech_bridge/presentation_showroom.h"
#include "native_renderer/ui4_bridge/ui4_livery_baker.h"
#include "native_renderer/ui4_bridge/ui4_passive_hooks.h"
#include "native_renderer/ui4_bridge/ui4_profile_thumbnail.h"
#include "native_renderer/ui4_bridge/ui4_simple_model.h"
#include "native_renderer/ui4_bridge/ui4_thumbnail_writeback.h"
#include "native_renderer/ui4_bridge/ui4_wmv_color_grade.h"
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
#include <shift/forzatech_render_extras.h>
#endif

// Verified FH2 TU2 livery & RefPtr helpers (board post #19).
extern "C" REX_FUNC(__imp__sub_82F484E0);  // RefPtr release
extern "C" REX_FUNC(__imp__sub_8250D028);  // RefPtr copy
extern "C" REX_FUNC(__imp__sub_82F0DF18);  // lock_res
extern "C" REX_FUNC(__imp__sub_82F221A8);  // unlock_res
extern "C" REX_FUNC(__imp__sub_82E0D2E0);  // mgr lock
extern "C" REX_FUNC(__imp__sub_82E0D348);  // mgr unlock
extern "C" REX_FUNC(__imp__sub_82E11DE8);  // lookup livery
extern "C" REX_FUNC(__imp__sub_82E189A0);  // lookup node
extern "C" REX_FUNC(__imp__sub_82E0CE40);  // livery lock
extern "C" REX_FUNC(__imp__sub_82E0F698);  // dirty check 1
extern "C" REX_FUNC(__imp__sub_82E0F748);  // dirty check 2
extern "C" REX_FUNC(__imp__sub_82E0E3D0);  // completion cb 1
extern "C" REX_FUNC(__imp__sub_82E0F7C0);  // completion cb 2
extern "C" REX_FUNC(__imp__sub_824789D8);  // side_view
extern "C" REX_FUNC(__imp__sub_82E13DE0);  // side_ortho
extern "C" REX_FUNC(__imp__sub_82E18B78);  // stack_top
extern "C" REX_FUNC(__imp__sub_82E15360);  // stack_push
extern "C" REX_FUNC(__imp__sub_82E1C388);  // node_traverse
extern "C" REX_FUNC(__imp__sub_82E22BD8);  // get_vinyl_shape
extern "C" REX_FUNC(__imp__RtlLeaveCriticalSection);

namespace lavender_shift::guest_native::ui4_passive {
namespace {

using namespace lavender_shift::native_renderer::ui4_bridge;
namespace ftb = lavender_shift::native_renderer::forzatech_bridge;

// Verified FH2 TU2 addresses & offsets (config/fh2-symbols.toml, Wave P2-5 #363).
constexpr uint32_t kBypassSrgbDecodeGlobalVa = 0x83598CB0u;
constexpr uint32_t kFfImmLightOffset = 52u;
constexpr uint32_t kFfImmWorldOffset = 192u;
constexpr uint32_t kFfImmViewOffset = 256u;
constexpr uint32_t kFfImmProjOffset = 320u;
constexpr uint32_t kFfImmViewportOffset = 404u;
constexpr uint32_t kFfCmdBankStride = 544u;  // +596, +736, +800, +864, +948
constexpr uint32_t kFfIsRecordingOffset = 1120u;
constexpr uint32_t kFfRtModeOffset = 1124u;
constexpr uint32_t kFfRtSubOffset = 1128u;
constexpr uint32_t kFfRingPlayIdxOffset = 1884u;
constexpr uint32_t kFfRingRecordIdxOffset = 1888u;
constexpr uint32_t kFh2TextRenderInfoBytes = 188u;

// Verified FH2 TU2 CUserInterface4 DigitalGauge RTT table (sub_82481978, sub_824906F0):
//   *(u32*)0x83422200 -> CUserInterface4* (vtable 0x820036D4)
//   +120..+124: std::vector<GaugeRtEntry> (16B: +0 rt_id>=5, +4 CTextureResource*, +8 is_car)
//   sub_82481978 sets ff+1128 = 2 for pass_id >= 5; pass_id < 5 calls sub_823F2480 (always odd).
constexpr uint32_t kUi4SingletonGlobalVa = 0x83422200u;
constexpr uint32_t kUi4GaugeVecBeginOffset = 120u;
constexpr uint32_t kUi4GaugeVecEndOffset = 124u;
constexpr uint32_t kUi4GaugeEntryStride = 16u;
constexpr uint32_t kUi4MinOffscreenRtId = 5u;
constexpr uint32_t kFfRtSubDigitalGauge = 2u;
constexpr uint32_t kFh2DigitalGaugeCarW = 512u;
constexpr uint32_t kFh2DigitalGaugeCarH = 288u;
constexpr uint32_t kFh2DigitalGaugeUiW = 1024u;
constexpr uint32_t kFh2DigitalGaugeUiH = 576u;

inline bool IsPlausibleGuestVa(uint32_t va, uint32_t size) noexcept {
  if (va < 0x00010000u || size == 0u) return false;
  return va <= 0xFFFFFFFFu - size;
}

inline const uint8_t* SafeHostPtr(uint8_t* base, uint32_t va, uint32_t size) noexcept {
  if (base == nullptr || !IsPlausibleGuestVa(va, size)) return nullptr;
  return base + va + rex::memory::detail::PhysicalHostOffset(va);
}

inline uint8_t LoadU8(uint8_t* base, uint32_t va) noexcept {
  const auto* p = SafeHostPtr(base, va, 1u);
  return p != nullptr ? *p : 0u;
}

inline uint32_t LoadBe32(uint8_t* base, uint32_t va) noexcept {
  const auto* p = SafeHostPtr(base, va, 4u);
  if (p == nullptr) return 0u;
  uint32_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return std::byteswap(v);
}

inline void StoreBe32(uint8_t* base, uint32_t va, uint32_t val) noexcept {
  auto* p = const_cast<uint8_t*>(SafeHostPtr(base, va, 4u));
  if (p == nullptr) return;
  const uint32_t be = std::byteswap(val);
  std::memcpy(p, &be, sizeof(be));
}

void RecordObservedMapRenderTexture(uint64_t res_va, uint32_t width, uint32_t height);

inline float LoadBeF32(uint8_t* base, uint32_t va) noexcept {
  return std::bit_cast<float>(LoadBe32(base, va));
}

inline bool ReadGuestCString(uint8_t* base, uint32_t va, std::string& out,
                             size_t max_len = 256u) {
  out.clear();
  if (!IsPlausibleGuestVa(va, 1u)) return false;
  const auto* p = SafeHostPtr(base, va, 1u);
  if (p == nullptr) return false;
  for (size_t i = 0; i < max_len; ++i) {
    const char c = static_cast<char>(p[i]);
    if (c == '\0') return true;
    out.push_back(c);
  }
  return !out.empty();
}

inline bool ReadGuestMsvcString(uint8_t* base, uint32_t str_va, std::string& out,
                                size_t max_len = 256u) {
  out.clear();
  const auto* p = SafeHostPtr(base, str_va, 24u);
  if (p == nullptr) return false;
  const uint32_t len = LoadBe32(base, str_va + 16u);
  const uint32_t cap = LoadBe32(base, str_va + 20u);
  if (len == 0u || len > max_len) return false;
  if (cap >= 16u) {
    const uint32_t heap_va = LoadBe32(base, str_va);
    const auto* hp = SafeHostPtr(base, heap_va, len);
    if (hp == nullptr) return false;
    out.assign(reinterpret_cast<const char*>(hp), len);
    return true;
  }
  out.assign(reinterpret_cast<const char*>(p), std::min<uint32_t>(len, 15u));
  return true;
}

inline bool ReadGuestMsvcWStringBe(uint8_t* base, uint32_t wstr_va,
                                   std::vector<uint16_t>& out, size_t max_units = 512u) {
  out.clear();
  const auto* p = SafeHostPtr(base, wstr_va, 24u);
  if (p == nullptr) return false;
  const uint32_t len = LoadBe32(base, wstr_va + 16u);
  const uint32_t cap = LoadBe32(base, wstr_va + 20u);
  if (len == 0u || len > max_units) return false;
  const uint32_t src_va = (cap >= 8u) ? LoadBe32(base, wstr_va) : wstr_va;
  const auto* sp = SafeHostPtr(base, src_va, len * 2u);
  if (sp == nullptr) return false;
  out.resize(len);
  std::memcpy(out.data(), sp, len * 2u);
  return true;
}

inline bool IsCmdBankRecording(uint8_t* base, uint32_t self_va) noexcept {
  return LoadU8(base, self_va + kFfIsRecordingOffset) != 0u;
}

// Verified FH2 TU2 Xbox 360 D3DVertexBuffer / D3DIndexBuffer physical memory capture
// (CMesh::DrawMesh sub_82459C08 + SetStreamSource/SetIndices).
struct GuestBoundBuffers {
  uint32_t vb_va = 0u;
  uint32_t vb_stride = 32u;
  uint32_t ib_va = 0u;
};

GuestBoundBuffers g_bound_bufs[2]{};
std::mutex g_bound_bufs_mutex;

constexpr uint32_t kMaxUi4CaptureVerts = 16384u;
constexpr uint32_t kMaxUi4CaptureIndices = 65536u;

inline const uint8_t* SafePhysPtr(uint32_t phys_addr, uint32_t byte_count) noexcept {
  if (byte_count == 0u) return nullptr;
  const uint32_t masked = phys_addr & 0x1FFFFFFFu;
  if (masked == 0u || masked > 0x20000000u - byte_count) return nullptr;
  auto* ks = rex::system::kernel_state();
  auto* mem = ks ? ks->memory() : nullptr;
  if (mem == nullptr) return nullptr;
  return mem->TranslatePhysical<const uint8_t*>(masked);
}

inline uint32_t PrimCountToVertexCount(uint32_t prim_type, uint32_t prim_count) noexcept {
  if (prim_count == 0u) return 0u;
  switch (prim_type) {
    case 1u: return prim_count;
    case 2u: return prim_count * 2u;
    case 3u: return prim_count + 1u;
    case 4u: return prim_count * 3u;
    case 5u:
    case 6u: return prim_count + 2u;
    default: return prim_count * 3u;
  }
}

inline bool DecodeGuestVbVerticesBeToLe(uint8_t* base, uint32_t d3d_vb_va, uint32_t stride,
                                        uint32_t vertex_count, std::vector<uint8_t>& out_vb) {
  out_vb.clear();
  if (d3d_vb_va == 0u || vertex_count == 0u || vertex_count > kMaxUi4CaptureVerts) return false;
  if (stride < 32u || (stride & 3u) != 0u) stride = 32u;
  const uint32_t d0 = LoadBe32(base, d3d_vb_va + 24u);
  const uint32_t d1 = LoadBe32(base, d3d_vb_va + 28u);
  const uint32_t phys = d0 & 0xFFFFFFFCu;
  const uint32_t buf_bytes = (d1 & 0x00FFFFFFu) * 4u;
  const uint32_t need_bytes = vertex_count * stride;
  if (buf_bytes != 0u && need_bytes > buf_bytes) return false;
  const auto* src = SafePhysPtr(phys, need_bytes);
  if (src == nullptr) return false;
  return DecodeBigEndianVbToLe(src, need_bytes, stride, vertex_count, out_vb);
}

inline bool DecodeGuestIbIndicesBeToLe(uint8_t* base, uint32_t d3d_ib_va, uint32_t index_count,
                                       std::vector<uint8_t>& out_ib, bool& out_index32,
                                       uint32_t& out_max_idx, bool ignore_prim_reset = false,
                                       uint32_t max_indices = kMaxUi4CaptureIndices) {
  out_ib.clear();
  out_index32 = false;
  out_max_idx = 0u;
  if (d3d_ib_va == 0u || index_count == 0u || index_count > max_indices) return false;
  const uint32_t phys = LoadBe32(base, d3d_ib_va + 24u);
  const uint32_t buf_bytes = LoadBe32(base, d3d_ib_va + 28u);
  const bool idx32 = (buf_bytes >= index_count * 4u) &&
                     ((LoadBe32(base, d3d_ib_va + 20u) & 0x80000000u) != 0u);
  const uint32_t elem = idx32 ? 4u : 2u;
  const uint32_t need_bytes = index_count * elem;
  if (buf_bytes != 0u && need_bytes > buf_bytes) return false;
  const auto* src = SafePhysPtr(phys, need_bytes);
  if (src == nullptr) return false;
  out_index32 = idx32;
  if (!ignore_prim_reset && index_count <= kMaxUi4CaptureIndices) {
    return DecodeBigEndianIbToLe(src, need_bytes, index_count, idx32, out_ib, out_max_idx);
  }
  out_ib.resize(need_bytes);
  if (idx32) {
    for (uint32_t i = 0; i < index_count; ++i) {
      uint32_t be = 0u;
      std::memcpy(&be, src + size_t(i) * 4u, 4u);
      const uint32_t le = std::byteswap(be);
      if (!ignore_prim_reset || le != 0xFFFFFFFFu) {
        out_max_idx = std::max(out_max_idx, le);
      }
      std::memcpy(out_ib.data() + size_t(i) * 4u, &le, 4u);
    }
  } else {
    for (uint32_t i = 0; i < index_count; ++i) {
      uint16_t be = 0u;
      std::memcpy(&be, src + size_t(i) * 2u, 2u);
      const uint16_t le = std::byteswap(be);
      if (!ignore_prim_reset || le != 0xFFFFu) {
        out_max_idx = std::max<uint32_t>(out_max_idx, le);
      }
      std::memcpy(out_ib.data() + size_t(i) * 2u, &le, 2u);
    }
  }
  return true;
}

inline void UnpackU64ToTwoF32(uint64_t qword, float& hi_f32, float& lo_f32) noexcept {
  const uint32_t hi = static_cast<uint32_t>(qword >> 32);
  const uint32_t lo = static_cast<uint32_t>(qword & 0xFFFFFFFFu);
  hi_f32 = std::bit_cast<float>(hi);
  lo_f32 = std::bit_cast<float>(lo);
}

inline bool ReadTextRenderInfoFromGuest(uint8_t* base, uint32_t info_va,
                                        RecordedTextDraw& out) {
  const auto* raw = SafeHostPtr(base, info_va, kFh2TextRenderInfoBytes);
  if (raw == nullptr) return false;
  std::string font_name;
  const bool has_font = ReadGuestMsvcString(base, info_va, font_name, 128u);
  std::vector<uint16_t> utf16be;
  const bool has_text = ReadGuestMsvcWStringBe(base, info_va + 28u, utf16be, 512u);
  return DecodeBigEndianTextRenderInfo(
      raw, kFh2TextRenderInfoBytes, has_font ? font_name.c_str() : nullptr,
      has_text ? utf16be.data() : nullptr, has_text ? utf16be.size() : 0u, out);
}

inline void RegisterGuestTextureIfNeeded(uint8_t* base, uint32_t res_va,
                                         DecodedGuestTextureResource& decoded) {
  decoded = {};
  if (res_va == 0u) return;
  const auto* raw = SafeHostPtr(base, res_va, 172u);
  if (raw == nullptr) return;
  std::string heap_path;
  ReadGuestMsvcString(base, res_va + 84u, heap_path, 256u);
  if (!DecodeBigEndianTextureResource(raw, 172u,
                                      heap_path.empty() ? nullptr : heap_path.c_str(),
                                      decoded)) {
    return;
  }
  auto& reg = Ui4PassiveBridge::Instance().textures();
  const uint64_t key = static_cast<uint64_t>(res_va);
  // Preserve guest-decoded movie RGBA frames so subsequent SetTexture lookups
  // do not overwrite SHIFT_UI4_TEX_RAW_RGBA back to SHIFT_UI4_TEX_MOVIE_YUV.
  if (decoded.path.find(".wmv") != std::string::npos ||
      decoded.path.find(".bik") != std::string::npos) {
    RegisteredUi4Texture existing{};
    if (reg.Resolve(key, existing) && existing.kind == SHIFT_UI4_TEX_RAW_RGBA) {
      return;
    }
  }
  // Slice 6: FH2 profile-device car-card .xdc thumbnails (title ID 4D530AA4).
  std::string xuid;
  std::string xdc_filename;
  if (ParseProfileThumbnailXdcPath(decoded.path, xuid, xdc_filename)) {
    RegisteredUi4Texture existing{};
    if (reg.Resolve(key, existing) && existing.kind == SHIFT_UI4_TEX_RAW_RGBA &&
        existing.vfs_path.rfind(decoded.path, 0) == 0) {
      return;
    }
    uint32_t tw = 0u;
    uint32_t th = 0u;
    std::vector<uint8_t> rgba;
    const auto user_root = Ui4PassiveBridge::Instance().UserDataRoot();
    if (LoadProfileThumbnailRgba(user_root, xuid, xdc_filename, tw, th, rgba)) {
      reg.RegisterRawRgba(key, static_cast<uint16_t>(tw), static_cast<uint16_t>(th),
                          std::move(rgba), /*is_srgb=*/false, decoded.path, false);
    } else {
      std::vector<uint8_t> black_px = {0u, 0u, 0u, 255u};
      reg.RegisterRawRgba(key, 1u, 1u, std::move(black_px), /*is_srgb=*/false,
                          decoded.path + "#unloaded", /*unloaded_placeholder=*/true);
    }
    return;
  }
  if (decoded.resource_mode == 3u ||
      decoded.path == "map render texture" ||
      decoded.path.find("DigitalGauge") != std::string::npos ||
      decoded.path.find(".wmv") != std::string::npos ||
      decoded.path.find(".bik") != std::string::npos) {
    if (decoded.path == "map render texture") {
      RecordObservedMapRenderTexture(key, decoded.width, decoded.height);
    }
    const ShiftUi4TextureKind kind =
        ::lavender_shift::native_renderer::ui4_bridge::ClassifyFh2Ui4RttKind(
            decoded.path, decoded.width, decoded.height);
    reg.RegisterRtt(key, kind, decoded.path.empty() ? "rtt_unnamed" : decoded.path,
                    decoded.is_srgb, decoded.width, decoded.height);
  } else if (!decoded.path.empty()) {
    // Decode small block-unaligned tiled DXT textures directly from live guest
    // physical RAM so trailing partial block rows match Xenos.
    if (decoded.ready && decoded.resource_mode != 3u && decoded.ctexture_ptr != 0u) {
      const uint32_t d3d_tex_va = LoadBe32(base, decoded.ctexture_ptr + 4u);
      if (SafeHostPtr(base, d3d_tex_va, 52u) != nullptr) {
        uint32_t fetch[6]{};
        for (uint32_t i = 0; i < 6u; ++i) {
          fetch[i] = LoadBe32(base, d3d_tex_va + 28u + i * 4u);
        }
        UnalignedGuestD3dTexInfo info{};
        if (ParseUnalignedGuestD3dTexFetch(fetch, info)) {
          const uint8_t* phys_ptr = SafePhysPtr(info.phys_addr, info.layout_bytes);
          if (phys_ptr != nullptr) {
            const std::span<const uint8_t> phys_span(phys_ptr, info.layout_bytes);
            const uint64_t block_hash = HashUnalignedGuestD3dTexBlocks(info, phys_span);
            if (block_hash != 0u) {
              struct LiveTexCacheKey {
                uint32_t phys_addr = 0u;
                uint64_t hash = 0u;
              };
              static std::mutex s_live_tex_mu;
              static std::unordered_map<uint32_t, LiveTexCacheKey> s_live_tex_cache;
              bool hit = false;
              {
                std::lock_guard<std::mutex> lock(s_live_tex_mu);
                auto it = s_live_tex_cache.find(res_va);
                if (it != s_live_tex_cache.end() && it->second.phys_addr == info.phys_addr &&
                    it->second.hash == block_hash) {
                  hit = true;
                }
              }
              RegisteredUi4Texture existing{};
              if (hit && reg.Resolve(key, existing) && existing.kind == SHIFT_UI4_TEX_RAW_RGBA) {
                return;
              }
              uint32_t tw = 0u;
              uint32_t th = 0u;
              std::vector<uint8_t> rgba;
              if (DecodeUnalignedGuestD3dTextureToRgba(info, phys_span, tw, th, rgba)) {
                reg.RegisterRawRgba(key, static_cast<uint16_t>(tw), static_cast<uint16_t>(th),
                                    std::move(rgba), info.is_srgb, decoded.path, false);
                std::lock_guard<std::mutex> lock(s_live_tex_mu);
                s_live_tex_cache[res_va] = LiveTexCacheKey{info.phys_addr, block_hash};
                return;
              }
            }
          }
        }
      }
    }
    reg.RegisterXds(key, decoded.path, decoded.is_srgb, decoded.width, decoded.height);
  }
}

inline bool ResolveFh2DigitalGaugeRttTarget(uint8_t* base, uint32_t w, uint32_t h,
                                            uint64_t& out_res_va, bool& out_is_car) noexcept {
  out_res_va = 0u;
  out_is_car = (w == kFh2DigitalGaugeCarW && h == kFh2DigitalGaugeCarH);
  const uint32_t ui4_va = LoadBe32(base, kUi4SingletonGlobalVa);
  if (ui4_va == 0u) return false;
  const uint32_t vec_begin = LoadBe32(base, ui4_va + kUi4GaugeVecBeginOffset);
  const uint32_t vec_end = LoadBe32(base, ui4_va + kUi4GaugeVecEndOffset);
  if (vec_begin == 0u || vec_end <= vec_begin) return false;
  const uint32_t count = std::min<uint32_t>((vec_end - vec_begin) / kUi4GaugeEntryStride, 64u);
  uint32_t fallback_res_va = 0u;
  bool fallback_is_car = out_is_car;
  for (uint32_t i = 0u; i < count; ++i) {
    const uint32_t entry_va = vec_begin + i * kUi4GaugeEntryStride;
    const uint32_t rt_id = LoadBe32(base, entry_va + 0u);
    const uint32_t res_va = LoadBe32(base, entry_va + 4u);
    const uint8_t is_car = LoadU8(base, entry_va + 8u);
    if (rt_id < kUi4MinOffscreenRtId || res_va == 0u) continue;
    const uint32_t tw = LoadBe32(base, res_va + 120u);
    const uint32_t th = LoadBe32(base, res_va + 124u);
    if (tw == w && th == h) {
      out_res_va = static_cast<uint64_t>(res_va);
      out_is_car = (is_car != 0u);
      return true;
    }
    if (fallback_res_va == 0u && ((is_car != 0u) == out_is_car)) {
      fallback_res_va = res_va;
      fallback_is_car = (is_car != 0u);
    }
  }
  if (fallback_res_va != 0u) {
    out_res_va = static_cast<uint64_t>(fallback_res_va);
    out_is_car = fallback_is_car;
    return true;
  }
  return false;
}

template <bool kCmd>
void ObserveBeginRender(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t rt_mode = LoadBe32(base, ctx.r3.u32 + kFfRtModeOffset);
  const uint32_t rt_sub = LoadBe32(base, ctx.r3.u32 + kFfRtSubOffset);
  Ui4PassiveBridge::Instance().recorder().BeginRender(kCmd, rt_mode, 0u, rt_sub);
}

template <bool kCmd>
void ObserveEndRender(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().EndRender(kCmd);
}

void ObserveSetRtInfo(PPCContext& ctx, uint8_t* /*base*/) {
  Ui4PassiveBridge::Instance().recorder().SetRtInfo(ctx.r4.u32, ctx.r5.u32);
}

void ObserveBeginCommandGroup(PPCContext& ctx, uint8_t* base) {
  const uint32_t rt_mode = LoadBe32(base, ctx.r3.u32 + kFfRtModeOffset);
  const uint32_t rt_sub = LoadBe32(base, ctx.r3.u32 + kFfRtSubOffset);
  const uint32_t slot_idx = LoadBe32(base, ctx.r3.u32 + kFfRingRecordIdxOffset);
  Ui4PassiveBridge::Instance().recorder().BeginCommandGroup(rt_mode, slot_idx, rt_sub);
}

void ObserveEndCommandGroup(PPCContext& ctx, uint8_t* base) {
  const uint32_t slot_idx = LoadBe32(base, ctx.r3.u32 + kFfRingRecordIdxOffset);
  Ui4PassiveBridge::Instance().recorder().EndCommandGroup(slot_idx);
}

void ObservePlayCommandGroup(PPCContext& ctx, uint8_t* base) {
  const uint32_t slot_idx = LoadBe32(base, ctx.r3.u32 + kFfRingPlayIdxOffset);
  Ui4PassiveBridge::Instance().recorder().PlayCommandGroup(slot_idx);
}

template <bool kCmd>
void ObserveSetRenderState(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().SetRenderState(kCmd, ctx.r4.u32, ctx.r5.u32);
}

template <bool kCmd>
void ObserveSetSamplerState(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().SetSamplerState(kCmd, ctx.r4.u32, ctx.r5.u32,
                                                          ctx.r6.u32);
}

template <bool kCmd>
void ObserveSetAlphaBlendData(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t blend_en = static_cast<uint32_t>(ctx.r4.u64 >> 32);
  const uint32_t src_b = static_cast<uint32_t>(ctx.r4.u64 & 0xFFFFFFFFu);
  const uint32_t dst_b = static_cast<uint32_t>(ctx.r5.u64 >> 32);
  const uint32_t blend_op = static_cast<uint32_t>(ctx.r5.u64 & 0xFFFFFFFFu);
  Ui4PassiveBridge::Instance().recorder().SetTextureAlphaBlendData(kCmd, blend_en, src_b,
                                                                   dst_b, blend_op);
}

template <bool kCmd>
void ObserveSetStreamSource(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t stride = ctx.r6.u32 != 0u ? ctx.r6.u32 : 32u;
  {
    std::lock_guard<std::mutex> lock(g_bound_bufs_mutex);
    g_bound_bufs[kCmd ? 1 : 0].vb_va = ctx.r5.u32;
    g_bound_bufs[kCmd ? 1 : 0].vb_stride = stride;
  }
  Ui4PassiveBridge::Instance().recorder().SetStreamSource(kCmd, ctx.r5.u32, stride);
}

template <bool kCmd>
void ObserveSetStreamSourceRes(PPCContext& /*ctx*/, uint8_t* /*base*/) {
  // Verified from FH2 TU2 sub_829F23F0 / sub_82DD9258 -> sub_82F484E0:
  // releases a COM/smart-pointer slot in r4 rather than binding a D3DVertexBuffer;
  // keep g_bound_bufs intact.
}

template <bool kCmd>
void ObserveSetIndices(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  {
    std::lock_guard<std::mutex> lock(g_bound_bufs_mutex);
    g_bound_bufs[kCmd ? 1 : 0].ib_va = ctx.r4.u32;
  }
  Ui4PassiveBridge::Instance().recorder().SetIndices(kCmd, ctx.r4.u32);
}

template <bool kCmd>
void ObserveDrawIndexedPrimitive(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t prim_type = ctx.r4.u32;
  const uint32_t prim_count = ctx.r5.u32;
  const uint32_t index_count = PrimCountToVertexCount(prim_type, prim_count);
  GuestBoundBuffers bb{};
  {
    std::lock_guard<std::mutex> lock(g_bound_bufs_mutex);
    bb = g_bound_bufs[kCmd ? 1 : 0];
  }
  std::vector<uint8_t> vb_le;
  std::vector<uint8_t> ib_le;
  bool idx32 = false;
  uint32_t max_idx = 0u;
  uint32_t vtx_count = 0u;
  if (DecodeGuestIbIndicesBeToLe(base, bb.ib_va, index_count, ib_le, idx32, max_idx)) {
    vtx_count = max_idx + 1u;
    if (!DecodeGuestVbVerticesBeToLe(base, bb.vb_va, bb.vb_stride, vtx_count, vb_le)) {
      vtx_count = 0u;
      vb_le.clear();
    }
  }
  Ui4PassiveBridge::Instance().recorder().DrawIndexedPrimitive(
      kCmd, prim_type, 0u, 0u, prim_count, vtx_count,
      vb_le.empty() ? nullptr : vb_le.data(), vb_le.size(),
      ib_le.empty() ? 0u : index_count,
      ib_le.empty() ? nullptr : ib_le.data(), ib_le.size(), idx32);
}

template <bool kCmd>
void ObserveDrawPrimitive(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t prim_type = ctx.r4.u32;
  const uint32_t prim_count = ctx.r5.u32;
  const uint32_t vtx_count = PrimCountToVertexCount(prim_type, prim_count);
  GuestBoundBuffers bb{};
  {
    std::lock_guard<std::mutex> lock(g_bound_bufs_mutex);
    bb = g_bound_bufs[kCmd ? 1 : 0];
  }
  std::vector<uint8_t> vb_le;
  const bool ok = DecodeGuestVbVerticesBeToLe(base, bb.vb_va, bb.vb_stride, vtx_count, vb_le);
  Ui4PassiveBridge::Instance().recorder().DrawPrimitive(
      kCmd, prim_type, 0u, prim_count, ok ? vtx_count : 0u,
      ok ? vb_le.data() : nullptr, ok ? vb_le.size() : 0u);
}

template <bool kCmd>
void ObserveDrawMesh(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  // Verified FH2 TU2 CMesh::DrawMesh (sub_82459C08): +0 vtx_count, +4 subset_count,
  // +48 embedded D3DVertexBuffer (stride 32), +80 subsets[] (stride 36: +0 idx_count, +4 D3DIndexBuffer).
  const uint32_t mesh_va = ctx.r4.u32;
  const uint32_t subset_idx = ctx.r5.u32;
  std::vector<uint8_t> vb_le;
  std::vector<uint8_t> ib_le;
  uint32_t vtx_count = 0u;
  uint32_t idx_count = 0u;
  bool idx32 = false;
  if (SafeHostPtr(base, mesh_va, 84u) != nullptr) {
    const uint32_t mesh_vtx = LoadBe32(base, mesh_va + 0u);
    const uint32_t sub_cnt = LoadBe32(base, mesh_va + 4u);
    if (DecodeGuestVbVerticesBeToLe(base, mesh_va + 48u, 32u, mesh_vtx, vb_le)) {
      vtx_count = mesh_vtx;
      if (sub_cnt > 0u && subset_idx < sub_cnt) {
        const uint32_t subs_va = LoadBe32(base, mesh_va + 80u);
        const uint32_t sub_va = subs_va + subset_idx * 36u;
        if (SafeHostPtr(base, sub_va, 36u) != nullptr) {
          const uint32_t ic = LoadBe32(base, sub_va + 0u);
          uint32_t max_idx = 0u;
          if (DecodeGuestIbIndicesBeToLe(base, sub_va + 4u, ic, ib_le, idx32, max_idx)) {
            idx_count = ic;
          }
        }
      }
    }
  }
  Ui4PassiveBridge::Instance().recorder().DrawMesh(
      kCmd, mesh_va, subset_idx, vtx_count,
      vb_le.empty() ? nullptr : vb_le.data(), vb_le.size(),
      idx_count, ib_le.empty() ? nullptr : ib_le.data(), ib_le.size(), idx32);
}

template <bool kCmd>
void ObserveDrawText(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  RecordedTextDraw text{};
  if (!ReadTextRenderInfoFromGuest(base, ctx.r4.u32, text)) return;
  text.xy_offset[0] = static_cast<float>(ctx.f1.f64);
  text.xy_offset[1] = static_cast<float>(ctx.f2.f64);
  Ui4PassiveBridge::Instance().recorder().DrawText(kCmd, text);
}

template <bool kCmd>
void ObserveDrawTextComplete(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t params_va = ctx.r4.u32;
  const auto* p = SafeHostPtr(base, params_va, 268u);
  if (p == nullptr) return;
  std::string font_name;
  const bool has_font = ReadGuestMsvcString(base, params_va + 80u, font_name, 128u);
  std::vector<uint16_t> utf16be;
  const bool has_text = ReadGuestMsvcWStringBe(base, params_va + 80u + 28u, utf16be, 512u);
  uint32_t predication = 0u;
  float world[16]{};
  RecordedTextDraw text{};
  if (!DecodeBigEndianDrawTextCompleteParams(
          p, 268u, has_font ? font_name.c_str() : nullptr,
          has_text ? utf16be.data() : nullptr, has_text ? utf16be.size() : 0u,
          predication, world, text)) {
    return;
  }
  Ui4PassiveBridge::Instance().recorder().DrawTextComplete(kCmd, predication, world, text);
}

template <bool kCmd>
void ObserveResetLights(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().ResetLights(kCmd);
}

template <bool kCmd>
void ObserveAddLightPost(uint32_t self_va, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, self_va)) return;
  }
  const uint32_t light_va = self_va + kFfImmLightOffset + (kCmd ? kFfCmdBankStride : 0u);
  const auto* raw = SafeHostPtr(base, light_va, 104u);
  DecodedGuestLight9 light{};
  if (raw == nullptr || !DecodeBigEndianLight9(raw, 104u, light)) return;
  const bool bypass_srgb = LoadU8(base, kBypassSrgbDecodeGlobalVa) != 0u;
  Ui4PassiveBridge::Instance().recorder().AddLight(
      kCmd, light.light_type, light.diffuse, light.specular, light.ambient, light.pos,
      light.dir, light.falloff, light.atten, light.theta, light.phi, bypass_srgb);
}

template <bool kCmd>
void ObserveSetMaterial(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  float diffuse[4]{}, ambient[4]{}, specular[4]{}, emissive[4]{};
  UnpackU64ToTwoF32(ctx.r4.u64, diffuse[0], diffuse[1]);
  UnpackU64ToTwoF32(ctx.r5.u64, diffuse[2], diffuse[3]);
  UnpackU64ToTwoF32(ctx.r6.u64, ambient[0], ambient[1]);
  UnpackU64ToTwoF32(ctx.r7.u64, ambient[2], ambient[3]);
  UnpackU64ToTwoF32(ctx.r8.u64, specular[0], specular[1]);
  UnpackU64ToTwoF32(ctx.r9.u64, specular[2], specular[3]);
  UnpackU64ToTwoF32(ctx.r10.u64, emissive[0], emissive[1]);
  const uint32_t sp = ctx.r1.u32;
  emissive[2] = LoadBeF32(base, sp + 88u);
  emissive[3] = LoadBeF32(base, sp + 92u);
  const float spec_power = LoadBeF32(base, sp + 96u);
  const float opacity = static_cast<float>(ctx.f1.f64);
  const bool spec_enabled = LoadU8(base, sp + 111u) != 0u;
  const float blur_step[2] = {ctx.v1.f32[3], ctx.v1.f32[2]};
  const bool bypass_srgb = LoadU8(base, kBypassSrgbDecodeGlobalVa) != 0u;
  Ui4PassiveBridge::Instance().recorder().SetMaterial(
      kCmd, ambient, diffuse, emissive, specular, spec_power, opacity, blur_step,
      spec_enabled, bypass_srgb);
}

inline const uint8_t* SafeGuestDataPtr(uint8_t* base, uint32_t addr,
                                       uint32_t byte_count) noexcept {
  if (addr == 0u || byte_count == 0u) return nullptr;
  return addr < 0x20000000u ? SafePhysPtr(addr, byte_count)
                            : SafeHostPtr(base, addr, byte_count);
}

// ============================================================================
// Slice 2 — CWMVMovie (vt 0x8225AB94) & CUIMovieRenderer (vt 0x820501B4)
// ============================================================================

inline uint64_t HashWmvGrade(const WmvColorGradeConstants& g) noexcept {
  uint64_t h = 14695981039346656037ull;
  auto mix_bytes = [&h](const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
      h ^= static_cast<uint64_t>(p[i]);
      h *= 1099511628211ull;
    }
  };
  mix_bytes(g.c0, sizeof(g.c0));
  mix_bytes(g.c1, sizeof(g.c1));
  mix_bytes(g.c2, sizeof(g.c2));
  mix_bytes(g.c3, sizeof(g.c3));
  mix_bytes(g.c4, sizeof(g.c4));
  const uint8_t srgb = g.apply_srgb_eotf ? 1u : 0u;
  mix_bytes(&srgb, 1u);
  return h;
}

struct ObservedWmvState {
  std::mutex mutex;
  uint32_t cwm_va = 0u;
  uint32_t rendered_frames = 0u;
  uint32_t last_converted_frames = 0u;
  uint64_t last_grade_hash = 0u;
  uint32_t version = 0u;
  uint16_t width = 0u;
  uint16_t height = 0u;
  uint32_t last_movie_res_va = 0u;
  std::string last_movie_label;
  std::string path;
  std::vector<uint8_t> rgba;
  std::unordered_map<uint32_t, uint32_t> uploaded_versions;
  bool logged_first_rgba = false;
};

ObservedWmvState& WmvState() {
  static ObservedWmvState s;
  return s;
}

// Verified FH2 TU2 CWMVMovie::RenderToTexture (0x82FF60B0) uploads c0..c4 from
// this+72..+151 and bool b0 (gamma709) from global 0x833E8F9C.
constexpr uint32_t kWmvGamma709GlobalVa = 0x833E8F9Cu;

WmvColorGradeConstants ReadGuestWmvColorGrade(uint32_t self_va, uint8_t* base) {
  WmvColorGradeConstants grade = DefaultBt709WmvConstants();
  if (SafeHostPtr(base, self_va, 152u) != nullptr) {
    WmvColorGradeConstants guest_grade{};
    for (uint32_t i = 0; i < 4u; ++i) {
      guest_grade.c0[i] = LoadBeF32(base, self_va + 72u + i * 4u);
      guest_grade.c1[i] = LoadBeF32(base, self_va + 88u + i * 4u);
      guest_grade.c2[i] = LoadBeF32(base, self_va + 104u + i * 4u);
      guest_grade.c3[i] = LoadBeF32(base, self_va + 120u + i * 4u);
      guest_grade.c4[i] = LoadBeF32(base, self_va + 136u + i * 4u);
    }
    (void)kWmvGamma709GlobalVa;
    // Same as FH1 TU4: embedded PS 0x82159C18 uses Rec.709 OETF^-1 -> Xenos PWL;
    // do not apply a second sRGB EOTF here (prevents double-darkening midtones).
    guest_grade.apply_srgb_eotf = false;
    if (ValidateWmvColorGradeConstants(guest_grade)) {
      grade = guest_grade;
    }
  }
  return grade;
}

void CaptureGuestWmvFrame(uint32_t self_va, uint8_t* base, bool skip_if_unchanged) {
  // FH2 TU2 sub_82FF8018 (CWMVMovie::RenderFrame): *(this+60) = rendered_frame_count
  // (mirrored to 0x83608E50), *(this+68) = double-buffered linear Y/V/U plane descriptors
  // (sub_82FEF208: buf+48/52/56/60 = y_w, y_h, uv_w, uv_h; slot = count & 1, stride 36B:
  // Y ptr +68 pitch +72, V(Cr) ptr +80 pitch +84, U(Cb) ptr +92 pitch +96).
  if (SafeHostPtr(base, self_va, 72u) == nullptr) return;
  const uint32_t rendered_frames = LoadBe32(base, self_va + 60u);
  if (rendered_frames == 0u) return;

  const WmvColorGradeConstants grade = ReadGuestWmvColorGrade(self_va, base);
  const uint64_t grade_hash = HashWmvGrade(grade);
  if (skip_if_unchanged) {
    auto& st = WmvState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.cwm_va == self_va && st.last_converted_frames == rendered_frames &&
        st.last_grade_hash == grade_hash && !st.rgba.empty()) {
      return;
    }
  }

  std::string wmv_path;
  (void)ReadGuestMsvcString(base, self_va + 16u, wmv_path, 256u);

  std::vector<uint8_t> converted_rgba;
  uint16_t out_w = 0u;
  uint16_t out_h = 0u;
  bool log_first = false;
  uint32_t dbg_slot = 0u;
  uint32_t dbg_y_ptr = 0u, dbg_v_ptr = 0u, dbg_u_ptr = 0u;
  uint32_t dbg_y_pitch = 0u, dbg_v_pitch = 0u, dbg_u_pitch = 0u;

  const uint32_t buf_va = LoadBe32(base, self_va + 68u);
  if (SafeHostPtr(base, buf_va, 136u) != nullptr) {
    const uint32_t y_w = LoadBe32(base, buf_va + 48u);
    const uint32_t y_h = LoadBe32(base, buf_va + 52u);
    const uint32_t uv_w = LoadBe32(base, buf_va + 56u);
    const uint32_t uv_h = LoadBe32(base, buf_va + 60u);
    const bool dims_ok = (y_w >= 64u && y_w <= 1920u && y_h >= 64u && y_h <= 1080u &&
                          uv_w == y_w / 2u && uv_h == y_h / 2u);
    if (dims_ok) {
      const uint32_t slot = rendered_frames & 1u;
      const uint32_t plane_off = slot * 36u;
      const uint32_t y_ptr = LoadBe32(base, buf_va + plane_off + 68u);
      const uint32_t y_pitch = LoadBe32(base, buf_va + plane_off + 72u);
      const uint32_t v_ptr = LoadBe32(base, buf_va + plane_off + 80u);
      const uint32_t v_pitch = LoadBe32(base, buf_va + plane_off + 84u);
      const uint32_t u_ptr = LoadBe32(base, buf_va + plane_off + 92u);
      const uint32_t u_pitch = LoadBe32(base, buf_va + plane_off + 96u);
      const bool pitches_ok = (y_pitch >= y_w && y_pitch <= 4096u &&
                               v_pitch >= uv_w && v_pitch <= 4096u &&
                               u_pitch >= uv_w && u_pitch <= 4096u);
      if (pitches_ok) {
        const uint32_t y_bytes = (y_h - 1u) * y_pitch + y_w;
        const uint32_t v_bytes = (uv_h - 1u) * v_pitch + uv_w;
        const uint32_t u_bytes = (uv_h - 1u) * u_pitch + uv_w;
        const uint8_t* y_plane = SafeGuestDataPtr(base, y_ptr, y_bytes);
        const uint8_t* v_plane = SafeGuestDataPtr(base, v_ptr, v_bytes);
        const uint8_t* u_plane = SafeGuestDataPtr(base, u_ptr, u_bytes);
        if (y_plane != nullptr && v_plane != nullptr && u_plane != nullptr) {
          ConvertGuestYuv420ToRgba(y_plane, y_pitch, v_plane, v_pitch, u_plane, u_pitch,
                                   y_w, y_h, grade, converted_rgba);
          out_w = static_cast<uint16_t>(y_w);
          out_h = static_cast<uint16_t>(y_h);
          dbg_slot = slot;
          dbg_y_ptr = y_ptr;
          dbg_v_ptr = v_ptr;
          dbg_u_ptr = u_ptr;
          dbg_y_pitch = y_pitch;
          dbg_v_pitch = v_pitch;
          dbg_u_pitch = u_pitch;
        }
      }
    }
  }

  uint32_t push_res_va = 0u;
  std::string push_label;
  std::vector<uint8_t> push_rgba;
  auto& st = WmvState();
  {
    std::lock_guard<std::mutex> lock(st.mutex);
    st.cwm_va = self_va;
    st.rendered_frames = rendered_frames;
    if (!wmv_path.empty()) st.path = std::move(wmv_path);
    if (!converted_rgba.empty()) {
      st.width = out_w;
      st.height = out_h;
      st.last_converted_frames = rendered_frames;
      st.last_grade_hash = grade_hash;
      st.rgba = std::move(converted_rgba);
      st.version += 1u;
      if (st.last_movie_res_va != 0u) {
        push_res_va = st.last_movie_res_va;
        push_label = st.last_movie_label.empty() ? st.path : st.last_movie_label;
        push_rgba = st.rgba;
        st.uploaded_versions[push_res_va] = st.version;
      }
      if (!st.logged_first_rgba) {
        st.logged_first_rgba = true;
        log_first = true;
      }
    }
  }
  if (push_res_va != 0u && !push_rgba.empty()) {
    Ui4PassiveBridge::Instance().textures().RegisterRawRgba(
        static_cast<uint64_t>(push_res_va), out_w, out_h, std::move(push_rgba),
        /*is_srgb=*/true, push_label, false);
  }
  if (log_first) {
    REXLOG_INFO(
        "[UI4_WMV_RGBA] captured {}x{} slot={} frames={} y=0x{:08X}({}) v=0x{:08X}({}) u=0x{:08X}({}) "
        "c3=({:.3f},{:.3f},{:.3f},{:.3f})",
        unsigned(out_w), unsigned(out_h), dbg_slot, rendered_frames, dbg_y_ptr, dbg_y_pitch,
        dbg_v_ptr, dbg_v_pitch, dbg_u_ptr, dbg_u_pitch, grade.c3[0], grade.c3[1], grade.c3[2],
        grade.c3[3]);
  }
}

void ObserveWmvMovieRenderFramePost(uint32_t self_va, uint8_t* base) {
  CaptureGuestWmvFrame(self_va, base, /*skip_if_unchanged=*/false);
}

void ObserveWmvRenderToTexturePre(PPCContext& ctx, uint8_t* base) {
  CaptureGuestWmvFrame(ctx.r3.u32, base, /*skip_if_unchanged=*/true);
}

bool HasObservedWmvRgba() {
  auto& st = WmvState();
  std::lock_guard<std::mutex> lock(st.mutex);
  return st.width > 0u && st.height > 0u && !st.rgba.empty();
}

bool TryUploadObservedWmvRgba(uint32_t res_va, const std::string& label, bool& out_has_rgba) {
  out_has_rgba = false;
  uint16_t w = 0u;
  uint16_t h = 0u;
  std::vector<uint8_t> rgba_copy;
  {
    auto& st = WmvState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.width == 0u || st.height == 0u || st.rgba.empty()) return false;
    out_has_rgba = true;
    const auto it = st.uploaded_versions.find(res_va);
    if (it != st.uploaded_versions.end() && it->second == st.version) return true;
    w = st.width;
    h = st.height;
    rgba_copy = st.rgba;
    st.uploaded_versions[res_va] = st.version;
  }
  Ui4PassiveBridge::Instance().textures().RegisterRawRgba(
      static_cast<uint64_t>(res_va), w, h, std::move(rgba_copy), /*is_srgb=*/true, label, false);
  return true;
}

bool TryGetObservedWmvFrames(const std::string& /*match_path*/, uint32_t& out_frames,
                             std::string& out_path) {
  auto& st = WmvState();
  std::lock_guard<std::mutex> lock(st.mutex);
  if (st.rendered_frames == 0u) return false;
  out_frames = st.rendered_frames;
  out_path = st.path;
  return true;
}

template <bool kCmd>
void ObserveSetTexture(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t stage = ctx.r4.u32;
  const uint32_t res_va = LoadBe32(base, ctx.r5.u32);
  DecodedGuestTextureResource decoded{};
  RegisterGuestTextureIfNeeded(base, res_va, decoded);
  if (decoded.ready &&
      (decoded.path.find(".wmv") != std::string::npos ||
       decoded.path.find(".bik") != std::string::npos)) {
    {
      auto& st = WmvState();
      std::lock_guard<std::mutex> lock(st.mutex);
      st.last_movie_res_va = res_va;
      st.last_movie_label = decoded.path;
    }
    bool has_rgba = false;
    TryUploadObservedWmvRgba(res_va, decoded.path, has_rgba);
    if (!has_rgba) {
      uint32_t rendered_frames = 0u;
      std::string wmv_path;
      if (TryGetObservedWmvFrames(decoded.path, rendered_frames, wmv_path) &&
          rendered_frames > 0u) {
        RecordedCustomDraw mc{};
        mc.opcode = SHIFT_UI4_CMD_CUSTOM_MOVIE;
        mc.handle = res_va;
        mc.rtt_stable_id = res_va;
        mc.movie_playing = 1u;
        mc.movie_frame_index = rendered_frames;
        mc.movie_pts_sec = -1.0f;
        mc.label = decoded.path;
        Ui4PassiveBridge::Instance().recorder().RecordCustomDetailed(mc);
      }
    }
  }
  Ui4PassiveBridge::Instance().recorder().SetTexture(
      kCmd, stage, static_cast<uint64_t>(res_va), decoded.ready);
}

template <bool kCmd>
void ObserveClearTexture(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().ClearTexture(kCmd, ctx.r4.u32);
}

template <bool kCmd>
void ObserveClearTextures(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().ClearTextures(kCmd);
}

template <bool kCmd>
void ObserveSetTextureColorOp(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().SetTextureColorOp(kCmd, ctx.r4.u32, ctx.r5.u32,
                                                            ctx.r6.u32, ctx.r7.u32);
}

template <bool kCmd>
void ObserveSetTextureAlphaOp(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().SetTextureAlphaOp(kCmd, ctx.r4.u32, ctx.r5.u32,
                                                            ctx.r6.u32, ctx.r7.u32);
}

template <bool kCmd>
void ObserveSetTextureSaturation(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  Ui4PassiveBridge::Instance().recorder().SetTextureSaturation(
      kCmd, ctx.r4.u32, static_cast<float>(ctx.f1.f64));
}

template <bool kCmd>
void ObserveSetTextureTransform(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  float m[16]{};
  UnpackU64ToTwoF32(ctx.r5.u64, m[0], m[1]);
  UnpackU64ToTwoF32(ctx.r6.u64, m[2], m[3]);
  UnpackU64ToTwoF32(ctx.r7.u64, m[4], m[5]);
  UnpackU64ToTwoF32(ctx.r8.u64, m[6], m[7]);
  UnpackU64ToTwoF32(ctx.r9.u64, m[8], m[9]);
  UnpackU64ToTwoF32(ctx.r10.u64, m[10], m[11]);
  const uint32_t sp = ctx.r1.u32;
  m[12] = LoadBeF32(base, sp + 80u);
  m[13] = LoadBeF32(base, sp + 84u);
  m[14] = LoadBeF32(base, sp + 88u);
  m[15] = LoadBeF32(base, sp + 92u);
  Ui4PassiveBridge::Instance().recorder().SetTextureTransform(kCmd, ctx.r4.u32, m);
}

template <bool kCmd>
void ObserveSetWorldPost(uint32_t self_va, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, self_va)) return;
  }
  const uint32_t va = self_va + kFfImmWorldOffset + (kCmd ? kFfCmdBankStride : 0u);
  float m[16]{};
  if (DecodeBigEndianMat44(SafeHostPtr(base, va, 64u), 64u, m)) {
    Ui4PassiveBridge::Instance().recorder().SetWorldTransform(kCmd, m);
  }
}

template <bool kCmd>
void ObserveSetViewPost(uint32_t self_va, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, self_va)) return;
  }
  const uint32_t va = self_va + kFfImmViewOffset + (kCmd ? kFfCmdBankStride : 0u);
  float m[16]{};
  if (DecodeBigEndianMat44(SafeHostPtr(base, va, 64u), 64u, m)) {
    Ui4PassiveBridge::Instance().recorder().SetViewTransform(kCmd, m);
  }
}

template <bool kCmd>
void ObserveSetProjPost(uint32_t self_va, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, self_va)) return;
  }
  const uint32_t va = self_va + kFfImmProjOffset + (kCmd ? kFfCmdBankStride : 0u);
  float m[16]{};
  if (DecodeBigEndianMat44(SafeHostPtr(base, va, 64u), 64u, m)) {
    Ui4PassiveBridge::Instance().recorder().SetProjTransform(kCmd, m);
  }
}

template <bool kCmd>
void ObserveSetViewportPost(uint32_t self_va, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, self_va)) return;
  }
  const uint32_t va = self_va + kFfImmViewportOffset + (kCmd ? kFfCmdBankStride : 0u);
  if (SafeHostPtr(base, va, 24u) == nullptr) return;
  const float x = static_cast<float>(LoadBe32(base, va + 0u));
  const float y = static_cast<float>(LoadBe32(base, va + 4u));
  const float w = static_cast<float>(LoadBe32(base, va + 8u));
  const float h = static_cast<float>(LoadBe32(base, va + 12u));
  const float min_z = LoadBeF32(base, va + 16u);
  const float max_z = LoadBeF32(base, va + 20u);
  auto& bridge = Ui4PassiveBridge::Instance();
  const uint32_t rt_sub = LoadBe32(base, self_va + kFfRtSubOffset);
  const uint32_t uw = static_cast<uint32_t>(w + 0.5f);
  const uint32_t uh = static_cast<uint32_t>(h + 0.5f);
  if (x == 0.0f && y == 0.0f &&
      ((uw == kFh2DigitalGaugeCarW && uh == kFh2DigitalGaugeCarH) ||
       (uw == kFh2DigitalGaugeUiW && uh == kFh2DigitalGaugeUiH))) {
    uint64_t gauge_res_va = 0u;
    bool is_car = false;
    static std::atomic<bool> logged_promote{false};
    static std::atomic<bool> logged_miss{false};
    if (ResolveFh2DigitalGaugeRttTarget(base, uw, uh, gauge_res_va, is_car)) {
      const char* label = is_car ? "DigitalGaugeTexture" : "DigitalGaugeTextureUI";
      const ShiftUi4TextureKind kind =
          is_car ? SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE : SHIFT_UI4_TEX_RTT_PRESENTATION;
      const uint8_t pass_mode = is_car ? 1u : 0u;
      bridge.textures().RegisterRtt(gauge_res_va, kind, label, /*is_srgb=*/true,
                                    static_cast<uint16_t>(uw), static_cast<uint16_t>(uh));
      bool promoted =
          bridge.recorder().PromoteActivePassToOffscreenRtt(kCmd, gauge_res_va, uw, uh, pass_mode);
      if (!promoted && !kCmd) {
        // sub_82481978 sets viewport on immediate bank before optional SetViewportCommand;
        // also promote an open command-group pass if present.
        promoted = bridge.recorder().PromoteActivePassToOffscreenRtt(true, gauge_res_va, uw, uh,
                                                                     pass_mode);
      }
      if (promoted && !logged_promote.exchange(true, std::memory_order_relaxed)) {
        REXLOG_INFO("FH2 DigitalGauge RTT promoted: label={} res=0x{:X} {}x{} pass_mode={} rt_sub={} cmd={}",
                    label, gauge_res_va, uw, uh, unsigned(pass_mode), rt_sub, kCmd ? 1 : 0);
      }
    } else if (!logged_miss.exchange(true, std::memory_order_relaxed)) {
      REXLOG_WARN("FH2 DigitalGauge RTT viewport {}x{} (rt_sub={}) had no matching entry in g_ui4+120..124",
                  uw, uh, rt_sub);
    }
  }
  bridge.recorder().SetViewport(kCmd, x, y, w, h, min_z, max_z);
}

void ObserveOverlayRecordBegin(PPCContext& ctx, uint8_t* /*base*/) {
  Ui4PassiveBridge::Instance().recorder().OverlayRecordBegin(ctx.r4.u32);
}

void ObserveOverlayRecordEnd(PPCContext& /*ctx*/, uint8_t* /*base*/) {
  Ui4PassiveBridge::Instance().recorder().OverlayRecordEnd(0u);
}

void ObserveOverlayPlayCmdBuf(PPCContext& ctx, uint8_t* /*base*/) {
  Ui4PassiveBridge::Instance().recorder().OverlayPlayCommandBuffer(ctx.r4.u32);
}

void ObserveOverlayPrim(const char* prim_type, uint32_t vertex_count) {
  RecordedOverlayDraw draw{};
  draw.prim_type = prim_type;
  draw.vertex_count = vertex_count;
  draw.transform[0] = draw.transform[5] = draw.transform[10] = draw.transform[15] = 1.0f;
  Ui4PassiveBridge::Instance().recorder().OverlayDraw(draw);
}

void ObserveOverlayLine(PPCContext& /*ctx*/, uint8_t* /*base*/) { ObserveOverlayPrim("line", 4u); }
void ObserveOverlayQuad(PPCContext& /*ctx*/, uint8_t* /*base*/) { ObserveOverlayPrim("quad", 4u); }
void ObserveOverlayCircle(PPCContext& /*ctx*/, uint8_t* /*base*/) {
  ObserveOverlayPrim("circle", 32u);
}
void ObserveOverlayRoundedLine(PPCContext& /*ctx*/, uint8_t* /*base*/) {
  ObserveOverlayPrim("rounded_line", 16u);
}
void ObserveOverlayLineStrip(PPCContext& ctx, uint8_t* base) {
  const uint32_t begin_va = LoadBe32(base, ctx.r4.u32 + 4u);
  const uint32_t end_va = LoadBe32(base, ctx.r4.u32 + 8u);
  const uint32_t pts = (end_va > begin_va) ? ((end_va - begin_va) / 12u) : 0u;
  ObserveOverlayPrim("line_strip", pts);
}

// ============================================================================
// Slice 1 — CUIMapRenderer (vt 0x8204FF68) & Navigation::CMapRenderer
// ============================================================================

struct MapPassCaptureState {
  std::mutex mutex;
  bool active = false;
  bool elided_pass = false;
  uint64_t rtt_stable_id = 0u;
  uint64_t last_observed_rtt_id = 0u;
  uint64_t map_rt_res_va = 0u;
  uint32_t map_rt_width = 0u;
  uint32_t map_rt_height = 0u;
  uint8_t current_shader_mode = 0u;
  uint8_t current_blend_mode = 0u;
  uint32_t current_type_id = 0u;
  RegisteredUi4Texture current_tex{};
  std::unordered_set<uint64_t> logged_mats;
  bool logged_begin = false;
};

MapPassCaptureState& MapCapState() {
  static MapPassCaptureState s;
  return s;
}

void RecordObservedMapRenderTexture(uint64_t res_va, uint32_t width, uint32_t height) {
  auto& st = MapCapState();
  std::lock_guard<std::mutex> lock(st.mutex);
  st.map_rt_res_va = res_va;
  if (width > 0u) st.map_rt_width = width;
  if (height > 0u) st.map_rt_height = height;
}

bool IsMapPassElided() {
  auto& st = MapCapState();
  std::lock_guard<std::mutex> lock(st.mutex);
  return st.active && st.elided_pass;
}

void ReleaseGuestRefPtr(PPCContext& ctx, uint8_t* base, uint32_t ref_va) {
  if (ref_va < 0x10000u) return;
  const PPCContext saved = ctx;
  ctx.r3.u64 = ref_va;
  __imp__sub_82F484E0(ctx, base);
  ctx = saved;
}

// Verified FH2 TU2 Navigation::CMapRenderer::BeginRender (0x82476F48) + sub_82489EB8:
// Receives 224B BeginRenderParams by value (56B in r4..r10 + 168B at caller_sp+88),
// copies use_rtt (+0), viewport (+4..+27), and view/proj/view_proj (+32..+223) into
// dev+32, and sets dev+268 = dev+277 = dev+278 = 1 without touching Xenos D3D state.
void CopyElidedMapBeginRenderParams(const PPCContext& ctx, uint8_t* base, uint32_t dev_va) {
  auto* dst = const_cast<uint8_t*>(SafeHostPtr(base, dev_va + 32u, 248u));
  if (dst == nullptr) return;
  uint8_t params_be[224]{};
  const uint64_t regs[7] = {
      ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.r7.u64, ctx.r8.u64, ctx.r9.u64, ctx.r10.u64,
  };
  for (size_t i = 0u; i < 7u; ++i) {
    const uint64_t be = std::byteswap(regs[i]);
    std::memcpy(params_be + i * 8u, &be, 8u);
  }
  if (const auto* stack_tail = SafeHostPtr(base, ctx.r1.u32 + 88u, 168u)) {
    std::memcpy(params_be + 56u, stack_tail, 168u);
  }
  dst[0u] = params_be[0u];
  std::memcpy(dst + 4u, params_be + 4u, 24u);
  std::memcpy(dst + 32u, params_be + 32u, 192u);
  dst[268u - 32u] = 1u;
  dst[277u - 32u] = 1u;
  dst[278u - 32u] = 1u;
}

inline uint32_t ArgbBeToHostRgbaUnorm(uint32_t argb) noexcept {
  const uint32_t a = (argb >> 24) & 0xFFu;
  const uint32_t r = (argb >> 16) & 0xFFu;
  const uint32_t g = (argb >> 8) & 0xFFu;
  const uint32_t b = argb & 0xFFu;
  return (a << 24) | (b << 16) | (g << 8) | r;
}

// Verified FH2 TU2 Navigation::CMapRenderer::BeginRender (0x82476F48, [9]).
void ObserveMapDevBeginRenderPost(uint32_t dev_va, uint8_t* base, bool elided_pass) {
  if (SafeHostPtr(base, dev_va, 272u) == nullptr) return;
  RecordedMapPassBegin mp{};
  mp.use_rtt = LoadU8(base, dev_va + 32u);
  mp.clear_argb = 0u;
  mp.viewport[0] = static_cast<float>(LoadBe32(base, dev_va + 36u));
  mp.viewport[1] = static_cast<float>(LoadBe32(base, dev_va + 40u));
  mp.viewport[2] = static_cast<float>(LoadBe32(base, dev_va + 44u));
  mp.viewport[3] = static_cast<float>(LoadBe32(base, dev_va + 48u));
  mp.viewport[4] = LoadBeF32(base, dev_va + 52u);
  mp.viewport[5] = LoadBeF32(base, dev_va + 56u);
  DecodeBigEndianMat44(SafeHostPtr(base, dev_va + 192u, 64u), 64u, mp.view_proj);
  {
    auto& st = MapCapState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.active = true;
    st.elided_pass = elided_pass;
    if (mp.use_rtt != 0u) {
      st.rtt_stable_id = (st.map_rt_res_va != 0u) ? st.map_rt_res_va : st.last_observed_rtt_id;
      mp.width = (st.map_rt_width != 0u) ? st.map_rt_width : 1280u;
      mp.height = (st.map_rt_height != 0u) ? st.map_rt_height : 720u;
    } else {
      st.rtt_stable_id = 0u;
      mp.width = 0u;
      mp.height = 0u;
    }
    mp.rtt_stable_id = st.rtt_stable_id;
    st.current_shader_mode = 0u;
    st.current_blend_mode = 0u;
    st.current_tex = {};
    if (!st.logged_begin) {
      st.logged_begin = true;
      REXLOG_INFO(
          "[UI4_MAP_BEGIN] rtt_id=0x{:X} use_rtt={} elided={} dim={}x{} vp=({:.0f},{:.0f},{:.0f},{:.0f})",
          mp.rtt_stable_id, unsigned(mp.use_rtt), elided_pass ? 1u : 0u, mp.width, mp.height,
          mp.viewport[0], mp.viewport[1], mp.viewport[2], mp.viewport[3]);
    }
  }
  Ui4PassiveBridge::Instance().recorder().RecordMapPassBegin(mp);
}

// Verified FH2 TU2 Navigation::CMapRenderer::BeginPrims (0x8245A098, [11])
// and CTypeInfo* globals (0x835FC340..0x835FC394).
void ObserveMapDevBeginBatch(PPCContext& ctx, uint8_t* base) {
  const uint32_t mat_ref_va = ctx.r4.u32;
  const uint32_t mat_va = LoadBe32(base, mat_ref_va);
  if (SafeHostPtr(base, mat_va, 24u) == nullptr) return;
  const uint32_t type_id = LoadBe32(base, mat_va + 4u);
  const uint8_t is_alpha = LoadU8(base, mat_va + 16u);
  const uint8_t alpha_one = LoadU8(base, mat_va + 17u);
  const uint8_t f20 = LoadU8(base, mat_va + 20u);
  const uint8_t f21 = LoadU8(base, mat_va + 21u);
  const uint8_t f140 = LoadU8(base, mat_va + 140u);
  const uint8_t blend_mode = static_cast<uint8_t>((is_alpha ? 0u : 2u) | (alpha_one ? 0u : 1u));

  RegisteredUi4Texture reg_tex{};
  const uint32_t tex_res_va = LoadBe32(base, mat_va + 12u);
  if (tex_res_va != 0u) {
    DecodedGuestTextureResource dec{};
    RegisterGuestTextureIfNeeded(base, tex_res_va, dec);
    Ui4PassiveBridge::Instance().textures().Resolve(tex_res_va, reg_tex);
  }
  // Verified FH2 TU2 CTypeInfo* globals (mat+4):
  //   0x835FC340 RenderMap_Normal, 0x835FC35C RenderMap_Wrap,
  //   0x835FC388 RenderMap_SignedDistance -> shader_mode = 2 (icons/textured)
  //   0x835FC34C RenderMap_Soft, 0x835FC394 RenderMap_Background / BackgroundSimple -> shader_mode = 4
  //   0x835FC378 RenderMap_Ellipse -> shader_mode = 3
  //   0x835FC36C RenderMap_Line[_FadeLeft|_FadeRight|_FadeLeftRight] -> (f20||f21) ? 0 : 1
  uint8_t shader_mode = 0u;
  if (type_id == 0x835FC340u || type_id == 0x835FC35Cu || type_id == 0x835FC388u) {
    shader_mode = 2u;
  } else if (type_id == 0x835FC34Cu || type_id == 0x835FC394u) {
    shader_mode = 4u;
  } else if (type_id == 0x835FC378u) {
    shader_mode = 3u;
  } else if (type_id == 0x835FC36Cu) {
    shader_mode = (f20 != 0u || f21 != 0u) ? 0u : 1u;
  }

  {
    auto& st = MapCapState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.active) return;
    st.current_shader_mode = shader_mode;
    st.current_blend_mode = blend_mode;
    st.current_type_id = type_id;
    st.current_tex = reg_tex;
    const uint64_t sig = (uint64_t(type_id) << 32) | (uint64_t(is_alpha) << 24) |
                         (uint64_t(alpha_one) << 16) | (uint64_t(f20) << 8) | uint64_t(f21);
    if (st.logged_mats.size() < 32u && st.logged_mats.insert(sig).second) {
      REXLOG_INFO(
          "[UI4_MAP_MAT] type=0x{:08X} a={} a1={} f20={} f21={} f140={} mode={} blend={} tex='{}'",
          type_id, unsigned(is_alpha), unsigned(alpha_one), unsigned(f20), unsigned(f21),
          unsigned(f140), unsigned(shader_mode), unsigned(blend_mode), reg_tex.vfs_path);
    }
  }
}

// Verified FH2 TU2 Navigation::CMapRenderer::DrawPrims (0x8241ED68, [12]).
void ObserveMapDevFlushChunks(PPCContext& ctx, uint8_t* base) {
  const uint32_t chunk_array_va = static_cast<uint32_t>(ctx.r4.u64 >> 32);
  const uint32_t chunk_count = static_cast<uint32_t>(ctx.r4.u64 & 0xFFFFFFFFu);
  if (chunk_count == 0u || chunk_count > 1024u) return;

  uint8_t shader_mode = 0u;
  uint8_t blend_mode = 0u;
  uint32_t type_id = 0u;
  RegisteredUi4Texture reg_tex{};
  {
    auto& st = MapCapState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.active) return;
    shader_mode = st.current_shader_mode;
    blend_mode = st.current_blend_mode;
    type_id = st.current_type_id;
    reg_tex = st.current_tex;
  }

  std::vector<RecordedMapDraw> batch;
  batch.reserve(chunk_count);
  for (uint32_t ci = 0; ci < chunk_count; ++ci) {
    const uint32_t entry_va = chunk_array_va + ci * 28u;
    if (SafeHostPtr(base, entry_va, 28u) == nullptr) break;
    const uint32_t mesh_va = LoadBe32(base, entry_va + 4u);
    if (SafeHostPtr(base, mesh_va, 60u) == nullptr) continue;
    const int32_t base_vtx = static_cast<int32_t>(LoadBe32(base, entry_va + 12u));
    const uint32_t start_idx = LoadBe32(base, entry_va + 16u);
    const uint32_t index_count = (LoadBe32(base, entry_va + 20u) / 3u) * 3u;
    if (index_count == 0u || index_count > kMaxUi4CaptureIndices) continue;
    const float chunk_alpha = LoadBeF32(base, entry_va + 24u);

    const uint32_t ib_obj_va = LoadBe32(base, entry_va + 8u);
    const uint32_t ib_base_va = (ib_obj_va != 0u) ? ib_obj_va : (mesh_va + 20u);
    const uint32_t ib_cpu_va = LoadBe32(base, ib_base_va + 20u);
    const uint8_t* ib_src = SafeHostPtr(base, ib_cpu_va, (start_idx + index_count) * 2u);
    if (ib_src == nullptr) {
      const uint32_t d3d_ib_va = LoadBe32(base, ib_base_va + 0u);
      if (d3d_ib_va != 0u) {
        const uint32_t ib_phys = LoadBe32(base, d3d_ib_va + 24u);
        ib_src = SafePhysPtr(ib_phys, (start_idx + index_count) * 2u);
      }
    }
    if (ib_src == nullptr) continue;

    uint32_t min_idx = 0xFFFFFFFFu;
    uint32_t max_idx = 0u;
    std::vector<uint16_t> raw_idx(index_count);
    for (uint32_t i = 0; i < index_count; ++i) {
      uint16_t be = 0;
      std::memcpy(&be, ib_src + (start_idx + i) * 2u, 2u);
      const uint16_t le = std::byteswap(be);
      raw_idx[i] = le;
      min_idx = std::min<uint32_t>(min_idx, le);
      max_idx = std::max<uint32_t>(max_idx, le);
    }
    if (min_idx > max_idx) continue;
    const int64_t first_vtx = static_cast<int64_t>(base_vtx) + static_cast<int64_t>(min_idx);
    const uint32_t vtx_span = (max_idx - min_idx) + 1u;
    if (first_vtx < 0 || vtx_span == 0u || vtx_span > kMaxUi4CaptureVerts) continue;

    const uint32_t need_vb_bytes = static_cast<uint32_t>(first_vtx + vtx_span) * 24u;
    const uint32_t vb_cpu_va = LoadBe32(base, mesh_va + 16u);
    const uint8_t* vb_src = SafeHostPtr(base, vb_cpu_va, need_vb_bytes);
    if (vb_src == nullptr) {
      const uint32_t d3d_vb_va = LoadBe32(base, mesh_va + 0u);
      if (d3d_vb_va != 0u) {
        const uint32_t vb_phys = LoadBe32(base, d3d_vb_va + 24u) & 0xFFFFFFFCu;
        vb_src = SafePhysPtr(vb_phys, need_vb_bytes);
      }
    }
    if (vb_src == nullptr) continue;

    RecordedMapDraw md{};
    md.shader_mode = shader_mode;
    md.blend_mode = blend_mode;
    md.debug_type_id = type_id;
    md.tex = reg_tex;
    md.chunk_alpha = chunk_alpha;
    md.vertices.resize(vtx_span);
    for (uint32_t v = 0; v < vtx_span; ++v) {
      const uint8_t* sv = vb_src + (static_cast<size_t>(first_vtx) + v) * 24u;
      uint32_t w[6]{};
      std::memcpy(w, sv, 24u);
      for (int j = 0; j < 6; ++j) w[j] = std::byteswap(w[j]);
      auto& dv = md.vertices[v];
      dv.pos[0] = std::bit_cast<float>(w[0]);
      dv.pos[1] = std::bit_cast<float>(w[1]);
      dv.pos[2] = std::bit_cast<float>(w[2]);
      dv.uv[0] = std::bit_cast<float>(w[3]);
      dv.uv[1] = std::bit_cast<float>(w[4]);
      dv.rgba_u32 = ArgbBeToHostRgbaUnorm(w[5]);
    }
    md.indices.resize(index_count);
    for (uint32_t i = 0; i < index_count; ++i) {
      md.indices[i] = static_cast<uint16_t>(raw_idx[i] - min_idx);
    }
    batch.push_back(std::move(md));
  }
  Ui4PassiveBridge::Instance().recorder().RecordMapDraws(std::move(batch));
}

void ObserveMapDevEndBatch(PPCContext& /*ctx*/, uint8_t* /*base*/) {}

bool ObserveMapDevEndRender(PPCContext& /*ctx*/, uint8_t* /*base*/) {
  uint64_t rtt_id = 0u;
  bool was_active = false;
  bool was_elided = false;
  {
    auto& st = MapCapState();
    std::lock_guard<std::mutex> lock(st.mutex);
    was_active = st.active;
    was_elided = st.active && st.elided_pass;
    rtt_id = st.rtt_stable_id;
    st.active = false;
    st.elided_pass = false;
  }
  if (was_active) {
    Ui4PassiveBridge::Instance().recorder().RecordMapPassEnd(rtt_id);
  }
  return was_elided;
}

void ObserveMapRenderer(PPCContext& ctx, uint8_t* base) {
  if (ctx.r4.s32 != 0) return;
  // Verified FH2 TU2 CUIMapRenderer (vt 0x8204FF68, Render=0x82789198):
  // +116..+120 vector<MapViewEntry*>, +132 u8 updated.
  const uint32_t self_va = ctx.r3.u32;
  const uint32_t begin_va = LoadBe32(base, self_va + 116u);
  const uint32_t end_va = LoadBe32(base, self_va + 120u);
  if (end_va > begin_va && (end_va - begin_va) <= 64u) {
    for (uint32_t it = begin_va; it < end_va; it += 4u) {
      const uint32_t entry_va = LoadBe32(base, it);
      if (SafeHostPtr(base, entry_va, 40u) == nullptr) continue;
      const uint32_t mr_va = LoadBe32(base, entry_va + 32u);
      if (SafeHostPtr(base, mr_va, 12u) == nullptr || LoadBe32(base, mr_va + 4u) == 0u) continue;
      if (LoadU8(base, entry_va + 28u) == 0u || LoadU8(base, entry_va + 29u) == 0u) continue;
      RecordedCustomDraw c{};
      c.opcode = SHIFT_UI4_CMD_CUSTOM_MAP;
      c.handle = LoadBe32(base, entry_va + 0u);
      c.use_material_vp = LoadU8(base, entry_va + 28u);
      c.label = "CUIMapRenderer";
      c.viewport[0] = static_cast<float>(LoadBe32(base, entry_va + 4u));
      c.viewport[1] = static_cast<float>(LoadBe32(base, entry_va + 8u));
      c.viewport[2] = static_cast<float>(LoadBe32(base, entry_va + 12u));
      c.viewport[3] = static_cast<float>(LoadBe32(base, entry_va + 16u));
      c.viewport[4] = LoadBeF32(base, entry_va + 20u);
      c.viewport[5] = LoadBeF32(base, entry_va + 24u);
      std::memcpy(c.rect, c.viewport, sizeof(c.rect));
      const uint32_t owner_va = LoadBe32(base, mr_va + 8u);
      if (SafeHostPtr(base, owner_va, 24u) != nullptr) {
        c.rtt_stable_id = LoadBe32(base, owner_va + 20u);
        auto& st = MapCapState();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.last_observed_rtt_id = c.rtt_stable_id;
      }
      const uint32_t cam_va = LoadBe32(base, entry_va + 36u);
      if (SafeHostPtr(base, cam_va, 336u) != nullptr) {
        c.focus_xyz[0] = LoadBeF32(base, cam_va + 16u);
        c.focus_xyz[1] = LoadBeF32(base, cam_va + 20u);
        c.focus_xyz[2] = LoadBeF32(base, cam_va + 24u);
        c.fov = LoadBeF32(base, cam_va + 52u);
        c.near_z = LoadBeF32(base, cam_va + 64u);
        c.far_z = LoadBeF32(base, cam_va + 68u);
        DecodeBigEndianMat44(SafeHostPtr(base, cam_va + 144u, 64u), 64u, c.view_mat);
        DecodeBigEndianMat44(SafeHostPtr(base, cam_va + 208u, 64u), 64u, c.proj_mat);
        DecodeBigEndianMat44(SafeHostPtr(base, cam_va + 272u, 64u), 64u, c.view_proj_mat);
      }
      Ui4PassiveBridge::Instance().recorder().RecordCustomDetailed(c);
    }
  }
}

void ObserveMovieRenderer(PPCContext& ctx, uint8_t* base) {
  // Verified FH2 TU2 CUIMovieRenderer (vt 0x820501B4, [3]=0x82786778):
  // +16 CMovieRenderer* (+4 -> sub_823F5B88, +8..+12 movie tex vec,
  // CMovieTexture+96 = CWMVMovie -> +100 player, +112 path, +156 frame count).
  if (HasObservedWmvRgba()) return;
  const uint32_t self_va = ctx.r3.u32;
  RecordedCustomDraw c{};
  c.opcode = SHIFT_UI4_CMD_CUSTOM_MOVIE;
  c.handle = self_va;
  c.label = "wmv_movie";
  const uint32_t paths_begin = LoadBe32(base, self_va + 20u);
  const uint32_t paths_end = LoadBe32(base, self_va + 24u);
  if (paths_end > paths_begin && (paths_end - paths_begin) <= 32u * 16u) {
    std::string movie_path;
    if (ReadGuestMsvcString(base, paths_begin, movie_path, 256u) && !movie_path.empty()) {
      c.label = movie_path;
    }
  }
  const uint32_t mr_va = LoadBe32(base, self_va + 16u);
  if (SafeHostPtr(base, mr_va, 16u) != nullptr) {
    const uint32_t vec_begin = LoadBe32(base, mr_va + 8u);
    const uint32_t vec_end = LoadBe32(base, mr_va + 12u);
    if (vec_end > vec_begin && (vec_end - vec_begin) <= 64u) {
      const uint32_t slot_val = LoadBe32(base, vec_begin);
      uint32_t tex_va = 0u;
      if (SafeHostPtr(base, slot_val, 4u) != nullptr) {
        const uint32_t deref = LoadBe32(base, slot_val);
        if (SafeHostPtr(base, deref, 160u) != nullptr) tex_va = deref;
      }
      if (tex_va == 0u && SafeHostPtr(base, slot_val, 160u) != nullptr) tex_va = slot_val;
      if (tex_va != 0u) {
        c.rtt_stable_id = tex_va;
        c.movie_playing = (LoadBe32(base, tex_va + 100u) != 0u) ? 1u : 0u;
        c.movie_frame_index = LoadBe32(base, tex_va + 156u);
        std::string wmv_path;
        if (ReadGuestMsvcString(base, tex_va + 112u, wmv_path, 256u) && !wmv_path.empty()) {
          c.label = wmv_path;
        }
      }
    }
  }
  if (c.movie_frame_index == 0u) {
    uint32_t obs_frames = 0u;
    std::string obs_path;
    if (TryGetObservedWmvFrames(c.label, obs_frames, obs_path) && obs_frames > 0u) {
      c.movie_playing = 1u;
      c.movie_frame_index = obs_frames;
      if ((c.label.empty() || c.label == "wmv_movie") && !obs_path.empty()) c.label = obs_path;
    }
  }
  Ui4PassiveBridge::Instance().recorder().RecordCustomDetailed(c);
}

// ============================================================================
// Slice 6 — CCarThumbnailManager / CThumbnailShotTask / RenderViewToTexture
// ============================================================================

void ObservePresentationRtt(PPCContext& ctx, uint8_t* base) {
  // Verified FH2 TU2 CUI4PresentationRenderer::RenderViewToTexture (0x827D4A78, [19]):
  // r3=this (+12..+16 vector<PresentationView>, 128B stride), r4=view_id,
  // r5=CResourcePtr<CTexture>* target, r6=CResourcePtr<CTexture>* mask.
  const uint32_t self_va = ctx.r3.u32;
  const uint32_t view_id = ctx.r4.u32;
  RecordedCustomDraw c{};
  c.opcode = SHIFT_UI4_CMD_CUSTOM_PRESENT;
  c.handle = view_id;
  c.label = "CUI4PresentationRenderer";
  if (SafeHostPtr(base, ctx.r5.u32, 4u) != nullptr) {
    c.rtt_stable_id = LoadBe32(base, ctx.r5.u32);
  }
  if (SafeHostPtr(base, ctx.r6.u32, 4u) != nullptr) {
    c.mask_tex_id = LoadBe32(base, ctx.r6.u32);
  }
  const uint32_t begin_va = LoadBe32(base, self_va + 12u);
  const uint32_t end_va = LoadBe32(base, self_va + 16u);
  if (end_va > begin_va && (end_va - begin_va) <= 128u * 16u) {
    for (uint32_t v = begin_va; v < end_va; v += 128u) {
      if (SafeHostPtr(base, v, 128u) == nullptr) break;
      if (LoadBe32(base, v + 92u) != view_id) continue;
      c.lighting_preset_id = LoadBe32(base, v + 8u);
      DecodeBigEndianMat44(SafeHostPtr(base, v + 16u, 64u), 64u, c.view_mat);
      c.fov = LoadBeF32(base, v + 80u);
      c.near_z = LoadBeF32(base, v + 84u);
      c.far_z = LoadBeF32(base, v + 88u);
      c.viewport[0] = static_cast<float>(LoadBe32(base, v + 96u));
      c.viewport[1] = static_cast<float>(LoadBe32(base, v + 100u));
      c.viewport[2] = static_cast<float>(LoadBe32(base, v + 104u));
      c.viewport[3] = static_cast<float>(LoadBe32(base, v + 108u));
      c.viewport[4] = LoadBeF32(base, v + 112u);
      c.viewport[5] = LoadBeF32(base, v + 116u);
      std::memcpy(c.rect, c.viewport, sizeof(c.rect));
      break;
    }
  }
  c.rotate_90 = static_cast<uint8_t>((ctx.r9.u32 >> 24) & 0xFFu);
  Ui4PassiveBridge::Instance().recorder().RecordCustomDetailed(c);
}

void ObserveThumbnailShotStart(PPCContext& ctx, uint8_t* base) {
  // Verified FH2 TU2 CThumbnailShotTask::Start (0x82528CA0 -> 0x82528BE0):
  // task+8 = CCarThumbnailManager*, task+92 = mode (2 -> UIThumbnail 302 288x160
  // fov=17.5, else UIThumBig 303 608x288 fov=20.0), task+96 = u8 flag.
  const uint32_t task_va = ctx.r3.u32;
  const uint32_t gen_va = LoadBe32(base, task_va + 8u);
  const uint32_t mode = LoadBe32(base, task_va + 92u);
  const uint8_t flag = LoadU8(base, task_va + 96u);
  const bool is_small = (mode == 2u);
  const uint32_t track = is_small ? 302u : 303u;
  RecordedCustomDraw c{};
  c.opcode = SHIFT_UI4_CMD_OFFSCREEN_RTT;
  c.mode_or_track = track;
  c.handle = gen_va;
  c.label = is_small ? "UIThumbnail" : "UIThumBig";
  c.viewport[2] = is_small ? 288.0f : 608.0f;
  c.viewport[3] = is_small ? 160.0f : 288.0f;
  c.rect[2] = c.viewport[2];
  c.rect[3] = c.viewport[3];
  c.fov = is_small ? 17.5f : 20.0f;
  REXLOG_INFO("[UI4_THUMB_SHOT] mode={} track={} gen=0x{:08X} flag={}", mode, track, gen_va,
              static_cast<uint32_t>(flag));
  Ui4PassiveBridge::Instance().recorder().RecordCustomDetailed(c);
}

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
bool TryExecuteNativeThumbnailRtt(PPCContext& ctx, uint8_t* base) {
  const uint32_t self_va = ctx.r3.u32;
  const uint32_t view_id = ctx.r4.u32;
  const uint32_t r5_va = ctx.r5.u32;
  const uint32_t dst_w = static_cast<uint32_t>(ctx.r7.u64 >> 32);
  const uint32_t dst_h = static_cast<uint32_t>(ctx.r7.u64 & 0xFFFFFFFFu);
  const uint32_t dst_y = static_cast<uint32_t>(ctx.r8.u64 >> 32);
  const uint32_t dst_x = static_cast<uint32_t>(ctx.r8.u64 & 0xFFFFFFFFu);
  const bool rot90 = ((ctx.r9.u32 >> 24) & 0xFFu) != 0u;
  const uint8_t ready_flag = static_cast<uint8_t>(ctx.r10.u32 & 0xFFu);
  const uint32_t cb_fn = LoadBe32(base, ctx.r1.u32 + 84u);
  const uint32_t cb_ctx = LoadBe32(base, ctx.r1.u32 + 92u);

  const uint32_t gen_va = LoadBe32(base, ftb::kGuestThumbnailManagerPtrAddr);
  if (gen_va < 0x10000u || SafeHostPtr(base, gen_va, 124u) == nullptr) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR missing CCarThumbnailManager ptr");
    return false;
  }
  const uint32_t car_va = LoadBe32(base, gen_va + ftb::kThumbGenCarOfs);
  const uint32_t sc_mgr_va = LoadBe32(base, gen_va + ftb::kThumbGenSceneMgrOfs);
  if (car_va < 0x10000u || SafeHostPtr(base, car_va, 2612u) == nullptr) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR invalid CPresentationCar* gen+112=0x{:08X}", car_va);
    return false;
  }
  std::string track_name;
  if (sc_mgr_va >= 0x10000u) {
    (void)ReadGuestMsvcString(base, sc_mgr_va + ftb::kPresSceneTrackNameOfs, track_name, 64u);
  }
  uint32_t track_id = ftb::ResolveThumbnailStudioTrackId(track_name);
  if (track_id == 0u) track_id = (dst_w >= 400u) ? 303u : 302u;

  const uint32_t rtt_res_va = (SafeHostPtr(base, r5_va, 4u) != nullptr) ? LoadBe32(base, r5_va) : 0u;
  if (rtt_res_va < 0x10000u || SafeHostPtr(base, rtt_res_va, 172u) == nullptr) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR invalid rtt CTextureResource* 0x{:08X}", rtt_res_va);
    return false;
  }
  const uint32_t tex_w = LoadBe32(base, rtt_res_va + 120u);
  const uint32_t tex_h = LoadBe32(base, rtt_res_va + 124u);
  const uint32_t ctex_va = LoadBe32(base, rtt_res_va + 168u);
  const uint32_t d3d_tex_va =
      (ctex_va >= 0x10000u && SafeHostPtr(base, ctex_va, 40u) != nullptr) ? LoadBe32(base, ctex_va + 4u) : 0u;
  if (d3d_tex_va < 0x10000u || SafeHostPtr(base, d3d_tex_va, 52u) == nullptr) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR invalid D3DTexture* ctex=0x{:08X}", ctex_va);
    return false;
  }
  uint32_t fetch[6]{};
  for (uint32_t i = 0u; i < 6u; ++i) fetch[i] = LoadBe32(base, d3d_tex_va + 28u + i * 4u);
  GuestTiledRgba8Info tiled{};
  if (!ParseGuestTiledRgba8Fetch(fetch, tex_w, tex_h, tiled)) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR unsupported fetch tex={}x{} f=[{:08X},{:08X},{:08X},{:08X}]",
                 tex_w, tex_h, fetch[0], fetch[1], fetch[2], fetch[3]);
    return false;
  }

  ShiftCarThumbnailDesc desc{};
  desc.struct_size = sizeof(desc);
  desc.track_id = track_id;
  desc.width = dst_w;
  desc.height = dst_h;
  desc.car_id = static_cast<int32_t>(LoadBe32(base, car_va + ftb::kPresCarIdOfs));
  desc.stable_id = static_cast<uint64_t>(car_va);
  std::string car_media;
  if (ReadGuestMsvcString(base, car_va + ftb::kPresCarMediaNameOfs, car_media, 63u)) {
    const size_t n = std::min(car_media.size(), sizeof(desc.media_name) - 1u);
    std::memcpy(desc.media_name, car_media.data(), n);
    desc.media_name[n] = '\0';
  }
  const uint32_t liv_va = LoadBe32(base, car_va + ftb::kPresCarLiveryResOfs);
  const uint32_t ld_va = (liv_va >= 0x10000u && SafeHostPtr(base, liv_va, 152u) != nullptr)
                             ? LoadBe32(base, liv_va + 148u)
                             : 0u;
  const uint32_t br_va = (ld_va >= 0x10000u && SafeHostPtr(base, ld_va, 60u) != nullptr)
                             ? LoadBe32(base, ld_va + 56u)
                             : 0u;
  if (br_va >= 0x10000u && SafeHostPtr(base, br_va, 40u) != nullptr) {
    if (LoadU8(base, br_va + 8u) != 0u) {
      const uint32_t argb = LoadBe32(base, br_va + 12u);
      desc.has_paint_override = 1u;
      desc.paint_rgb[0] = float((argb >> 16u) & 0xFFu) / 255.0f;
      desc.paint_rgb[1] = float((argb >> 8u) & 0xFFu) / 255.0f;
      desc.paint_rgb[2] = float(argb & 0xFFu) / 255.0f;
    }
    if (LoadU8(base, br_va + 9u) != 0u) {
      const uint32_t sargb = LoadBe32(base, br_va + 16u);
      desc.has_stripe_override = 2u;
      desc.stripe_rgb[0] = float((sargb >> 16u) & 0xFFu) / 255.0f;
      desc.stripe_rgb[1] = float((sargb >> 8u) & 0xFFu) / 255.0f;
      desc.stripe_rgb[2] = float(sargb & 0xFFu) / 255.0f;
    }
    const uint32_t fin = LoadBe32(base, br_va + 36u);
    desc.paint_finish = (fin == 1u) ? 1u : ((fin == 3u) ? 2u : 0u);
  }
  const uint32_t vbeg = LoadBe32(base, self_va + 12u);
  const uint32_t vend = LoadBe32(base, self_va + 16u);
  if (vend > vbeg && (vend - vbeg) <= 128u * 16u) {
    for (uint32_t v = vbeg; v < vend; v += 128u) {
      if (SafeHostPtr(base, v, 128u) == nullptr) break;
      if (LoadBe32(base, v + 92u) != view_id) continue;
      desc.has_view_mat =
          DecodeBigEndianMat44(SafeHostPtr(base, v + 16u, 64u), 64u, desc.view_mat_guest) ? 1u
                                                                                           : 0u;
      desc.fov_deg = LoadBeF32(base, v + 80u);
      desc.near_z = LoadBeF32(base, v + 84u);
      desc.far_z = LoadBeF32(base, v + 88u);
      break;
    }
  }

  std::vector<uint8_t> rgba;
  std::string err;
  if (!ftb::RenderNativeCarThumbnailRgba(desc, rgba, &err)) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR render failed view={} track={} car={}: {}", view_id,
                 track_id, desc.media_name, err);
    return false;
  }
  auto* ks = rex::system::kernel_state();
  auto* mem = ks ? ks->memory() : nullptr;
  uint8_t* phys_dst = mem ? mem->TranslatePhysical<uint8_t*>(tiled.phys_addr) : nullptr;
  if (!phys_dst || !PackRgba8IntoGuestTiledTexture(tiled, phys_dst, tiled.layout_bytes, rgba.data(),
                                                   dst_w, dst_h, dst_x, dst_y, rot90,
                                                   (dst_x == 0u && dst_y == 0u))) {
    REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR tiled writeback failed view={} phys=0x{:08X} {}x{}",
                 view_id, tiled.phys_addr, tex_w, tex_h);
    return false;
  }
  mem->TriggerPhysicalMemoryCallbacks(rex::thread::global_critical_region::AcquireDirect(),
                                      0xA0000000u + tiled.phys_addr, tiled.layout_bytes, true,
                                      false);
  if (uint8_t* ready_ptr = const_cast<uint8_t*>(SafeHostPtr(base, ctex_va + 38u, 1u))) {
    *ready_ptr = ready_flag;
  }
  REXLOG_INFO(
      "[UI4_THUMB_NATIVE] view={} track={} car={} id={} {}x{} -> ({},{}) rot90={} phys=0x{:08X} "
      "pitch={} bytes={}",
      view_id, track_id, desc.media_name, desc.car_id, dst_w, dst_h, dst_x, dst_y,
      rot90 ? 1u : 0u, tiled.phys_addr, tiled.pitch, tiled.layout_bytes);

  const uint32_t cb_obj = LoadBe32(base, self_va + 4u);
  if (cb_obj >= 0x10000u && SafeHostPtr(base, cb_obj, 4u) != nullptr) {
    const uint32_t vt = LoadBe32(base, cb_obj);
    const uint32_t fn = (vt >= 0x10000u && SafeHostPtr(base, vt, 216u) != nullptr)
                            ? LoadBe32(base, vt + 212u)
                            : 0u;
    if (fn >= 0x82000000u && ks && ks->function_dispatcher()) {
      if (::PPCFunc* guest_fn = ks->function_dispatcher()->GetFunction(fn)) {
        const PPCContext saved = ctx;
        ctx.r3.u64 = cb_obj;
        ctx.r4.u64 = 0u;
        ctx.r5.u64 = cb_fn;
        ctx.r6.u64 = cb_ctx;
        guest_fn(ctx, base);
        ctx = saved;
      }
    }
  }
  return true;
}
#endif

// ============================================================================
// Slice 4 — CSimpleModelRenderer::Draw (vt 0x82001954 [12] = 0x82DD4430)
// ============================================================================

uint32_t CallGuestU32Ret0(PPCContext& ctx, uint8_t* base, uint32_t obj_va, uint32_t vt_byte_ofs) {
  if (SafeHostPtr(base, obj_va, 4u) == nullptr) return 0u;
  const uint32_t vt = LoadBe32(base, obj_va);
  if (SafeHostPtr(base, vt, vt_byte_ofs + 4u) == nullptr) return 0u;
  const uint32_t fn = LoadBe32(base, vt + vt_byte_ofs);
  if (fn < 0x82000000u) return 0u;
  auto* ks = rex::system::kernel_state();
  auto* disp = ks ? ks->function_dispatcher() : nullptr;
  if (disp == nullptr) return 0u;
  ::PPCFunc* guest_fn = disp->GetFunction(fn);
  if (guest_fn == nullptr) return 0u;
  const PPCContext saved = ctx;
  ctx.r3.u64 = obj_va;
  guest_fn(ctx, base);
  const uint32_t ret = ctx.r3.u32;
  ctx = saved;
  return ret;
}

uint32_t CallGuestU32Ret1(PPCContext& ctx, uint8_t* base, uint32_t obj_va, uint32_t vt_byte_ofs,
                          uint32_t arg0) {
  if (SafeHostPtr(base, obj_va, 4u) == nullptr) return 0u;
  const uint32_t vt = LoadBe32(base, obj_va);
  if (SafeHostPtr(base, vt, vt_byte_ofs + 4u) == nullptr) return 0u;
  const uint32_t fn = LoadBe32(base, vt + vt_byte_ofs);
  if (fn < 0x82000000u) return 0u;
  auto* ks = rex::system::kernel_state();
  auto* disp = ks ? ks->function_dispatcher() : nullptr;
  if (disp == nullptr) return 0u;
  ::PPCFunc* guest_fn = disp->GetFunction(fn);
  if (guest_fn == nullptr) return 0u;
  const PPCContext saved = ctx;
  ctx.r3.u64 = obj_va;
  ctx.r4.u64 = arg0;
  guest_fn(ctx, base);
  const uint32_t ret = ctx.r3.u32;
  ctx = saved;
  return ret;
}

void ObserveSimpleModelDraw(PPCContext& ctx, uint8_t* base) {
  const uint32_t self_va = ctx.r3.u32;
  const bool fit_to_bounds = (ctx.r4.u32 & 0xFFu) != 0u;
  if (SafeHostPtr(base, self_va, 368u) == nullptr) return;
  const uint32_t model_va = LoadBe32(base, self_va + 72u);
  if (SafeHostPtr(base, model_va, 288u) == nullptr) return;
  // Verified FH2 TU2 ready check in sub_82DD4430: +40 == 6 || (+40 == 4 && +41 == 4).
  const uint8_t s40 = LoadU8(base, model_va + 40u);
  const uint8_t s41 = LoadU8(base, model_va + 41u);
  if (!(s40 == 6u || (s40 == 4u && s41 == 4u))) return;

  SimpleModelTransformParams tp{};
  if (!DecodeBigEndianMat44(SafeHostPtr(base, self_va + 128u, 64u), 64u, tp.world) ||
      !DecodeBigEndianMat44(SafeHostPtr(base, self_va + 192u, 64u), 64u, tp.view) ||
      !DecodeBigEndianMat44(SafeHostPtr(base, self_va + 256u, 64u), 64u, tp.proj)) {
    return;
  }
  for (uint32_t i = 0u; i < 3u; ++i) {
    tp.fit_scale[i] = LoadBeF32(base, self_va + 112u + i * 4u);
    tp.aabb_min[i] = LoadBeF32(base, model_va + 256u + i * 4u);
    tp.aabb_max[i] = LoadBeF32(base, model_va + 272u + i * 4u);
  }
  tp.fit_to_bounds = fit_to_bounds;
  tp.vp_w = 1280.0f;
  tp.vp_h = 720.0f;

  float wvp[16]{};
  ComputeSimpleModelWvp(tp, wvp);

  float diffuse_color[4]{1.0f, 1.0f, 1.0f, 1.0f};
  UnpackGuestArgbBeToRgba(LoadBe32(base, self_va + 76u), diffuse_color);
  const float diffuse_weight = LoadBeF32(base, self_va + 80u);
  const float global_alpha = LoadBeF32(base, self_va + 84u);
  float ambient_color[4]{0.0f, 0.0f, 0.0f, 0.0f};
  if (LoadU8(base, self_va + 352u) != 0u) {
    UnpackGuestArgbBeToRgba(LoadBe32(base, self_va + 356u), ambient_color);
  }

  const uint32_t mesh_list_va = model_va + 112u;
  const uint32_t mesh_count = CallGuestU32Ret0(ctx, base, mesh_list_va, 8u);
  if (mesh_count == 0u || mesh_count > 256u) return;

  for (uint32_t mi = 0u; mi < mesh_count; ++mi) {
    const uint32_t mesh_va = CallGuestU32Ret1(ctx, base, mesh_list_va, 16u, mi);
    if (SafeHostPtr(base, mesh_va, 120u) == nullptr) continue;
    if (LoadU8(base, mesh_va + 112u) == 0u) continue;
    const uint32_t d3d_vb_va = LoadBe32(base, mesh_va + 32u);
    const uint32_t vb_stride = LoadU8(base, mesh_va + 39u);
    if (SafeHostPtr(base, d3d_vb_va, 32u) == nullptr || vb_stride < 12u) continue;
    const uint32_t vb_phys = LoadBe32(base, d3d_vb_va + 24u) & 0xFFFFFFFCu;
    const uint32_t vb_buf_bytes = (LoadBe32(base, d3d_vb_va + 28u) & 0x00FFFFFFu) * 4u;

    const uint32_t subset_count = CallGuestU32Ret0(ctx, base, mesh_va, 12u);
    if (subset_count == 0u || subset_count > 256u) continue;
    for (uint32_t si = 0u; si < subset_count; ++si) {
      const uint32_t subset_va = CallGuestU32Ret1(ctx, base, mesh_va, 20u, si);
      if (SafeHostPtr(base, subset_va, 136u) == nullptr) continue;
      const uint32_t d3d_ib_va = LoadBe32(base, subset_va + 96u);
      const uint32_t prim_type = LoadBe32(base, subset_va + 36u);
      const uint32_t index_count = LoadBe32(base, subset_va + 100u);
      if (d3d_ib_va == 0u || index_count < 3u) continue;

      std::vector<uint8_t> ib_le;
      bool idx32 = false;
      uint32_t max_idx = 0u;
      if (!DecodeGuestIbIndicesBeToLe(base, d3d_ib_va, index_count, ib_le, idx32, max_idx,
                                      /*ignore_prim_reset=*/true, /*max_indices=*/524288u)) {
        continue;
      }
      const size_t need_vb_bytes = static_cast<size_t>(max_idx + 1u) * vb_stride;
      if ((vb_buf_bytes != 0u && need_vb_bytes > vb_buf_bytes) || need_vb_bytes > 0xFFFFFFFFu) {
        continue;
      }
      const uint8_t* vb_src = SafePhysPtr(vb_phys, static_cast<uint32_t>(need_vb_bytes));
      if (vb_src == nullptr) continue;

      std::vector<uint8_t> out_vb;
      uint32_t out_vtx_count = 0u;
      if (!ExpandSimpleModelIndexedToOverlay32(vb_src, need_vb_bytes, vb_stride, ib_le.data(),
                                               index_count, idx32, prim_type, out_vb,
                                               out_vtx_count)) {
        continue;
      }

      RecordedOverlayDraw draw{};
      draw.prim_type = "quad";
      std::memcpy(draw.transform, wvp, sizeof(wvp));
      draw.uv_scale[0] = 1.0f;
      draw.uv_scale[1] = 1.0f;
      draw.uv_offset[0] = 0.0f;
      draw.uv_offset[1] = 0.0f;
      std::memcpy(draw.diffuse_color, diffuse_color, sizeof(diffuse_color));
      std::memcpy(draw.ambient_color, ambient_color, sizeof(ambient_color));
      draw.diffuse_weight = diffuse_weight;
      draw.override_alpha = 1.0f;
      draw.override_alpha_weight = 0.0f;
      draw.global_alpha = global_alpha;

      const uint32_t tex_res_va = LoadBe32(base, subset_va + 128u);
      if (tex_res_va != 0u) {
        DecodedGuestTextureResource dec{};
        RegisterGuestTextureIfNeeded(base, tex_res_va, dec);
        if (Ui4PassiveBridge::Instance().textures().Resolve(tex_res_va, draw.tex)) {
          draw.texture_weight = 1.0f;
        }
      } else {
        draw.texture_weight = 0.0f;
      }

      draw.rs.alpha_blend_enable = 1u;
      draw.rs.src_blend = 6u;
      draw.rs.dst_blend = 7u;
      draw.rs.blend_op = 1u;
      draw.rs.cull_mode = 1u;
      draw.rs.z_enable = 0u;
      draw.rs.z_write_enable = 0u;
      draw.rs.viewport[0] = 0.0f;
      draw.rs.viewport[1] = 0.0f;
      draw.rs.viewport[2] = 1280.0f;
      draw.rs.viewport[3] = 720.0f;
      draw.rs.viewport[4] = 0.0f;
      draw.rs.viewport[5] = 1.0f;
      draw.vertex_count = out_vtx_count;
      draw.vertex_bytes = std::move(out_vb);

      Ui4PassiveBridge::Instance().recorder().OverlayDraw(draw);
    }
  }
}

// ============================================================================
// Slice 5 — CLiveryRenderManager (vt 0x8223E394) / ILiveryVisitor (0x8223E04C)
// ============================================================================

struct NativeLiveryCaptureState {
  uint32_t job_va = 0u;
  float view_proj[16]{};
  std::vector<LiveryLeafDraw> leaves;
  uint32_t visited_leaves = 0u;
  uint32_t skipped_leaves = 0u;
};

struct CachedLiveryBase {
  uint32_t phys = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  std::vector<float> linear_rgba;
};

thread_local NativeLiveryCaptureState* g_native_livery_capture = nullptr;
std::mutex g_native_livery_mutex;
CachedLiveryBase g_cached_livery_base;

void MulMat44RowMajor(const float a[16], const float b[16], float out[16]) noexcept {
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] +
                       a[r * 4 + 2] * b[2 * 4 + c] + a[r * 4 + 3] * b[3 * 4 + c];
    }
  }
}

void IdentityMat44(float out[16]) noexcept {
  std::memset(out, 0, sizeof(float) * 16u);
  out[0] = out[5] = out[10] = out[15] = 1.0f;
}

constexpr uint32_t kLiveryMgrLockGlobalVa = 0x835DA944u;
constexpr uint32_t kLiverySideViewVec1Va = 0x82000F10u;
constexpr uint32_t kLiverySideViewVec2Va = 0x8204FFD0u;
constexpr uint32_t kLiverySideViewVec3Va = 0x8205B730u;
constexpr uint32_t kLiverySkipMeshNameVa = 0x8223DF78u;  // "photo corners"

bool HandleNativeLiveryVisitLeaf(PPCContext& ctx, uint8_t* base) {
  NativeLiveryCaptureState* cap = g_native_livery_capture;
  if (!cap) return false;
  const uint32_t job_va = ctx.r3.u32 - 4u;
  const uint32_t node_res_ptr = ctx.r4.u32;
  if (SafeHostPtr(base, node_res_ptr, 4u) == nullptr) return true;
  const uint32_t node_va = LoadBe32(base, node_res_ptr);
  if (node_va < 0x10000u || SafeHostPtr(base, node_va, 120u) == nullptr) return true;
  if (LoadU8(base, node_va + 116u) == 0u) return true;
  if (LoadU8(base, job_va + 704u) != 0u &&
      (CallGuestU32Ret0(ctx, base, node_va, 108u) & 0xFFu) == 0u) {
    return true;
  }

  ++cap->visited_leaves;
  const PPCContext saved = ctx;
  const uint32_t scratch_ea = (ctx.r1.u32 - 256u) & ~0xFu;
  ctx.r1.u32 = scratch_ea - 64u;
  auto* scratch_ptr = const_cast<uint8_t*>(SafeHostPtr(base, scratch_ea, 192u));
  if (!scratch_ptr) {
    ctx = saved;
    ++cap->skipped_leaves;
    return true;
  }
  std::memset(scratch_ptr, 0, 192u);

  float local_mat[16]{};
  IdentityMat44(local_mat);
  if (const uint32_t vt = LoadBe32(base, node_va); SafeHostPtr(base, vt, 136u) != nullptr) {
    const uint32_t mat_fn = LoadBe32(base, vt + 132u);
    auto* ks = rex::system::kernel_state();
    auto* disp = ks ? ks->function_dispatcher() : nullptr;
    if (disp && mat_fn >= 0x82000000u) {
      if (::PPCFunc* fn = disp->GetFunction(mat_fn)) {
        ctx.r3.u64 = scratch_ea;
        ctx.r4.u64 = node_va;
        fn(ctx, base);
        DecodeBigEndianMat44(scratch_ptr, 64u, local_mat);
      }
    }
  }

  float stack_mat[16]{};
  IdentityMat44(stack_mat);
  if (LoadBe32(base, job_va + 628u) != 0u) {
    ctx.r3.u64 = job_va + 612u;
    __imp__sub_82E18B78(ctx, base);
    if (const uint8_t* sp = SafeHostPtr(base, ctx.r3.u32, 64u)) {
      DecodeBigEndianMat44(sp, 64u, stack_mat);
    }
  }
  float mv[16]{};
  float mvp[16]{};
  MulMat44RowMajor(local_mat, stack_mat, mv);
  MulMat44RowMajor(mv, cap->view_proj, mvp);

  const uint32_t argb = CallGuestU32Ret0(ctx, base, node_va, 76u);
  const float color_lin[4] = {
      LiverySrgbToLinear(float((argb >> 16) & 0xFFu) / 255.0f),
      LiverySrgbToLinear(float((argb >> 8) & 0xFFu) / 255.0f),
      LiverySrgbToLinear(float(argb & 0xFFu) / 255.0f),
      float((argb >> 24) & 0xFFu) / 255.0f,
  };

  const uint32_t shape_ptr_ea = scratch_ea + 64u;
  const uint32_t model_ptr_ea = scratch_ea + 72u;
  ctx.r3.u64 = shape_ptr_ea;
  ctx.r4.u64 = node_va;
  __imp__sub_82E22BD8(ctx, base);
  const uint32_t shape_va = LoadBe32(base, shape_ptr_ea);
  std::string skip_mesh_name;
  if (shape_va >= 0x10000u && SafeHostPtr(base, shape_va, 8u) != nullptr &&
      LoadBe32(base, shape_va + 4u) != 0u) {
    if (auto* mp = const_cast<uint8_t*>(SafeHostPtr(base, model_ptr_ea, 4u))) {
      std::memset(mp, 0, 4u);
    }
    ctx.r3.u64 = model_ptr_ea;
    ctx.r4.u64 = shape_va + 4u;
    __imp__sub_82F0DF18(ctx, base);
    const uint32_t model_va = LoadBe32(base, model_ptr_ea);
    if (model_va >= 0x10000u && SafeHostPtr(base, model_va, 128u) != nullptr) {
      const uint32_t mesh_list_va = model_va + 112u;
      const uint32_t mesh_count = CallGuestU32Ret0(ctx, base, mesh_list_va, 8u);
      ReadGuestCString(base, kLiverySkipMeshNameVa, skip_mesh_name, 64u);
      for (uint32_t mi = 0u; mi < std::min(mesh_count, 64u); ++mi) {
        const uint32_t mesh_va = CallGuestU32Ret1(ctx, base, mesh_list_va, 16u, mi);
        if (SafeHostPtr(base, mesh_va, 120u) == nullptr) continue;
        std::string mesh_name;
        const bool has_name =
            ReadGuestMsvcString(base, mesh_va + 4u, mesh_name, 64u) && !mesh_name.empty();
        if (!skip_mesh_name.empty() && has_name && mesh_name == skip_mesh_name) {
          continue;
        }
        const uint32_t d3d_vb_va = LoadBe32(base, mesh_va + 32u);
        const uint32_t vb_stride = LoadU8(base, mesh_va + 39u);
        if (SafeHostPtr(base, d3d_vb_va, 32u) == nullptr || vb_stride < 12u) continue;
        const uint32_t vb_phys = LoadBe32(base, d3d_vb_va + 24u) & 0xFFFFFFFCu;
        const uint32_t vb_buf_bytes = (LoadBe32(base, d3d_vb_va + 28u) & 0x00FFFFFFu) * 4u;
        const uint32_t subset_count = CallGuestU32Ret0(ctx, base, mesh_va, 12u);
        for (uint32_t si = 0u; si < std::min(subset_count, 64u); ++si) {
          const uint32_t subset_va = CallGuestU32Ret1(ctx, base, mesh_va, 20u, si);
          if (SafeHostPtr(base, subset_va, 136u) == nullptr) continue;
          const uint32_t d3d_ib_va = LoadBe32(base, subset_va + 96u);
          const uint32_t prim_type = LoadBe32(base, subset_va + 36u);
          const uint32_t index_count = LoadBe32(base, subset_va + 100u);
          if (d3d_ib_va == 0u || index_count < 3u) continue;
          std::vector<uint8_t> ib_le;
          bool idx32 = false;
          uint32_t max_idx = 0u;
          if (!DecodeGuestIbIndicesBeToLe(base, d3d_ib_va, index_count, ib_le, idx32, max_idx,
                                          /*ignore_prim_reset=*/true, /*max_indices=*/262144u)) {
            ++cap->skipped_leaves;
            continue;
          }
          const size_t need_vb = size_t(max_idx + 1u) * vb_stride;
          if ((vb_buf_bytes != 0u && need_vb > vb_buf_bytes) || need_vb > 0xFFFFFFFFu) {
            ++cap->skipped_leaves;
            continue;
          }
          const uint8_t* vb_src = SafePhysPtr(vb_phys, static_cast<uint32_t>(need_vb));
          if (!vb_src) {
            ++cap->skipped_leaves;
            continue;
          }
          LiveryLeafDraw leaf{};
          std::memcpy(leaf.vinyl_color, color_lin, sizeof(color_lin));
          if (BuildLiveryLeafTriangles(vb_src, need_vb, vb_stride, ib_le.data(), index_count,
                                       idx32, prim_type, mvp, leaf.vertices)) {
            cap->leaves.push_back(std::move(leaf));
          } else {
            ++cap->skipped_leaves;
          }
        }
      }
      ctx.r3.u64 = model_ptr_ea;
      __imp__sub_82F221A8(ctx, base);
      ctx.r3.u64 = model_ptr_ea;
      __imp__sub_82F484E0(ctx, base);
    }
  }
  if (shape_va != 0u) {
    ctx.r3.u64 = shape_ptr_ea;
    __imp__sub_82F484E0(ctx, base);
  }
  ctx = saved;
  return true;
}

bool TryReadLinearK8Mask(uint32_t mask_res_va, uint8_t* base, const uint8_t*& out_ptr,
                         uint32_t& out_w, uint32_t& out_h) {
  out_ptr = nullptr;
  out_w = out_h = 0u;
  if (mask_res_va < 0x10000u || SafeHostPtr(base, mask_res_va, 172u) == nullptr) return false;
  const uint32_t ctex = LoadBe32(base, mask_res_va + 168u);
  if (ctex < 0x10000u || SafeHostPtr(base, ctex, 40u) == nullptr) return false;
  const uint32_t d3d = LoadBe32(base, ctex + 4u);
  if (d3d < 0x10000u || SafeHostPtr(base, d3d, 52u) == nullptr) return false;
  const uint32_t f0 = LoadBe32(base, d3d + 28u);
  const uint32_t f1 = LoadBe32(base, d3d + 32u);
  const uint32_t f2 = LoadBe32(base, d3d + 36u);
  const uint32_t fmt = f1 & 0x3Fu;
  const uint32_t tiled = (f0 >> 31u) & 1u;
  const uint32_t phys = f1 & 0x1FFFF000u;
  const uint32_t w = (f2 & 0x1FFFu) + 1u;
  const uint32_t h = ((f2 >> 13u) & 0x1FFFu) + 1u;
  if (fmt != 0x02u || tiled != 0u || phys == 0u || w == 0u || h == 0u) return false;
  const uint8_t* p = SafePhysPtr(phys, w * h);
  if (!p) return false;
  out_ptr = p;
  out_w = w;
  out_h = h;
  return true;
}

bool TryExecuteNativeLiveryJob(PPCContext& ctx, uint8_t* base, uint32_t job_va) {
  if (job_va < 0x10000u || SafeHostPtr(base, job_va, 732u) == nullptr) return false;
  const uint32_t livery_va = LoadBe32(base, job_va + 12u);
  if (livery_va == 0u) {
    if (const uint32_t node_va = LoadBe32(base, job_va + 16u); node_va >= 0x10000u) {
      if (auto* f604 = const_cast<uint8_t*>(SafeHostPtr(base, job_va + 604u, 1u))) *f604 = 1u;
      (void)CallGuestU32Ret0(ctx, base, node_va, 96u);
      (void)CallGuestU32Ret0(ctx, base, node_va, 100u);
    }
    return true;
  }
  if (SafeHostPtr(base, livery_va, 180u) == nullptr) return false;

  const uint8_t f23 = LoadU8(base, job_va + 23u);
  const uint8_t f716 = LoadU8(base, job_va + 716u);
  const uint8_t f729 = LoadU8(base, job_va + 729u);
  const uint8_t livery_f94 = LoadU8(base, livery_va + 94u);
  bool any_side_dirty = false;
  for (uint32_t s = 0u; s < 6u; ++s) {
    if (LoadU8(base, job_va + 723u + s) != 0u) any_side_dirty = true;
  }
  if (f23 == 0u && f716 == 0u && f729 == 0u && livery_f94 == 0u && !any_side_dirty) {
    return true;
  }

  const PPCContext outer_saved = ctx;
  bool locked = false;
  if (f23 != 0u) {
    ctx.r3.u64 = livery_va;
    ctx.r4.u64 = 0u;
    ctx.r5.u64 = 1u;
    __imp__sub_82E0CE40(ctx, base);
    locked = ((ctx.r3.u32 & 0xFFu) != 0u);
    ctx = outer_saved;
    if (!locked) return true;
  }

  auto unlock_and_return = [&](bool ok) -> bool {
    if (locked) {
      const PPCContext s2 = ctx;
      ctx.r3.u64 = livery_va + 136u;
      __imp__RtlLeaveCriticalSection(ctx, base);
      ctx = s2;
    }
    return ok;
  };

  const uint32_t dst0_va = LoadBe32(base, job_va + 88u);
  const uint32_t base0_va = LoadBe32(base, job_va + 36u);
  if (SafeHostPtr(base, dst0_va, 172u) == nullptr) {
    REXLOG_ERROR("[UI4_LIVERY_NATIVE] ERROR missing dst0 job=0x{:08X}", job_va);
    return unlock_and_return(false);
  }
  const uint32_t dst0_ctex = LoadBe32(base, dst0_va + 168u);
  const uint32_t dst0_d3d =
      (SafeHostPtr(base, dst0_ctex, 40u) != nullptr) ? LoadBe32(base, dst0_ctex + 4u) : 0u;
  if (SafeHostPtr(base, dst0_d3d, 52u) == nullptr) {
    REXLOG_ERROR("[UI4_LIVERY_NATIVE] ERROR missing dst0 d3d job=0x{:08X}", job_va);
    return unlock_and_return(false);
  }
  const uint8_t dst0_rdy = LoadU8(base, dst0_ctex + 38u);
  {
    const PPCContext s_chk = ctx;
    ctx.r3.u64 = livery_va;
    __imp__sub_82E0F698(ctx, base);
    const bool dirty1 = ((ctx.r3.u32 & 0xFFu) != 0u);
    ctx.r3.u64 = livery_va;
    __imp__sub_82E0F748(ctx, base);
    const bool dirty2 = ((ctx.r3.u32 & 0xFFu) != 0u);
    ctx = s_chk;
    if (!dirty1 && !dirty2 && f716 == 0u && f729 == 0u && livery_f94 == 0u &&
        !any_side_dirty && dst0_rdy != 0u) {
      return unlock_and_return(true);
    }
  }
  const uint32_t dst_fetch[3] = {LoadBe32(base, dst0_d3d + 28u), LoadBe32(base, dst0_d3d + 32u),
                                 LoadBe32(base, dst0_d3d + 36u)};
  uint32_t dst_phys = 0u, dst_w = 0u, dst_h = 0u, dst_pitch = 0u, dst_fmt = 0u, dst_bytes = 0u;
  if (!ParseGuestTiledLiveryFetch(dst_fetch, dst_phys, dst_w, dst_h, dst_pitch, dst_fmt,
                                  dst_bytes)) {
    REXLOG_ERROR("[UI4_LIVERY_NATIVE] ERROR unsupported dst0 fetch f=[{:08X},{:08X},{:08X}]",
                 dst_fetch[0], dst_fetch[1], dst_fetch[2]);
    return unlock_and_return(false);
  }

  auto* ks = rex::system::kernel_state();
  auto* mem = ks ? ks->memory() : nullptr;
  uint8_t* dst_host = mem ? mem->TranslatePhysical<uint8_t*>(dst_phys) : nullptr;
  if (!dst_host) {
    REXLOG_ERROR("[UI4_LIVERY_NATIVE] ERROR null dst0 phys=0x{:08X}", dst_phys);
    return unlock_and_return(false);
  }

  std::lock_guard<std::mutex> lock(g_native_livery_mutex);
  std::vector<float> base_fallback;
  const float* base_rgba = nullptr;
  if (SafeHostPtr(base, base0_va, 172u) != nullptr) {
    const uint32_t b_ctex = LoadBe32(base, base0_va + 168u);
    const uint32_t b_d3d =
        (SafeHostPtr(base, b_ctex, 40u) != nullptr) ? LoadBe32(base, b_ctex + 4u) : 0u;
    if (SafeHostPtr(base, b_d3d, 52u) != nullptr) {
      const uint32_t bf0 = LoadBe32(base, b_d3d + 28u);
      const uint32_t bf1 = LoadBe32(base, b_d3d + 32u);
      const uint32_t bf2 = LoadBe32(base, b_d3d + 36u);
      const uint32_t b_phys = bf1 & 0x1FFFF000u;
      const uint32_t b_fmt = bf1 & 0x3Fu;
      const uint32_t b_endian = (bf1 >> 6u) & 3u;
      const uint32_t b_pitch = ((bf0 >> 22u) & 0x1FFu) * 32u;
      const uint32_t b_w = (bf2 & 0x1FFFu) + 1u;
      const uint32_t b_h = ((bf2 >> 13u) & 0x1FFFu) + 1u;
      if (b_phys != 0u && b_w == dst_w && b_h == dst_h) {
        if (g_cached_livery_base.phys != b_phys || g_cached_livery_base.width != b_w ||
            g_cached_livery_base.height != b_h || g_cached_livery_base.linear_rgba.empty()) {
          if (const uint8_t* b_src = mem->TranslatePhysical<const uint8_t*>(b_phys)) {
            if (DecodeGuestTiledDxtToLinearFloat(b_src, b_w, b_h, b_pitch, b_fmt, b_endian,
                                                 g_cached_livery_base.linear_rgba)) {
              g_cached_livery_base.phys = b_phys;
              g_cached_livery_base.width = b_w;
              g_cached_livery_base.height = b_h;
            }
          }
        }
        if (!g_cached_livery_base.linear_rgba.empty()) {
          base_rgba = g_cached_livery_base.linear_rgba.data();
        }
      }
    }
  }
  if (!base_rgba) {
    base_fallback.assign(size_t(dst_w) * size_t(dst_h) * 4u, 0.0f);
    base_rgba = base_fallback.data();
  }

  std::vector<float> atlas_buf(size_t(dst_w) * size_t(dst_h) * 4u, 0.0f);
  const bool scale_2x = (LoadU8(base, job_va + 24u) == 0u && LoadU8(base, job_va + 20u) == 0u);
  uint32_t sides_baked = 0u;
  uint32_t total_leaves = 0u;

  auto load_guest_vec128 = [](uint8_t* mem_base, uint32_t va, uint8_t out[16]) {
    if (const uint8_t* p = SafeHostPtr(mem_base, va, 16u)) {
      for (int i = 0; i < 16; ++i) out[15 - i] = p[i];
    }
  };

  const uint32_t scratch_ea = (ctx.r1.u32 - 384u) & ~0xFu;
  for (uint32_t s = 0u; s < 6u; ++s) {
    const uint32_t mask_res_va = LoadBe32(base, job_va + 188u + s * 4u);
    if (mask_res_va == 0u) continue;
    const uint8_t* mask_ptr = nullptr;
    uint32_t mask_w = 0u, mask_h = 0u;
    if (!TryReadLinearK8Mask(mask_res_va, base, mask_ptr, mask_w, mask_h)) continue;

    const float rx0 = LoadBeF32(base, job_va + 284u + s * 16u + 0u);
    const float rx1 = LoadBeF32(base, job_va + 284u + s * 16u + 4u);
    const float ry0 = LoadBeF32(base, job_va + 284u + s * 16u + 8u);
    const float ry1 = LoadBeF32(base, job_va + 284u + s * 16u + 12u);
    const float s_mul = scale_2x ? 2.0f : 1.0f;
    const int dx0 = std::clamp(int(std::lround(rx0 * s_mul)), 0, int(dst_w));
    const int dx1 = std::clamp(int(std::lround(rx1 * s_mul)), 0, int(dst_w));
    const int dy0 = std::clamp(int(std::lround(ry0 * s_mul)), 0, int(dst_h));
    const int dy1 = std::clamp(int(std::lround(ry1 * s_mul)), 0, int(dst_h));
    if (dx1 <= dx0 || dy1 <= dy0) continue;
    const uint32_t side_w = uint32_t(dx1 - dx0);
    const uint32_t side_h = uint32_t(dy1 - dy0);

    float side_rect[4] = {
        -float(rx1 - rx0) * 0.5f,
        float(rx1 - rx0) * 0.5f,
        float(ry1 - ry0) * 0.5f,
        -float(ry1 - ry0) * 0.5f,
    };
    const uint32_t rect_ea = scratch_ea + 0u;
    const uint32_t ortho_ea = scratch_ea + 16u;
    const uint32_t view_ea = scratch_ea + 80u;
    const uint32_t flag_ea = scratch_ea + 144u;
    const uint32_t node_copy_ea = scratch_ea + 148u;
    if (auto* sp = const_cast<uint8_t*>(SafeHostPtr(base, scratch_ea, 160u))) {
      std::memset(sp, 0, 160u);
      for (int i = 0; i < 4; ++i) {
        const uint32_t be = std::byteswap(std::bit_cast<uint32_t>(side_rect[i]));
        std::memcpy(sp + i * 4u, &be, 4u);
      }
    }

    float view_mat[16]{}, ortho_mat[16]{}, vp_mat[16]{};
    IdentityMat44(view_mat);
    IdentityMat44(ortho_mat);
    const PPCContext s_call = ctx;
    ctx.r1.u32 = scratch_ea - 64u;
    load_guest_vec128(base, kLiverySideViewVec1Va, ctx.v1.u8);
    load_guest_vec128(base, kLiverySideViewVec2Va, ctx.v2.u8);
    load_guest_vec128(base, kLiverySideViewVec3Va, ctx.v3.u8);
    ctx.r3.u64 = view_ea;
    __imp__sub_824789D8(ctx, base);
    if (const uint8_t* vp = SafeHostPtr(base, view_ea, 64u)) {
      DecodeBigEndianMat44(vp, 64u, view_mat);
    }
    ctx.r3.u64 = ortho_ea;
    ctx.r4.u64 = job_va;
    ctx.r5.u64 = rect_ea;
    __imp__sub_82E13DE0(ctx, base);
    if (const uint8_t* op = SafeHostPtr(base, ortho_ea, 64u)) {
      DecodeBigEndianMat44(op, 64u, ortho_mat);
    }
    MulMat44RowMajor(view_mat, ortho_mat, vp_mat);

    if (LoadBe32(base, job_va + 628u) == 0u) {
      float id_mat[16]{};
      IdentityMat44(id_mat);
      if (auto* idp = const_cast<uint8_t*>(SafeHostPtr(base, view_ea, 64u))) {
        for (int i = 0; i < 16; ++i) {
          const uint32_t be = std::byteswap(std::bit_cast<uint32_t>(id_mat[i]));
          std::memcpy(idp + i * 4u, &be, 4u);
        }
        ctx.r3.u64 = job_va + 612u;
        ctx.r4.u64 = view_ea;
        __imp__sub_82E15360(ctx, base);
      }
    }

    ctx.r3.u64 = node_copy_ea;
    ctx.r4.u64 = livery_va + (s + 2u) * 4u;
    __imp__sub_8250D028(ctx, base);

    NativeLiveryCaptureState cap{};
    cap.job_va = job_va;
    std::memcpy(cap.view_proj, vp_mat, sizeof(vp_mat));
    g_native_livery_capture = &cap;
    ctx.r3.u64 = node_copy_ea;
    ctx.r4.u64 = job_va + 4u;
    ctx.r5.u64 = flag_ea;
    __imp__sub_82E1C388(ctx, base);
    g_native_livery_capture = nullptr;
    ctx = s_call;

    if (!cap.leaves.empty()) {
      std::vector<float> side_buf;
      if (RasterizeLiveryLeavesPremul(cap.leaves, side_w, side_h, side_buf)) {
        LiveryBlitSectionParams bp{};
        bp.dst_x = uint32_t(dx0);
        bp.dst_y = uint32_t(dy0);
        bp.width = side_w;
        bp.height = side_h;
        bp.mask_width = mask_w;
        bp.mask_height = mask_h;
        bp.mask_k8 = mask_ptr;
        BlitSectionToLiveryAtlas(side_buf.data(), side_w, side_h, atlas_buf, dst_w, dst_h, bp);
      }
      total_leaves += uint32_t(cap.leaves.size());
    }
    ++sides_baked;
  }
  for (uint32_t s = 0u; s < 6u; ++s) {
    if (auto* d = const_cast<uint8_t*>(SafeHostPtr(base, job_va + 723u + s, 1u))) *d = 0u;
  }

  std::vector<float> composed;
  std::vector<uint8_t> rgba8_out;
  if (!CompositeLiveryOverBase(atlas_buf.data(), base_rgba, dst_w, dst_h, 1.0f, true, composed)) {
    return unlock_and_return(false);
  }
  ConvertLinearRgbaToBytes(composed.data(), dst_w, dst_h, false, rgba8_out);
  if (!PackRgba8IntoGuestTiledLivery(dst_w, dst_h, dst_pitch, dst_fmt, dst_host, dst_bytes,
                                     rgba8_out.data())) {
    return unlock_and_return(false);
  }
  mem->TriggerPhysicalMemoryCallbacks(rex::thread::global_critical_region::AcquireDirect(),
                                      0xA0000000u + dst_phys, dst_bytes, true, false);
  if (auto* rdy = const_cast<uint8_t*>(SafeHostPtr(base, dst0_ctex + 38u, 1u))) *rdy = 1u;
  if (auto* p = const_cast<uint8_t*>(SafeHostPtr(base, job_va + 716u, 1u))) *p = 0u;
  if (auto* p = const_cast<uint8_t*>(SafeHostPtr(base, job_va + 729u, 1u))) *p = 0u;
  if (auto* p = const_cast<uint8_t*>(SafeHostPtr(base, livery_va + 94u, 1u))) *p = 0u;

  {
    const PPCContext s_cb = ctx;
    ctx.r3.u64 = livery_va;
    __imp__sub_82E0F698(ctx, base);
    if ((ctx.r3.u32 & 0xFFu) != 0u) {
      ctx.r3.u64 = livery_va;
      __imp__sub_82E0E3D0(ctx, base);
    }
    ctx.r3.u64 = livery_va;
    __imp__sub_82E0F748(ctx, base);
    if ((ctx.r3.u32 & 0xFFu) != 0u) {
      ctx.r3.u64 = livery_va;
      __imp__sub_82E0F7C0(ctx, base);
    }
    ctx = s_cb;
  }

  ftb::NotifyGuestLiveryBakeCompleted();
  REXLOG_INFO("[UI4_LIVERY_NATIVE] job=0x{:08X} livery=0x{:08X} sides={} leaves={} dst={}x{} rdy=1",
              job_va, livery_va, sides_baked, total_leaves, dst_w, dst_h);
  return unlock_and_return(true);
}

void ObserveLiveryRender(PPCContext& ctx, uint8_t* base) {
  const uint32_t self_va = ctx.r3.u32;
  const uint32_t begin_va = LoadBe32(base, self_va + 4u);
  const uint32_t end_va = LoadBe32(base, self_va + 8u);
  bool recorded_any = false;
  if (end_va > begin_va && (end_va - begin_va) <= 8u * 32u) {
    for (uint32_t p = begin_va; p < end_va; p += 8u) {
      const uint32_t job_va = LoadBe32(base, p + 4u);
      if (SafeHostPtr(base, job_va, 732u) == nullptr) continue;
      RecordedCustomDraw c{};
      c.opcode = SHIFT_UI4_CMD_OFFSCREEN_RTT;
      c.mode_or_track = SHIFT_UI4_TEX_RTT_LIVERY;
      c.handle = LoadBe32(base, job_va + 12u);
      c.rtt_stable_id = LoadBe32(base, job_va + 28u);
      uint8_t mask = 0u;
      for (uint32_t s = 0; s < 6u; ++s) {
        if (LoadU8(base, job_va + 723u + s) != 0u) mask |= static_cast<uint8_t>(1u << s);
      }
      c.dirty_side_mask = mask;
      c.label = "livery_render";
      Ui4PassiveBridge::Instance().recorder().RecordCustomDetailed(c);
      recorded_any = true;
    }
  }
  if (!recorded_any) {
    Ui4PassiveBridge::Instance().recorder().RecordOffscreenRtt(
        SHIFT_UI4_TEX_RTT_LIVERY, "livery_render", self_va);
  }
}

void ExecuteElidedLiveryVector(PPCContext& ctx, uint8_t* base, uint32_t vec_va) {
  const PPCContext saved = ctx;
  ctx.r3.u64 = LoadBe32(base, kLiveryMgrLockGlobalVa);
  ctx.r4.u64 = 2u;
  __imp__sub_82E0D2E0(ctx, base);
  const uint32_t beg = LoadBe32(base, vec_va);
  const uint32_t end = LoadBe32(base, vec_va + 4u);
  if (end > beg && (end - beg) <= 8u * 64u) {
    for (uint32_t p = beg; p + 8u <= end; p += 8u) {
      const uint32_t job_va = LoadBe32(base, p + 4u);
      TryExecuteNativeLiveryJob(ctx, base, job_va);
    }
  }
  ctx.r3.u64 = LoadBe32(base, kLiveryMgrLockGlobalVa);
  ctx.r4.u64 = 2u;
  __imp__sub_82E0D348(ctx, base);
  ctx = saved;
}

void ExecuteElidedLiverySingle(PPCContext& ctx, uint8_t* base, uint32_t mgr_va, uint32_t r4_va,
                               uint32_t flag_r5, bool use_node_lookup = false,
                               bool call_mgr_cb = false) {
  const PPCContext saved = ctx;
  const uint32_t scratch_ea = (ctx.r1.u32 - 128u) & ~0xFu;
  ctx.r1.u32 = scratch_ea - 64u;
  if (auto* sp = const_cast<uint8_t*>(SafeHostPtr(base, scratch_ea, 16u))) {
    std::memset(sp, 0, 16u);
  }
  ctx.r3.u64 = LoadBe32(base, kLiveryMgrLockGlobalVa);
  ctx.r4.u64 = 2u;
  __imp__sub_82E0D2E0(ctx, base);

  ctx.r3.u64 = scratch_ea;
  ctx.r4.u64 = mgr_va;
  ctx.r5.u64 = r4_va;
  if (use_node_lookup) {
    __imp__sub_82E189A0(ctx, base);
  } else {
    __imp__sub_82E11DE8(ctx, base);
  }
  const uint32_t job_va = LoadBe32(base, scratch_ea);
  if (job_va >= 0x10000u) {
    if (!use_node_lookup && (flag_r5 & 0xFFu) != 0u) {
      if (auto* f23 = const_cast<uint8_t*>(SafeHostPtr(base, job_va + 23u, 1u))) *f23 = 1u;
    }
    TryExecuteNativeLiveryJob(ctx, base, job_va);
  }
  if (call_mgr_cb && (flag_r5 & 0xFFu) != 0u) {
    const uint32_t mgr_vt =
        (SafeHostPtr(base, mgr_va, 4u) != nullptr) ? LoadBe32(base, mgr_va) : 0u;
    const uint32_t cb_fn = (mgr_vt >= 0x10000u && SafeHostPtr(base, mgr_vt, 36u) != nullptr)
                               ? LoadBe32(base, mgr_vt + 32u)
                               : 0u;
    auto* ks = rex::system::kernel_state();
    auto* disp = ks ? ks->function_dispatcher() : nullptr;
    if (disp && cb_fn >= 0x82000000u) {
      if (::PPCFunc* guest_fn = disp->GetFunction(cb_fn)) {
        const uint32_t cb_copy_ea = scratch_ea + 8u;
        ctx.r3.u64 = cb_copy_ea;
        ctx.r4.u64 = r4_va;
        __imp__sub_8250D028(ctx, base);
        ctx.r3.u64 = mgr_va;
        ctx.r4.u64 = cb_copy_ea;
        guest_fn(ctx, base);
      }
    }
  }
  ctx.r3.u64 = LoadBe32(base, kLiveryMgrLockGlobalVa);
  ctx.r4.u64 = 2u;
  __imp__sub_82E0D348(ctx, base);

  ctx.r3.u64 = scratch_ea;
  __imp__sub_82F484E0(ctx, base);
  ctx.r3.u64 = r4_va;
  __imp__sub_82F484E0(ctx, base);
  ctx = saved;
}

}  // namespace
}  // namespace lavender_shift::guest_native::ui4_passive

#define LAVENDER_UI4_PASSIVE_PRE(tu2_hex, observer_fn)                                      \
  extern "C" REX_FUNC(__imp__sub_##tu2_hex);                                                \
  extern "C" REX_FUNC(sub_##tu2_hex) {                                                      \
    if (::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance()         \
            .IsCaptureOrElideActive()) {                                                    \
      ::lavender_shift::guest_native::ui4_passive::observer_fn(ctx, base);                  \
    }                                                                                       \
    __imp__sub_##tu2_hex(ctx, base);                                                        \
  }

#define LAVENDER_UI4_PASSIVE_DRAW_PRE(tu2_hex, observer_fn)                                 \
  extern "C" REX_FUNC(__imp__sub_##tu2_hex);                                                \
  extern "C" REX_FUNC(sub_##tu2_hex) {                                                      \
    auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();\
    if (ui4.IsCaptureOrElideActive()) {                                                     \
      ::lavender_shift::guest_native::ui4_passive::observer_fn(ctx, base);                  \
      if (ui4.ShouldElideXenosUi4Draw()) {                                                  \
        return;                                                                             \
      }                                                                                     \
    }                                                                                       \
    __imp__sub_##tu2_hex(ctx, base);                                                        \
  }

#define LAVENDER_UI4_PASSIVE_ELIDE_LEAF(tu2_hex)                                            \
  extern "C" REX_FUNC(__imp__sub_##tu2_hex);                                                \
  extern "C" REX_FUNC(sub_##tu2_hex) {                                                      \
    auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();\
    if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {                    \
      return;                                                                               \
    }                                                                                       \
    __imp__sub_##tu2_hex(ctx, base);                                                        \
  }

#define LAVENDER_UI4_PASSIVE_POST(tu2_hex, observer_fn)                                     \
  extern "C" REX_FUNC(__imp__sub_##tu2_hex);                                                \
  extern "C" REX_FUNC(sub_##tu2_hex) {                                                      \
    const bool capture = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::  \
                             Instance()                                                     \
                                 .IsCaptureOrElideActive();                                 \
    const uint32_t self_va = ctx.r3.u32;                                                    \
    __imp__sub_##tu2_hex(ctx, base);                                                        \
    if (capture) {                                                                          \
      ::lavender_shift::guest_native::ui4_passive::observer_fn(self_va, base);              \
    }                                                                                       \
  }

// ---- FH2 TU2 CFixedFunctionRendererX360 Immediate Bank (VT 0x820031F4 [5..54]) ----
LAVENDER_UI4_PASSIVE_PRE(823F9970, ObserveBeginRender<false>)
LAVENDER_UI4_PASSIVE_PRE(82405A38, ObserveEndRender<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD8DD0, ObserveSetRtInfo)
LAVENDER_UI4_PASSIVE_PRE(82DD8F30, ObserveSetRenderState<false>)
LAVENDER_UI4_PASSIVE_PRE(823F01D0, ObserveSetRenderState<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD8F48, ObserveSetSamplerState<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD8F60, ObserveSetSamplerState<false>)
LAVENDER_UI4_PASSIVE_PRE(823F01E8, ObserveSetAlphaBlendData<false>)
LAVENDER_UI4_PASSIVE_PRE(829F23F0, ObserveSetStreamSourceRes<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD8F78, ObserveSetStreamSource<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD8FA8, ObserveSetIndices<false>)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD9840, ObserveDrawIndexedPrimitive<false>)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD9888, ObserveDrawPrimitive<false>)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD98C8, ObserveDrawMesh<false>)
LAVENDER_UI4_PASSIVE_PRE(82DDA5E0, ObserveDrawTextComplete<false>)
LAVENDER_UI4_PASSIVE_PRE(82DDA778, ObserveDrawText<false>)
LAVENDER_UI4_PASSIVE_ELIDE_LEAF(82DDA0F8)
LAVENDER_UI4_PASSIVE_PRE(8247B638, ObserveResetLights<false>)
LAVENDER_UI4_PASSIVE_POST(82476018, ObserveAddLightPost<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD9900, ObserveSetMaterial<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD9B18, ObserveSetTexture<false>)
LAVENDER_UI4_PASSIVE_PRE(82405760, ObserveClearTexture<false>)
LAVENDER_UI4_PASSIVE_PRE(823FD0F8, ObserveClearTextures<false>)
LAVENDER_UI4_PASSIVE_PRE(82405828, ObserveSetTextureColorOp<false>)
LAVENDER_UI4_PASSIVE_PRE(82472828, ObserveSetTextureAlphaOp<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD9D20, ObserveSetTextureSaturation<false>)
LAVENDER_UI4_PASSIVE_PRE(82DD9D98, ObserveSetTextureTransform<false>)
LAVENDER_UI4_PASSIVE_POST(8248ACD8, ObserveSetWorldPost<false>)
LAVENDER_UI4_PASSIVE_POST(8247FF20, ObserveSetViewPost<false>)
LAVENDER_UI4_PASSIVE_POST(824800C0, ObserveSetProjPost<false>)
LAVENDER_UI4_PASSIVE_POST(8247EF90, ObserveSetViewportPost<false>)

// ---- Command-Group 12-Slot Ring Lifecycle ([55..57]) ----
LAVENDER_UI4_PASSIVE_PRE(8247E798, ObserveBeginCommandGroup)
LAVENDER_UI4_PASSIVE_PRE(823F9B18, ObserveEndCommandGroup)
LAVENDER_UI4_PASSIVE_PRE(82481ED8, ObservePlayCommandGroup)

// ---- FH2 TU2 CFixedFunctionRendererX360 *Command Deferred Bank ([62..99]) ----
LAVENDER_UI4_PASSIVE_PRE(824821D8, ObserveBeginRender<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD90C0, ObserveEndRender<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD90F0, ObserveSetRenderState<true>)
LAVENDER_UI4_PASSIVE_PRE(824602D0, ObserveSetRenderState<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD9118, ObserveSetSamplerState<true>)
LAVENDER_UI4_PASSIVE_PRE(824182E0, ObserveSetSamplerState<true>)
LAVENDER_UI4_PASSIVE_PRE(824602F8, ObserveSetAlphaBlendData<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD9258, ObserveSetStreamSourceRes<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD9130, ObserveSetStreamSource<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD9180, ObserveSetIndices<true>)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD9E18, ObserveDrawIndexedPrimitive<true>)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD9E68, ObserveDrawPrimitive<true>)
LAVENDER_UI4_PASSIVE_DRAW_PRE(8241B958, ObserveDrawMesh<true>)
LAVENDER_UI4_PASSIVE_PRE(82460158, ObserveDrawTextComplete<true>)
LAVENDER_UI4_PASSIVE_PRE(82DDA808, ObserveDrawText<true>)
LAVENDER_UI4_PASSIVE_ELIDE_LEAF(82460408)
LAVENDER_UI4_PASSIVE_PRE(823FD510, ObserveResetLights<true>)
LAVENDER_UI4_PASSIVE_POST(82401210, ObserveAddLightPost<true>)
LAVENDER_UI4_PASSIVE_PRE(8245C790, ObserveSetMaterial<true>)
LAVENDER_UI4_PASSIVE_PRE(82454338, ObserveSetTexture<true>)
LAVENDER_UI4_PASSIVE_PRE(82477A08, ObserveClearTexture<true>)
LAVENDER_UI4_PASSIVE_PRE(82DD8E00, ObserveClearTextures<true>)
LAVENDER_UI4_PASSIVE_PRE(82418728, ObserveSetTextureColorOp<true>)
LAVENDER_UI4_PASSIVE_PRE(82418578, ObserveSetTextureAlphaOp<true>)
LAVENDER_UI4_PASSIVE_PRE(824181E8, ObserveSetTextureSaturation<true>)
LAVENDER_UI4_PASSIVE_PRE(82418260, ObserveSetTextureTransform<true>)
LAVENDER_UI4_PASSIVE_POST(824600C8, ObserveSetWorldPost<true>)
LAVENDER_UI4_PASSIVE_POST(8247FE50, ObserveSetViewPost<true>)
LAVENDER_UI4_PASSIVE_POST(8247FFF0, ObserveSetProjPost<true>)
LAVENDER_UI4_PASSIVE_POST(823F9490, ObserveSetViewportPost<true>)

// ---- FH2 TU2 COverlayRenderer (VT 0x82237F9C) ----
LAVENDER_UI4_PASSIVE_PRE(82DD7A98, ObserveOverlayRecordBegin)
LAVENDER_UI4_PASSIVE_PRE(82DD73D0, ObserveOverlayRecordEnd)
LAVENDER_UI4_PASSIVE_PRE(82DD7BD0, ObserveOverlayPlayCmdBuf)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD7078, ObserveOverlayLine)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD7758, ObserveOverlayQuad)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD7258, ObserveOverlayCircle)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD64B8, ObserveOverlayRoundedLine)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD8088, ObserveOverlayLineStrip)

// ---- FH2 TU2 CR1Font::DrawText (VT 0x820011D8 [1], called via bctrl from DrawTextImpl) ----
LAVENDER_UI4_PASSIVE_ELIDE_LEAF(8241A418)

// ---- Slice 1: FH2 TU2 Navigation::CMapRenderer (VT 0x82241EA4 / 0x82001BB4) ----
// When ui4_native_elide is active, both HUD minimap (CUIMapRenderer::Render 0x82789198, use_rtt=1)
// and SELECT World Map (0x82789F40, use_rtt=0) run through CMapRenderer::Render (0x82E6FFC8) so
// guest-authoritative MAP_PASS_BEGIN/MAP_DRAW/MAP_PASS_END geometry, icons, and UVs are recorded
// identically, while all Xenos GPU work (ClearF, stencil quad, DrawIndexedVertices, Resolve,
// state-stack push/pop) is cleanly elided with exact guest state updates and RefPtr releases.
extern "C" REX_FUNC(__imp__sub_82476F48);
extern "C" REX_FUNC(sub_82476F48) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  const uint32_t dev_va = ctx.r3.u32;
  if (ui4.IsCaptureOrElideActive() && ui4.IsNativeElideActive()) {
    ::lavender_shift::guest_native::ui4_passive::CopyElidedMapBeginRenderParams(ctx, base, dev_va);
    ::lavender_shift::guest_native::ui4_passive::ObserveMapDevBeginRenderPost(dev_va, base, true);
    return;
  }
  const bool capture = ui4.IsCaptureOrElideActive();
  __imp__sub_82476F48(ctx, base);
  if (capture) {
    ::lavender_shift::guest_native::ui4_passive::ObserveMapDevBeginRenderPost(dev_va, base, false);
  }
}

extern "C" REX_FUNC(__imp__sub_82E5D970);
extern "C" REX_FUNC(sub_82E5D970) {
  if (::lavender_shift::guest_native::ui4_passive::IsMapPassElided()) {
    if (auto* f276 = const_cast<uint8_t*>(
            ::lavender_shift::guest_native::ui4_passive::SafeHostPtr(base, ctx.r3.u32 + 276u, 1u))) {
      *f276 = 1u;
    }
    ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance()
        .RecordGuestUi4DrawElided();
    ::lavender_shift::guest_native::ui4_passive::ReleaseGuestRefPtr(ctx, base, ctx.r4.u32);
    return;
  }
  __imp__sub_82E5D970(ctx, base);
}

extern "C" REX_FUNC(__imp__sub_8245A098);
extern "C" REX_FUNC(sub_8245A098) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::guest_native::ui4_passive::ObserveMapDevBeginBatch(ctx, base);
  }
  if (::lavender_shift::guest_native::ui4_passive::IsMapPassElided()) {
    ::lavender_shift::guest_native::ui4_passive::ReleaseGuestRefPtr(ctx, base, ctx.r4.u32);
    return;
  }
  __imp__sub_8245A098(ctx, base);
}

extern "C" REX_FUNC(__imp__sub_8241ED68);
extern "C" REX_FUNC(sub_8241ED68) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::guest_native::ui4_passive::ObserveMapDevFlushChunks(ctx, base);
  }
  if (::lavender_shift::guest_native::ui4_passive::IsMapPassElided()) {
    ui4.RecordGuestUi4DrawElided();
    return;
  }
  if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {
    return;
  }
  __imp__sub_8241ED68(ctx, base);
}

extern "C" REX_FUNC(__imp__sub_824097F0);
extern "C" REX_FUNC(sub_824097F0) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::guest_native::ui4_passive::ObserveMapDevEndBatch(ctx, base);
  }
  if (::lavender_shift::guest_native::ui4_passive::IsMapPassElided()) {
    return;
  }
  __imp__sub_824097F0(ctx, base);
}

extern "C" REX_FUNC(__imp__sub_82E5B340);
extern "C" REX_FUNC(sub_82E5B340) {
  if (::lavender_shift::guest_native::ui4_passive::IsMapPassElided()) {
    const uint32_t dev_va = ctx.r3.u32;
    if (auto* f276 = const_cast<uint8_t*>(
            ::lavender_shift::guest_native::ui4_passive::SafeHostPtr(base, dev_va + 276u, 1u))) {
      *f276 = 0u;
    }
    const uint32_t cur = ::lavender_shift::guest_native::ui4_passive::LoadBe32(base, dev_va + 272u);
    ::lavender_shift::guest_native::ui4_passive::StoreBe32(base, dev_va + 272u, (cur % 254u) + 1u);
    return;
  }
  __imp__sub_82E5B340(ctx, base);
}

extern "C" REX_FUNC(__imp__sub_823FB180);
extern "C" REX_FUNC(sub_823FB180) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  bool was_elided = false;
  if (ui4.IsCaptureOrElideActive() || ::lavender_shift::guest_native::ui4_passive::IsMapPassElided()) {
    was_elided = ::lavender_shift::guest_native::ui4_passive::ObserveMapDevEndRender(ctx, base);
  }
  if (was_elided) {
    if (auto* f268 = const_cast<uint8_t*>(
            ::lavender_shift::guest_native::ui4_passive::SafeHostPtr(base, ctx.r3.u32 + 268u, 1u))) {
      *f268 = 0u;
    }
    return;
  }
  __imp__sub_823FB180(ctx, base);
}

// ---- Slice 1: FH2 TU2 CUIMapRenderer::Render (VT 0x8204FF68 [3]) ----
// Always let __imp__sub_82789198 execute so HUD minimap (use_rtt=1) walks CMapRenderer::Render
// (0x82E6FFC8) and emits guest-authoritative MAP_PASS_* icon/road/ellipse batches identical to
// the SELECT World Map; Xenos GPU commands inside Navigation::CMapRenderer are elided above.
extern "C" REX_FUNC(__imp__sub_82789198);
extern "C" REX_FUNC(sub_82789198) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive() && ctx.r4.s32 == 0) {
    ::lavender_shift::guest_native::ui4_passive::ObserveMapRenderer(ctx, base);
  }
  __imp__sub_82789198(ctx, base);
}

// ---- Slice 2: FH2 TU2 CWMVMovie & CUIMovieRenderer ----
LAVENDER_UI4_PASSIVE_POST(82FF8018, ObserveWmvMovieRenderFramePost)
LAVENDER_UI4_PASSIVE_DRAW_PRE(82FF60B0, ObserveWmvRenderToTexturePre)
LAVENDER_UI4_PASSIVE_PRE(82786778, ObserveMovieRenderer)

// ---- Slice 4: FH2 TU2 CSimpleModelRenderer::Draw (VT 0x82001954 [12]) ----
LAVENDER_UI4_PASSIVE_DRAW_PRE(82DD4430, ObserveSimpleModelDraw)

// ---- Slice 5: FH2 TU2 ILiveryVisitor::VisitLeaf & CLiveryRenderManager (VT 0x8223E394) ----
extern "C" REX_FUNC(__imp__sub_82E247E0);
extern "C" REX_FUNC(sub_82E247E0) {
  if (::lavender_shift::guest_native::ui4_passive::HandleNativeLiveryVisitLeaf(ctx, base)) {
    ctx.r3.u64 = ctx.r4.u64;
    __imp__sub_82F484E0(ctx, base);
    return;
  }
  __imp__sub_82E247E0(ctx, base);
}

extern "C" REX_FUNC(__imp__sub_82E24830);
extern "C" REX_FUNC(sub_82E24830) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {
    ::lavender_shift::guest_native::ui4_passive::ExecuteElidedLiveryVector(ctx, base,
                                                                           ctx.r3.u32 + 4u);
    return;
  }
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::guest_native::ui4_passive::ObserveLiveryRender(ctx, base);
  }
  __imp__sub_82E24830(ctx, base);
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::native_renderer::forzatech_bridge::NotifyGuestLiveryBakeCompleted();
  }
}

extern "C" REX_FUNC(__imp__sub_82E248C8);
extern "C" REX_FUNC(sub_82E248C8) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {
    ::lavender_shift::guest_native::ui4_passive::ExecuteElidedLiveryVector(ctx, base,
                                                                           ctx.r3.u32 + 40u);
    return;
  }
  __imp__sub_82E248C8(ctx, base);
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::native_renderer::forzatech_bridge::NotifyGuestLiveryBakeCompleted();
  }
}

extern "C" REX_FUNC(__imp__sub_82E24970);
extern "C" REX_FUNC(sub_82E24970) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {
    ::lavender_shift::guest_native::ui4_passive::ExecuteElidedLiverySingle(
        ctx, base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
    return;
  }
  __imp__sub_82E24970(ctx, base);
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::native_renderer::forzatech_bridge::NotifyGuestLiveryBakeCompleted();
  }
}

extern "C" REX_FUNC(__imp__sub_82E24A00);
extern "C" REX_FUNC(sub_82E24A00) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {
    ::lavender_shift::guest_native::ui4_passive::ExecuteElidedLiverySingle(
        ctx, base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, /*use_node_lookup=*/true,
        /*call_mgr_cb=*/true);
    return;
  }
  __imp__sub_82E24A00(ctx, base);
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::native_renderer::forzatech_bridge::NotifyGuestLiveryBakeCompleted();
  }
}

extern "C" REX_FUNC(__imp__sub_82E21C58);
extern "C" REX_FUNC(sub_82E21C58) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive() && ui4.ShouldElideXenosUi4Draw()) {
    ::lavender_shift::guest_native::ui4_passive::ExecuteElidedLiverySingle(
        ctx, base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, /*use_node_lookup=*/true,
        /*call_mgr_cb=*/false);
    return;
  }
  __imp__sub_82E21C58(ctx, base);
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::native_renderer::forzatech_bridge::NotifyGuestLiveryBakeCompleted();
  }
}

// ---- Slice 6: FH2 TU2 CThumbnailShotTask::Start (0x82528CA0) ----
LAVENDER_UI4_PASSIVE_PRE(82528CA0, ObserveThumbnailShotStart)

// ---- Slice 6: FH2 TU2 CUI4PresentationRenderer::RenderViewToTexture ([19] = 0x827D4A78) ----
extern "C" REX_FUNC(__imp__sub_827D4A78);
extern "C" REX_FUNC(sub_827D4A78) {
  auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();
  if (ui4.IsCaptureOrElideActive()) {
    ::lavender_shift::guest_native::ui4_passive::ObservePresentationRtt(ctx, base);
    if (ui4.ShouldElideXenosUi4Draw()) {
#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
      const uint32_t r5_va = ctx.r5.u32;
      const uint32_t r6_va = ctx.r6.u32;
      if (::lavender_shift::guest_native::ui4_passive::TryExecuteNativeThumbnailRtt(ctx, base)) {
        const uint64_t saved_r3 = ctx.r3.u64;
        ctx.r3.u64 = r5_va;
        __imp__sub_82F484E0(ctx, base);
        ctx.r3.u64 = r6_va;
        __imp__sub_82F484E0(ctx, base);
        ctx.r3.u64 = saved_r3;
        return;
      }
      REXLOG_ERROR("[UI4_THUMB_NATIVE] ERROR aborted Xenos fallback under ui4_native_elide=true");
#endif
      return;
    }
  }
  __imp__sub_827D4A78(ctx, base);
}
