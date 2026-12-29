// Opt-in passive FH2 TU2 PPC observation hooks for Anark Gameface 4.0.7 (UI4)
// CFixedFunctionRendererX360 (VT 0x820031F4, immediate + 12-slot command-group
// *Command bank), COverlayRenderer (VT 0x82237F9C), CTextureResource, and
// CUI4PresentationRenderer (VT 0x8205ED64).
//
// Strictly gated behind lavender_ui4_passive_capture (default: false).
// When disabled, every hook executes a single boolean check and immediately
// calls __imp__sub_XXXXXXXX with zero state mutation or overhead.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <rex/logging/macros.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "native_renderer/ui4_bridge/ui4_passive_hooks.h"

namespace lavender_shift::guest_native::ui4_passive {
namespace {

using namespace lavender_shift::native_renderer::ui4_bridge;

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

inline float LoadBeF32(uint8_t* base, uint32_t va) noexcept {
  return std::bit_cast<float>(LoadBe32(base, va));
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
                                       uint32_t& out_max_idx) {
  out_ib.clear();
  out_index32 = false;
  out_max_idx = 0u;
  if (d3d_ib_va == 0u || index_count == 0u || index_count > kMaxUi4CaptureIndices) return false;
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
  return DecodeBigEndianIbToLe(src, need_bytes, index_count, idx32, out_ib, out_max_idx);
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
  if (decoded.resource_mode == 3u ||
      decoded.path == "map render texture" ||
      decoded.path.find("DigitalGauge") != std::string::npos ||
      decoded.path.find(".wmv") != std::string::npos ||
      decoded.path.find(".bik") != std::string::npos) {
    const ShiftUi4TextureKind kind =
        ::lavender_shift::native_renderer::ui4_bridge::ClassifyFh2Ui4RttKind(
            decoded.path, decoded.width, decoded.height);
    reg.RegisterRtt(key, kind, decoded.path.empty() ? "rtt_unnamed" : decoded.path,
                    decoded.is_srgb, decoded.width, decoded.height);
  } else if (!decoded.path.empty()) {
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

template <bool kCmd>
void ObserveSetTexture(PPCContext& ctx, uint8_t* base) {
  if constexpr (kCmd) {
    if (!IsCmdBankRecording(base, ctx.r3.u32)) return;
  }
  const uint32_t stage = ctx.r4.u32;
  const uint32_t res_va = LoadBe32(base, ctx.r5.u32);
  DecodedGuestTextureResource decoded{};
  RegisterGuestTextureIfNeeded(base, res_va, decoded);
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

void ObservePresentationRtt(PPCContext& ctx, uint8_t* /*base*/) {
  const float rect[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  Ui4PassiveBridge::Instance().recorder().RecordCustomPresentation(ctx.r4.u32, rect);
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
      if (ui4.ShouldElideGuestUi4Draw(                                                      \
              ::lavender_shift::native_renderer::forzatech_bridge::IsNativeActive())) {     \
        ui4.RecordGuestUi4DrawElided();                                                     \
        return;                                                                             \
      }                                                                                     \
      ui4.RecordGuestUi4DrawSubmitted();                                                    \
    }                                                                                       \
    __imp__sub_##tu2_hex(ctx, base);                                                        \
  }

#define LAVENDER_UI4_PASSIVE_ELIDE_LEAF(tu2_hex)                                            \
  extern "C" REX_FUNC(__imp__sub_##tu2_hex);                                                \
  extern "C" REX_FUNC(sub_##tu2_hex) {                                                      \
    auto& ui4 = ::lavender_shift::native_renderer::ui4_bridge::Ui4PassiveBridge::Instance();\
    if (ui4.ShouldElideGuestUi4Draw(                                                        \
            ::lavender_shift::native_renderer::forzatech_bridge::IsNativeActive())) {       \
      ui4.RecordGuestUi4DrawElided();                                                       \
      return;                                                                               \
    }                                                                                       \
    if (ui4.IsCaptureOrElideActive()) {                                                     \
      ui4.RecordGuestUi4DrawSubmitted();                                                    \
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

// ---- FH2 TU2 CUI4PresentationRenderer::RenderViewToTexture ([19]) ----
LAVENDER_UI4_PASSIVE_PRE(827D4A78, ObservePresentationRtt)
