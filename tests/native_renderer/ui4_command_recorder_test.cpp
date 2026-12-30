#include <cassert>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "native_renderer/forzatech_bridge/bridge_view_policy.h"
#include "native_renderer/forzatech_bridge/ui4_stream_latch.h"
#include "native_renderer/ui4_bridge/ui4_command_recorder.h"
#include "native_renderer/ui4_bridge/ui4_command_stream_abi.h"
#include "native_renderer/ui4_bridge/ui4_passive_hooks.h"
#include "native_renderer/ui4_bridge/ui4_simple_model.h"
#include "native_renderer/ui4_bridge/ui4_texture_registry.h"
#include "native_renderer/ui4_bridge/ui4_wmv_color_grade.h"
#if defined(LAVENDER_UI4_FULL_SLICE_CPP_TESTS) && LAVENDER_UI4_FULL_SLICE_CPP_TESTS
#include "native_renderer/forzatech_bridge/presentation_showroom.h"
#include "native_renderer/ui4_bridge/ui4_livery_baker.h"
#include "native_renderer/ui4_bridge/ui4_profile_thumbnail.h"
#include "native_renderer/ui4_bridge/ui4_thumbnail_writeback.h"
#endif

using namespace lavender_shift::native_renderer::ui4_bridge;

namespace {

bool Near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) <= eps; }

void WriteBe16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
  p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void WriteBe32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
  p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
  p[3] = static_cast<uint8_t>(v & 0xFFu);
}

void WriteBeF32(uint8_t* p, float f) {
  uint32_t bits = 0;
  std::memcpy(&bits, &f, sizeof(bits));
  WriteBe32(p, bits);
}

void TestStageOpTablesAndMath() {
  float c[4]{};
  assert(ResolveColorTextureStageOp(4, c) && Near(c[0], 1) && Near(c[1], 1) && Near(c[2], 0) &&
         Near(c[3], 0));
  assert(ResolveColorTextureStageOp(5, c) && Near(c[0], 1) && Near(c[1], 2));
  assert(ResolveColorTextureStageOp(6, c) && Near(c[0], 1) && Near(c[1], 4));
  assert(ResolveColorTextureStageOp(7, c) && Near(c[0], 0) && Near(c[1], 1) && Near(c[2], 1) &&
         Near(c[3], 0));
  assert(ResolveColorTextureStageOp(8, c) && Near(c[3], -0.5f));
  assert(ResolveColorTextureStageOp(9, c) && Near(c[1], 2) && Near(c[3], -0.5f));
  assert(ResolveColorTextureStageOp(10, c) && Near(c[2], -1.0f));
  assert(!ResolveColorTextureStageOp(1, c) && Near(c[0], 0) && Near(c[1], 1) && Near(c[2], 0));

  float a[4]{};
  assert(ResolveAlphaTextureStageOp(4, 1, a) && Near(a[0], 1) && Near(a[1], 1) && Near(a[2], 0));
  // Stage-0 arg2==3 override: replaces cur_a with opacity * tex0.a
  assert(ResolveAlphaTextureStageOp(4, 3, a) && Near(a[0], 1) && Near(a[1], 0) && Near(a[2], 1));
  assert(!ResolveAlphaTextureStageOp(0, 0, a) && Near(a[0], 0));

  // IEC 61966-2-1 sRGB -> linear check (FH2 TU2 0x8245C9A8)
  assert(Near(SrgbToLinearChannel(0.0f), 0.0f));
  assert(Near(SrgbToLinearChannel(0.04045f), 0.04045f / 12.92f, 1e-6f));
  assert(Near(SrgbToLinearChannel(0.5f), 0.21404114f, 1e-5f));
  assert(Near(SrgbToLinearChannel(1.0f), 1.0f, 1e-5f));

  // Exact D3D9 half-pixel orthographic projection (-640..+640, -360..+360)
  float ortho[16]{};
  BuildD3D9HalfPixelOrtho(-640.0f, 640.0f, -360.0f, 360.0f, 10.0f, 5000.0f, ortho);
  assert(Near(ortho[0], 2.0f / 1280.0f));
  assert(Near(ortho[5], 2.0f / 720.0f));
  assert(Near(ortho[12], -1.0f / 1280.0f));
  assert(Near(ortho[13], +1.0f / 720.0f));
  assert(Near(ortho[15], 1.0f));
}

void TestTextureRegistryZeroFallback() {
  Ui4TextureRegistry reg;
  reg.RegisterXds(0x88001000u, "HUD/BIGPANE01.xds", true, 512, 256);
  reg.RegisterRtt(0x88002000u, SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE, "DigitalGaugeTexture", false,
                  512, 288);

  RegisteredUi4Texture out{};
  assert(reg.Resolve(0x88001000u, out));
  assert(out.kind == SHIFT_UI4_TEX_XDS_VFS && out.vfs_path == "HUD/BIGPANE01.xds" && out.is_srgb);
  assert(reg.Resolve(0x88002000u, out));
  assert(out.kind == SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE && out.width == 512u && out.height == 288u);
  assert(reg.unresolved_count() == 0);

  // Negative control: unknown non-zero guest key MUST fail loudly & increment unresolved counter.
  assert(!reg.Resolve(0xDEADBEEFu, out));
  assert(out.kind == SHIFT_UI4_TEX_NONE);
  assert(reg.unresolved_count() == 1);
}

void TestDualBankAndCommandGroupRing() {
  Ui4TextureRegistry reg;
  reg.RegisterXds(0x1001u, "HUD/BIGPANE01.xds", true, 512, 256);
  reg.RegisterXds(0x1002u, "HUD/BIGPANE_MASK.xds", false, 512, 256);

  Ui4CommandRecorder rec(&reg);
  rec.ResetFrame(42, 1280, 720);

  // Record a deferred command group (worker thread path) BEFORE playing it, with real LE VB+IB.
  const float cmd_verts[4 * 8] = {
      0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
      100.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f,
      100.0f, 50.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f,
      0.0f, 50.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f,
  };
  const uint16_t cmd_indices[6] = {0, 1, 2, 0, 2, 3};
  rec.BeginCommandGroup(1);
  const float white[4] = {1, 1, 1, 1};
  const float zero4[4] = {0, 0, 0, 0};
  const float blur[2] = {0.0f, 0.0f};
  rec.SetMaterial(true, white, white, zero4, zero4, 1.0f, 0.75f, blur, false, false);
  rec.SetTexture(true, 0, 0x1001u, true);
  rec.SetTextureColorOp(true, 0, 4, 2, 1);
  rec.SetTextureAlphaOp(true, 0, 4, 2, 3);
  rec.SetTextureSaturation(true, 0, 0.5f);
  rec.SetTexture(true, 1, 0x1002u, true);
  rec.SetTextureColorOp(true, 1, 1, 0, 0);
  rec.SetTextureAlphaOp(true, 1, 4, 2, 1);
  rec.DrawIndexedPrimitive(true, 4, 0, 0, 2, 4,
                           reinterpret_cast<const uint8_t*>(cmd_verts), sizeof(cmd_verts),
                           6, reinterpret_cast<const uint8_t*>(cmd_indices), sizeof(cmd_indices),
                           false);
  rec.EndCommandGroup();

  // Not played yet -> frame command stream must still be empty.
  assert(rec.commands().empty());

  // Emit an immediate draw (real VB) + metadata-only draw (negative control: skipped from binary wire)
  // + text draw, then replay the command group, then an overlay & custom renderers.
  const float imm_verts[3 * 8] = {
      10.0f, 20.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
      40.0f, 20.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f,
      10.0f, 60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f,
  };
  rec.BeginRender(false, 0, 0);
  rec.DrawPrimitive(false, 4, 0, 1, 3, reinterpret_cast<const uint8_t*>(imm_verts),
                    sizeof(imm_verts));
  rec.DrawPrimitive(false, 4, 0, 2);  // metadata-only (vertex_count==0): JSON only, omitted from wire
  RecordedTextDraw td{};
  td.font_name = "horizon_e";
  td.text_utf8 = "FH2";
  td.color_argb = 0xFFFFFFFFu;
  td.size_px = 24.0f;
  rec.DrawText(false, td);
  rec.EndRender(false);
  rec.PlayCommandGroup();

  // Overlay command buffer record & play
  rec.OverlayRecordBegin(0x55u);
  RecordedOverlayDraw ov{};
  ov.prim_type = "quad";
  ov.global_alpha = 0.8f;
  ov.vertex_count = 4;
  rec.OverlayDraw(ov);
  rec.OverlayRecordEnd(0x55u);
  rec.OverlayPlayCommandBuffer(0x55u);

  const float rect[4] = {10, 20, 300, 200};
  rec.RecordCustomMap(0xA1u, rect);
  rec.RecordCustomMovie(0xA2u, "FH2_Intro.wmv", rect, 1.0f);
  rec.RecordCustomPresentation(0xA3u, rect);
  rec.RecordOffscreenRtt(302u, "DigitalGaugeTexture", 0xA4u);

  // Verify canonical shift/forzatech_ui4_stream_wire.h binary C ABI round-trip (opcodes 1..8)
  // and that host-diagnostic SHIFT_UI4_CMD_OFFSCREEN_RTT (14) never collides with opcodes 9..13.
  static_assert(SHIFT_UI4_COMMAND_STREAM_ABI_VERSION == SHIFT_UI4_STREAM_ABI_VERSION);
  static_assert(static_cast<uint32_t>(SHIFT_UI4_CMD_UPLOAD_RGBA_TEX) == 9u);
  static_assert(static_cast<uint32_t>(SHIFT_UI4_CMD_MAP_PASS_END) == 13u);
  static_assert(static_cast<uint32_t>(SHIFT_UI4_CMD_OFFSCREEN_RTT) == 14u);
  static_assert(static_cast<uint32_t>(SHIFT_UI4_CMD_OFFSCREEN_RTT) !=
                static_cast<uint32_t>(SHIFT_UI4_CMD_UPLOAD_RGBA_TEX));
  const auto stream = rec.BuildCommandStream(0);
  assert(stream.abi_version == SHIFT_UI4_COMMAND_STREAM_ABI_VERSION);
  assert(stream.frame_index == 42u);
  assert(stream.command_count == 11u);  // 11 wire records (OFFSCREEN_RTT stays JSON-only)
  std::vector<ShiftUi4CmdOpcode> ops;
  assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(stream, ops));
  assert(ops.size() == 11u);
  assert(ops[0] == SHIFT_UI4_CMD_BEGIN_PASS);
  assert(ops[1] == SHIFT_UI4_CMD_DRAW_FF_MESH);
  assert(ops[2] == SHIFT_UI4_CMD_DRAW_TEXT);
  assert(ops[3] == SHIFT_UI4_CMD_END_PASS);
  assert(ops[4] == SHIFT_UI4_CMD_BEGIN_PASS);
  assert(ops[5] == SHIFT_UI4_CMD_DRAW_FF_MESH);
  assert(ops[6] == SHIFT_UI4_CMD_END_PASS);
  assert(ops[7] == SHIFT_UI4_CMD_DRAW_OVERLAY);
  assert(ops[8] == SHIFT_UI4_CMD_CUSTOM_MAP);
  assert(ops[9] == SHIFT_UI4_CMD_CUSTOM_MOVIE);
  assert(ops[10] == SHIFT_UI4_CMD_CUSTOM_PRESENT);

  // Inspect wire records directly against ShiftUi4CmdBeginPass / DrawText / DrawOverlay layout.
  {
    uint32_t off = 0u;
    ShiftUi4CmdBeginPass bp{};
    std::memcpy(&bp, stream.command_bytes + off, sizeof(bp));
    assert(bp.hdr.opcode == SHIFT_UI4_CMD_BEGIN_PASS && bp.hdr.total_bytes == sizeof(bp));
    assert(bp.gamma2_encode == 1u && bp.fm3_pixel_snap == 0u);
    off += bp.hdr.total_bytes;

    // Skip DRAW_FF_MESH (ops[1]) to inspect DRAW_TEXT (ops[2]) UTF-16LE wire payload.
    ShiftUi4CmdHeader h1{};
    std::memcpy(&h1, stream.command_bytes + off, sizeof(h1));
    assert(h1.opcode == SHIFT_UI4_CMD_DRAW_FF_MESH && (h1.total_bytes & 3u) == 0u);
    off += h1.total_bytes;

    ShiftUi4CmdDrawText dt{};
    std::memcpy(&dt, stream.command_bytes + off, sizeof(dt));
    assert(dt.hdr.opcode == SHIFT_UI4_CMD_DRAW_TEXT);
    assert(dt.font_name_bytes == 9u && dt.utf16_chars == 3u);
    const uint32_t fname_off = off + static_cast<uint32_t>(sizeof(dt));
    assert(std::memcmp(stream.command_bytes + fname_off, "horizon_e", 9u) == 0);
    const uint32_t utf16_off = fname_off + ((dt.font_name_bytes + 3u) & ~3u);
    uint16_t chars[3]{};
    std::memcpy(chars, stream.command_bytes + utf16_off, sizeof(chars));
    assert(chars[0] == 'F' && chars[1] == 'H' && chars[2] == '2');

    // Walk to replayed DRAW_FF_MESH (ops[5]) and verify inline VFS paths + LE VB + u16 IB wire offsets.
    uint32_t w5 = 0u;
    for (size_t idx = 0; idx < 5u; ++idx) {
      ShiftUi4CmdHeader h{};
      std::memcpy(&h, stream.command_bytes + w5, sizeof(h));
      w5 += h.total_bytes;
    }
    ShiftUi4CmdDrawFfMesh dm{};
    std::memcpy(&dm, stream.command_bytes + w5, sizeof(dm));
    assert(dm.hdr.opcode == SHIFT_UI4_CMD_DRAW_FF_MESH);
    assert(dm.stage_count == 2u && dm.vertex_count == 4u && dm.index_count == 6u);
    assert(dm.vertex_stride == 32u && (dm.flags & SHIFT_UI4_FF_FLAG_GAMMA2_ENCODE) != 0u);
    size_t po = w5 + sizeof(dm) + size_t(dm.light_count) * sizeof(ShiftUi4FixedFuncLight) +
                size_t(dm.stage_count) * sizeof(ShiftUi4TexStageState);
    uint32_t plens[2]{};
    std::memcpy(plens, stream.command_bytes + po, sizeof(plens));
    po += sizeof(plens);
    assert(plens[0] == std::strlen("HUD/BIGPANE01.xds"));
    assert(plens[1] == std::strlen("HUD/BIGPANE_MASK.xds"));
    assert(std::memcmp(stream.command_bytes + po, "HUD/BIGPANE01.xds", plens[0]) == 0);
    po += plens[0];
    assert(std::memcmp(stream.command_bytes + po, "HUD/BIGPANE_MASK.xds", plens[1]) == 0);
    po = (po + plens[1] + 3u) & ~size_t(3u);
    float v1_x = 0.0f;
    std::memcpy(&v1_x, stream.command_bytes + po + 32u, sizeof(v1_x));
    assert(Near(v1_x, 100.0f));
    uint16_t unpacked_idx[6]{};
    std::memcpy(unpacked_idx, stream.command_bytes + po + 4u * 32u, sizeof(unpacked_idx));
    assert(unpacked_idx[0] == 0u && unpacked_idx[2] == 2u && unpacked_idx[5] == 3u);

    // Walk to DRAW_OVERLAY (ops[7]) and verify FH2 TU2 32B vertex stride.
    uint32_t walk = 0u;
    for (size_t idx = 0; idx < 7u; ++idx) {
      ShiftUi4CmdHeader h{};
      std::memcpy(&h, stream.command_bytes + walk, sizeof(h));
      walk += h.total_bytes;
    }
    ShiftUi4CmdDrawOverlay dov{};
    std::memcpy(&dov, stream.command_bytes + walk, sizeof(dov));
    assert(dov.hdr.opcode == SHIFT_UI4_CMD_DRAW_OVERLAY);
    assert(dov.prim_type == 1u && dov.vertex_stride == 32u && dov.vertex_count == 4u);
    assert(dov.hdr.total_bytes >= sizeof(dov) + 4u * 32u);
  }

  // Negative control: corrupted ShiftUi4CmdHeader::total_bytes MUST be rejected.
  {
    std::vector<uint8_t> corrupt(stream.command_bytes,
                                 stream.command_bytes + stream.command_bytes_size);
    ShiftUi4CmdHeader bad_hdr{SHIFT_UI4_CMD_BEGIN_PASS, 5u};  // unaligned & < sizeof(ShiftUi4CmdHeader)
    std::memcpy(corrupt.data(), &bad_hdr, sizeof(bad_hdr));
    ShiftUi4FixedFuncCommandStream bad_stream = stream;
    bad_stream.command_bytes = corrupt.data();
    std::vector<ShiftUi4CmdOpcode> bad_ops;
    assert(!Ui4CommandRecorder::ParseBinaryStreamOpcodes(bad_stream, bad_ops));
  }

  // Verify replayed command-group draw preserved both stages, saturation, and VB/IB counts
  // (commands()[2] is the metadata-only draw omitted from wire, so replayed mesh is index 6).
  const auto& replayed_mesh = rec.commands()[6].ff_mesh;
  assert(replayed_mesh.stage_count == 2u);
  assert(replayed_mesh.vertex_count == 4u && replayed_mesh.index_count == 6u);
  assert(replayed_mesh.stages[0].tex.vfs_path == "HUD/BIGPANE01.xds");
  assert(replayed_mesh.stages[1].tex.vfs_path == "HUD/BIGPANE_MASK.xds");
  assert(Near(replayed_mesh.stages[0].saturation, 0.5f));
  assert(Near(replayed_mesh.material.opacity, 0.75f));

  // Verify JSON export contains key oracle fields (including JSON-only DigitalGaugeTexture)
  const std::string json = rec.ExportFrameJson();
  assert(json.find("\"frame_index\":42") != std::string::npos);
  assert(json.find("HUD/BIGPANE_MASK.xds") != std::string::npos);
  assert(json.find("FH2_Intro.wmv") != std::string::npos);
  assert(json.find("DigitalGaugeTexture") != std::string::npos);
}

void TestFh2Tu2TextRenderInfo188BDecoder() {
  uint8_t buf[188]{};
  std::memcpy(buf + 0, "horizon_e", 9);
  WriteBe32(buf + 16, 9);
  WriteBe32(buf + 20, 15);
  // Inline UTF-16BE "FH2" at +28
  WriteBe16(buf + 28, 'F');
  WriteBe16(buf + 30, 'H');
  WriteBe16(buf + 32, '2');
  WriteBe32(buf + 44, 3);
  WriteBe32(buf + 48, 7);
  WriteBe32(buf + 56, 4);     // font_style_id
  WriteBe32(buf + 60, 320);   // box_width_px
  WriteBe32(buf + 64, 48);    // box_height_px
  WriteBe32(buf + 84, 0xFF112233u);
  buf[88] = 1;                // wordwrap
  WriteBe32(buf + 92, 1);     // center
  WriteBeF32(buf + 108, 24.0f);
  // 59-byte FBF effect block unpacked at +136..+179
  buf[136] = 1;
  WriteBe32(buf + 140, 0x80000000u);
  WriteBeF32(buf + 144, 2.0f);
  WriteBeF32(buf + 148, -2.0f);
  buf[152] = 1;
  WriteBe32(buf + 156, 0xFF000000u);
  WriteBeF32(buf + 160, 1.5f);
  buf[164] = 1;
  WriteBeF32(buf + 168, 0.5f);
  WriteBeF32(buf + 172, 0.5f);
  WriteBeF32(buf + 176, 0.75f);
  // FH2 TU2 delta: +180 clip_to_box, +184 CR1Font*
  buf[180] = 1;
  WriteBe32(buf + 184, 0x83009900u);

  RecordedTextDraw out{};
  // Negative control: FH1-sized 184 B buffer MUST be rejected for FH2 TU2.
  assert(!DecodeBigEndianTextRenderInfo(buf, 184u, nullptr, nullptr, 0, out));

  assert(DecodeBigEndianTextRenderInfo(buf, sizeof(buf), nullptr, nullptr, 0, out));
  assert(out.font_name == "horizon_e");
  assert(out.text_utf8 == "FH2");
  assert(out.text_utf16le.size() == 3u && out.text_utf16le[0] == 'F' &&
         out.text_utf16le[1] == 'H' && out.text_utf16le[2] == '2');
  assert(out.font_style_id == 4u);
  assert(out.box_width_px == 320 && out.box_height_px == 48);
  assert(out.color_argb == 0xFF112233u);
  assert(Near(out.size_px, 24.0f));
  assert(out.effects.shadow_enabled == 1 && out.effects.shadow_argb == 0x80000000u);
  assert(Near(out.effects.shadow_offset[0], 2.0f) && Near(out.effects.shadow_offset[1], -2.0f));
  assert(out.effects.outline_enabled == 1 && Near(out.effects.outline_thickness, 1.5f));
  assert(out.effects.bevel_enabled == 1 && Near(out.effects.bevel_strength, 0.75f));
  assert(out.clip_to_box == 1u);
  assert(out.font_handle == 0x83009900u);

  // Confirm passive capture defaults strictly to OFF (zero runtime behavior change).
  assert(!Ui4PassiveBridge::Instance().IsCaptureEnabled());
}

void TestGuestTextureResourceDecoder() {
  uint8_t res[176]{};
  res[40] = 4;  // primary state: loaded
  res[41] = 4;  // sub-state: ready
  WriteBe32(res + 76, 1u);   // file/.xds resource mode
  std::memcpy(res + 84, "ui_btn.xds", 10);
  WriteBe32(res + 84 + 16, 10u);
  WriteBe32(res + 84 + 20, 15u);
  WriteBe32(res + 120, 512u);
  WriteBe32(res + 124, 256u);
  res[144] = 0x04u;  // sRGB bit
  WriteBe32(res + 168, 0x83123450u);

  DecodedGuestTextureResource out{};
  assert(DecodeBigEndianTextureResource(res, sizeof(res), nullptr, out));
  assert(out.ready);
  assert(out.resource_mode == 1u);
  assert(out.path == "ui_btn.xds");
  assert(out.width == 512u && out.height == 256u);
  assert(out.is_srgb);
  assert(out.ctexture_ptr == 0x83123450u);

  // Heap-backed path + RTT mode + not-ready state check
  res[40] = 2;  // still loading
  WriteBe32(res + 76, 3u);  // RTT mode
  WriteBe32(res + 84 + 20, 64u);
  assert(DecodeBigEndianTextureResource(res, sizeof(res), "DigitalGaugeTexture", out));
  assert(!out.ready);
  assert(out.resource_mode == 3u);
  assert(out.path == "DigitalGaugeTexture");
}

void TestFh2Tu2DrawTextCompleteParamsAndVbIbDecoders() {
  // Build a real 268-byte FH2 TU2 DrawTextCompleteParams buffer (sub_82DDA5E0 / sub_82460158):
  // +0 predication, +16..+79 world mat4 (with -1.0f = 0xBF800000 canary at +56 = world[10]),
  // +80..+267 188-byte TextRenderInfo.
  uint8_t params[268]{};
  WriteBe32(params + 0, 7u);  // predication
  const float world_in[16] = {
      1.0f, 0.0f, 0.0f, 0.0f,
      0.0f, 1.0f, 0.0f, 0.0f,
      0.0f, 0.0f, -1.0f, 0.0f,  // world[10] sits at params+56 -> 0xBF800000 canary!
      12.0f, -34.0f, 0.0f, 1.0f,
  };
  for (int i = 0; i < 16; ++i) WriteBeF32(params + 16 + i * 4, world_in[i]);

  uint8_t* ti = params + 80;
  std::memcpy(ti + 0, "E", 1);
  WriteBe32(ti + 16, 1u);
  WriteBe32(ti + 20, 15u);
  const uint16_t utf16be_sisteron[8] = {
      0x5300u, 0x4900u, 0x5300u, 0x5400u, 0x4500u, 0x5200u, 0x4F00u, 0x4E00u,  // BE "SISTERON"
  };
  WriteBe32(ti + 56, 2u);            // font_style_id (must NOT be 0xBF800000!)
  WriteBe32(ti + 60, 400u);          // box_w -> params+140 -> xy_offset[0]
  WriteBe32(ti + 64, 64u);           // box_h -> params+144 -> xy_offset[1]
  WriteBe32(ti + 84, 0xFFEEDDAAu);   // color_argb
  WriteBeF32(ti + 108, 36.0f);       // size_px
  ti[180] = 1u;                      // clip_to_box
  WriteBe32(ti + 184, 0x83112233u);  // cached CR1Font*

  // Negative control: buffer smaller than 268B must be rejected.
  uint32_t pred = 0u;
  float world_out[16]{};
  RecordedTextDraw text_out{};
  assert(!DecodeBigEndianDrawTextCompleteParams(params, 264u, "E", utf16be_sisteron, 8u,
                                                pred, world_out, text_out));

  assert(DecodeBigEndianDrawTextCompleteParams(params, sizeof(params), "E", utf16be_sisteron, 8u,
                                               pred, world_out, text_out));
  assert(pred == 7u);
  assert(Near(world_out[10], -1.0f) && Near(world_out[12], 12.0f) && Near(world_out[13], -34.0f));
  assert(text_out.font_name == "E");
  assert(text_out.text_utf8 == "SISTERON");
  assert(text_out.text_utf16le.size() == 8u && text_out.text_utf16le[0] == 'S' &&
         text_out.text_utf16le[7] == 'N');
  assert(text_out.font_style_id == 2u && text_out.font_style_id != 0xBF800000u);
  assert(text_out.box_width_px == 400 && text_out.box_height_px == 64);
  assert(Near(text_out.xy_offset[0], 400.0f) && Near(text_out.xy_offset[1], 64.0f));
  assert(text_out.color_argb == 0xFFEEDDAAu && Near(text_out.size_px, 36.0f));
  assert(text_out.clip_to_box == 1u && text_out.font_handle == 0x83112233u);

  // Verify BE -> LE VB & IB decoders (u16 + u32 + negative controls).
  uint8_t be_vb[2 * 32]{};
  WriteBeF32(be_vb + 0, -640.0f);
  WriteBeF32(be_vb + 4, 360.0f);
  WriteBeF32(be_vb + 24, 0.25f);
  WriteBeF32(be_vb + 32, 640.0f);
  WriteBeF32(be_vb + 60, 0.75f);
  std::vector<uint8_t> le_vb;
  assert(!DecodeBigEndianVbToLe(be_vb, 32u, 32u, 2u, le_vb));  // truncated negative control
  assert(DecodeBigEndianVbToLe(be_vb, sizeof(be_vb), 32u, 2u, le_vb));
  assert(le_vb.size() == 64u);
  float f0 = 0.0f, f1 = 0.0f, f6 = 0.0f, v1x = 0.0f, v1v = 0.0f;
  std::memcpy(&f0, le_vb.data() + 0, 4);
  std::memcpy(&f1, le_vb.data() + 4, 4);
  std::memcpy(&f6, le_vb.data() + 24, 4);
  std::memcpy(&v1x, le_vb.data() + 32, 4);
  std::memcpy(&v1v, le_vb.data() + 60, 4);
  assert(Near(f0, -640.0f) && Near(f1, 360.0f) && Near(f6, 0.25f) && Near(v1x, 640.0f) &&
         Near(v1v, 0.75f));

  uint8_t be_ib16[6]{};
  WriteBe16(be_ib16 + 0, 0u);
  WriteBe16(be_ib16 + 2, 3u);
  WriteBe16(be_ib16 + 4, 2u);
  std::vector<uint8_t> le_ib;
  uint32_t max_idx = 0u;
  assert(!DecodeBigEndianIbToLe(be_ib16, 4u, 3u, false, le_ib, max_idx));  // truncated
  assert(DecodeBigEndianIbToLe(be_ib16, sizeof(be_ib16), 3u, false, le_ib, max_idx));
  assert(max_idx == 3u && le_ib.size() == 6u);
  uint16_t i1 = 0u;
  std::memcpy(&i1, le_ib.data() + 2, 2);
  assert(i1 == 3u);

  uint8_t be_ib32[12]{};
  WriteBe32(be_ib32 + 0, 1u);
  WriteBe32(be_ib32 + 4, 512u);
  WriteBe32(be_ib32 + 8, 7u);
  assert(DecodeBigEndianIbToLe(be_ib32, sizeof(be_ib32), 3u, true, le_ib, max_idx));
  assert(max_idx == 512u && le_ib.size() == 12u);
  uint32_t i32_1 = 0u;
  std::memcpy(&i32_1, le_ib.data() + 4, 4);
  assert(i32_1 == 512u);
}

void TestGuestSlotSyncCarryOverLinearFlagAndNativeElide() {
  Ui4CommandRecorder rec;
  rec.ResetFrame(100, 1280, 720);

  // Authoritative TU2 ring slot sync (slot 7) + empty text + zero-vertex draw filtering.
  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      10, 0, 0, 0, 0, 1, 1, 0,
      0, 10, 0, 0, 0, 1, 0, 1,
  };
  const float gray[4] = {0.5f, 0.5f, 0.5f, 1.0f};
  const float zero4[4] = {0, 0, 0, 0};
  const float blur[2] = {0, 0};
  rec.BeginCommandGroup(2u, 7u);  // FH2 TU2 main UI4 rt_mode=2 -> MUST emit rt_target_id=0!
  rec.SetMaterial(true, gray, gray, zero4, zero4, 1.0f, 1.0f, blur, false, false);
  rec.DrawPrimitive(true, 4, 0, 1, 3, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.DrawPrimitive(true, 4, 0, 1);  // zero-vertex: filtered from BOTH wire and JSON
  RecordedTextDraw empty_txt{};
  empty_txt.font_name = "E";
  rec.DrawText(true, empty_txt);     // empty text: filtered from BOTH wire and JSON
  RecordedTextDraw live_txt{};
  live_txt.font_name = "E";
  live_txt.text_utf8 = "SISTERON";
  rec.DrawText(true, live_txt);
  rec.EndCommandGroup(7u);

  // Negative control: playing wrong slot 0 yields 0 draws; playing authoritative slot 7 replays cleanly.
  rec.PlayCommandGroup(0u);
  assert(rec.BuildCommandStream(0).command_count == 0u);
  rec.PlayCommandGroup(7u);

  const auto s100 = rec.BuildCommandStream(0);
  // BEGIN_PASS + DRAW_FF_MESH (with VB) + DRAW_TEXT ("SISTERON") + END_PASS = 4 wire cmds
  assert(s100.command_count == 4u);
  const std::string j100 = rec.ExportFrameJson();
  assert(j100.find("\"text\":\"SISTERON\"") != std::string::npos);
  // Count JSON draws (must equal 4, identical to wire command_count -> L1=0).
  size_t json_op_cnt = 0;
  for (size_t pos = 0; (pos = j100.find("\"opcode\":", pos)) != std::string::npos; pos += 9) {
    ++json_op_cnt;
  }
  assert(json_op_cnt == 4u);

  // Inspect wire BEGIN_PASS (rt_target_id==0 even for FH2 TU2 rt_mode=2) and
  // ShiftUi4CmdDrawFfMesh::material.is_linear_input == 1u (no double linearization).
  {
    ShiftUi4CmdBeginPass bp{};
    std::memcpy(&bp, s100.command_bytes, sizeof(bp));
    assert(bp.hdr.opcode == SHIFT_UI4_CMD_BEGIN_PASS && bp.rt_target_id == 0u);
    assert(bp.rt_width == 1280u && bp.rt_height == 720u);
    ShiftUi4CmdDrawFfMesh dm{};
    std::memcpy(&dm, s100.command_bytes + bp.hdr.total_bytes, sizeof(dm));
    assert(dm.hdr.opcode == SHIFT_UI4_CMD_DRAW_FF_MESH);
    assert(dm.material.is_linear_input == 1u);
    assert(Near(dm.material.diffuse[0], SrgbToLinearChannel(0.5f), 1e-5f));
  }

  // Bounded 2-frame empty carry-over for 30Hz/60Hz cadence beats; 3rd empty frame MUST clear.
  rec.ResetFrame(101, 1280, 720);
  assert(rec.BuildCommandStream(0).command_count == 4u);  // carry frame 1
  rec.ResetFrame(102, 1280, 720);
  assert(rec.BuildCommandStream(0).command_count == 4u);  // carry frame 2
  assert(rec.diagnostics().carried_frames == 2u);
  rec.ResetFrame(103, 1280, 720);
  assert(rec.BuildCommandStream(0).command_count == 0u);  // negative control: 3rd empty clears!

  // Verify lavender_ui4_native_elide defaults ON (Wave 3 Zero-Xenos default-on),
  // respects explicit off override (compare=5 lockstep), and elides cleanly ONLY
  // when both enabled and native executor is ready.
  auto& bridge = Ui4PassiveBridge::Instance();
  bridge.SetNativeElideOverrideForTest(-1);
  bridge.ResetElideCounters();
  assert(bridge.IsNativeElideEnabled());
  assert(!bridge.ShouldElideGuestUi4Draw(false));  // negative control: never elide if native not ready
  assert(bridge.ShouldElideGuestUi4Draw(true));

  bridge.SetNativeElideOverrideForTest(0);
  assert(!bridge.IsNativeElideEnabled());
  assert(!bridge.ShouldElideGuestUi4Draw(true));
  bridge.RecordGuestUi4DrawSubmitted();
  assert(bridge.xenos_ui4_draws_submitted() == 1u && bridge.xenos_ui4_draws_elided() == 0u);

  bridge.SetNativeElideOverrideForTest(1);
  assert(bridge.IsNativeElideEnabled());
  assert(!bridge.ShouldElideGuestUi4Draw(false));  // negative control: never elide if native not ready
  assert(bridge.ShouldElideGuestUi4Draw(true));
  bridge.ResetElideCounters();
  bridge.RecordGuestUi4DrawElided();
  assert(bridge.xenos_ui4_draws_elided() == 1u && bridge.xenos_ui4_draws_submitted() == 0u);
  bridge.SetNativeElideOverrideForTest(-1);
}

void TestUi4StreamLatchDt0AndNegativeControls() {
  using lavender_shift::native_renderer::forzatech_bridge::Ui4StreamLatchRing;
  Ui4StreamLatchRing<ShiftUi4FixedFuncCommandStream> latch;

  auto make_stream = [](uint64_t frame_idx, uint32_t count, const std::vector<uint8_t>& buf) {
    ShiftUi4FixedFuncCommandStream s{};
    s.abi_version = SHIFT_UI4_COMMAND_STREAM_ABI_VERSION;
    s.frame_index = frame_idx;
    s.command_count = count;
    s.command_bytes = (count > 0u && !buf.empty()) ? buf.data() : nullptr;
    s.command_bytes_size = (count > 0u && !buf.empty()) ? static_cast<uint32_t>(buf.size()) : 0u;
    return s;
  };

  ShiftUi4FixedFuncCommandStream out{};
  std::vector<uint8_t> out_bytes;

  // NC1: Future-only frame MUST be rejected in lockstep_exact mode (zero N+1 leak!).
  std::vector<uint8_t> b105 = {0xAAu, 0xBBu, 0xCCu, 0xDDu};
  latch.Publish(make_stream(105u, 5u, b105));
  assert(!latch.SelectForFrame(104u, true, out, out_bytes));
  assert(latch.Stats().future_rejected == 1u);

  // Exact dt == 0 selection even when guest has already published frames +1..+3 ahead.
  std::vector<uint8_t> b100 = {0x10u, 0x00u, 0x00u, 0x01u};
  std::vector<uint8_t> b101 = {0x10u, 0x00u, 0x00u, 0x02u};
  std::vector<uint8_t> b102 = {0x10u, 0x00u, 0x00u, 0x03u};
  std::vector<uint8_t> b103 = {0x10u, 0x00u, 0x00u, 0x04u};
  latch.Publish(make_stream(100u, 1u, b100));
  latch.Publish(make_stream(101u, 2u, b101));
  latch.Publish(make_stream(102u, 3u, b102));
  latch.Publish(make_stream(103u, 4u, b103));
  assert(latch.SelectForFrame(100u, true, out, out_bytes));
  assert(out.frame_index == 100u && out.command_count == 1u && out_bytes == b100);
  assert(latch.SelectForFrame(101u, true, out, out_bytes));
  assert(out.frame_index == 101u && out.command_count == 2u && out_bytes == b101);

  // NC2: Explicit empty frame at 104 MUST latch empty (never resurrect 103 or leak 105).
  latch.Publish(make_stream(104u, 0u, {}));
  assert(latch.SelectForFrame(104u, true, out, out_bytes));
  assert(out.frame_index == 104u && out.command_count == 0u && out.command_bytes == nullptr);

  // NC3: Missing frame 107 falls back strictly to newest <= 107 (never future!).
  std::vector<uint8_t> b106 = {0x10u, 0x00u, 0x00u, 0x06u};
  std::vector<uint8_t> b108 = {0x10u, 0x00u, 0x00u, 0x08u};
  latch.Publish(make_stream(106u, 6u, b106));
  latch.Publish(make_stream(108u, 8u, b108));
  assert(latch.SelectForFrame(107u, true, out, out_bytes));
  assert(out.frame_index == 106u && out.command_count == 6u && out_bytes == b106);

  // Wraparound stress across 40 frames.
  latch.Reset();
  for (uint64_t f = 200u; f < 240u; ++f) {
    std::vector<uint8_t> bf = {static_cast<uint8_t>(f & 0xFFu), 0x42u, 0u, 0u};
    latch.Publish(make_stream(f, static_cast<uint32_t>(f - 199u), bf));
  }
  assert(latch.SelectForFrame(230u, true, out, out_bytes));
  assert(out.frame_index == 230u && out_bytes[0] == static_cast<uint8_t>(230u));
  // Evicted old frame 200 must reject future in lockstep.
  assert(!latch.SelectForFrame(200u, true, out, out_bytes));
  assert(latch.Stats().future_rejected == 1u);

  // Free-running empty-frame carry-over (kMaxFreeRunEmptyCarryFrames=8, kMaxLoadingEmptyCarryFrames=300)
  // and HasFrame() positive/negative controls.
  latch.Reset();
  std::vector<uint8_t> b_nonempty = {0x55u, 0x66u, 0x77u, 0x88u};
  latch.Publish(make_stream(500u, 3u, b_nonempty));
  latch.Publish(make_stream(503u, 0u, {}));
  latch.Publish(make_stream(520u, 0u, {}));
  assert(latch.HasFrame(500u, true));
  assert(!latch.HasFrame(501u, true));
  assert(latch.HasFrame(501u, false));
  assert(!latch.HasFrame(499u, false));
  // Gap 3 <= kMaxFreeRunEmptyCarryFrames (8): free-run carries non-empty 500.
  assert(latch.SelectForFrame(503u, false, out, out_bytes));
  assert(out.frame_index == 500u && out.command_count == 3u && out_bytes == b_nonempty);
  // Negative control: lockstep_exact=true MUST return exact empty 503.
  assert(latch.SelectForFrame(503u, true, out, out_bytes));
  assert(out.frame_index == 503u && out.command_count == 0u && out_bytes.empty());
  // Negative control: gap 20 > 8 stays empty under default carry limit.
  assert(latch.SelectForFrame(520u, false, out, out_bytes));
  assert(out.frame_index == 520u && out.command_count == 0u && out_bytes.empty());
  // Loading-screen carry limit (300) carries non-empty 500 free-running, but NOT in lockstep.
  assert(latch.SelectForFrame(520u, false, out, out_bytes,
                              Ui4StreamLatchRing<ShiftUi4FixedFuncCommandStream>::kMaxLoadingEmptyCarryFrames));
  assert(out.frame_index == 500u && out.command_count == 3u && out_bytes == b_nonempty);
  assert(latch.SelectForFrame(520u, true, out, out_bytes,
                              Ui4StreamLatchRing<ShiftUi4FixedFuncCommandStream>::kMaxLoadingEmptyCarryFrames));
  assert(out.frame_index == 520u && out.command_count == 0u && out_bytes.empty());

  // Negative control (defect detector): naive single-slot overwrite leaks future frame.
  ShiftUi4FixedFuncCommandStream single_slot = make_stream(600u, 1u, b_nonempty);
  single_slot = make_stream(601u, 1u, b_nonempty);
  assert(single_slot.frame_index != 600u);
}

void TestAtomicUi4PassAndCommandGroupCommit() {
  Ui4CommandRecorder rec;
  rec.ResetFrame(500u, 1280u, 720u);

  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      10, 0, 0, 0, 0, 1, 1, 0,
      0, 10, 0, 0, 0, 1, 0, 1,
  };

  // Seed committed slot 3 with a full 4-cmd group (BEGIN + 2 draws + END).
  rec.BeginCommandGroup(2u, 3u);
  rec.DrawPrimitive(true, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.DrawPrimitive(true, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndCommandGroup(3u);

  // Start re-recording slot 3 (NOT finished yet!), then play slot 3 concurrently.
  // Double-buffering MUST replay the intact committed 4-cmd group (never a torn 2-cmd group).
  rec.BeginCommandGroup(2u, 3u);
  rec.DrawPrimitive(true, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.PlayCommandGroup(3u);
  assert(rec.diagnostics().torn_group_avoided == 1u);
  assert(rec.BuildCommandStream(0u).command_count == 4u);

  // Consume-on-playback guard: replaying already-consumed slot 3 emits 0 commands (no 2x/3x stack!).
  rec.PlayCommandGroup(3u);
  assert(rec.BuildCommandStream(0u).command_count == 4u);

  // Finish slot 3 cleanly with 1 draw (3 cmds: BEGIN + DRAW + END) and verify atomic publish.
  rec.EndCommandGroup(3u);
  rec.ResetFrame(501u, 1280u, 720u);
  rec.PlayCommandGroup(3u);
  assert(rec.BuildCommandStream(0u).command_count == 3u);

  // Immediate pass staging guard: mid-pass BuildCommandStream MUST NOT expose partial pass,
  // and unbalanced BeginRender MUST NOT carry/stack into the next frame across ResetFrame().
  rec.ResetFrame(502u, 1280u, 720u);
  rec.BeginRender(false, 0u, 0u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  // Mid-pass: 0 visible cmds yet!
  assert(rec.commands().empty());
  // Unbalanced ResetFrame drops uncommitted staging cleanly (tracks torn_pass_deferred).
  rec.ResetFrame(503u, 1280u, 720u);
  assert(rec.diagnostics().torn_pass_deferred == 1u);
  rec.BeginRender(false, 0u, 0u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  // Strictly 1x pass (3 cmds: BEGIN + DRAW + END), never stacked 2x!
  assert(rec.BuildCommandStream(0u).command_count == 3u);
}

void TestFh2Tu2D3dRenderStateByteOffsets() {
  Ui4CommandRecorder rec;
  rec.ResetFrame(600u, 1280u, 720u);
  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      10, 0, 0, 0, 0, 1, 1, 0,
      0, 10, 0, 0, 0, 1, 0, 1,
  };
  rec.BeginRender(false, 0u, 0u);
  // Set depth states (40/44/48), cull (56), blend states (60/72/76/80),
  // alpha-test states (96/100/104), stencil (108), scissor (360) using verified TU2 byte offsets
  // and 0-based Xenos CompareFunction (xenos.h:677) / BlendOp (xenos.h:719) encodings.
  rec.SetRenderState(false, 40u, 1u);   // ZENABLE
  rec.SetRenderState(false, 44u, 6u);   // ZFUNC: Xenos kGreaterEqual(6) -> D3D9 7
  rec.SetRenderState(false, 48u, 0u);   // ZWRITEENABLE = 0
  rec.SetRenderState(false, 56u, 2u);   // CULLMODE = CW (2)
  rec.SetRenderState(false, 60u, 1u);   // ALPHABLENDENABLE = 1
  rec.SetRenderState(false, 72u, 6u);   // SRCBLEND = SRCALPHA
  rec.SetRenderState(false, 76u, 7u);   // DESTBLEND = INVSRCALPHA
  rec.SetRenderState(false, 80u, 0u);   // BLENDOP: Xenos kAdd(0) -> D3D9 1
  rec.SetRenderState(false, 96u, 1u);   // ALPHATESTENABLE = 1
  rec.SetRenderState(false, 100u, 16u); // ALPHAREF = 16
  rec.SetRenderState(false, 104u, 4u);  // ALPHAFUNC: Xenos kGreater(4) -> D3D9 5
  rec.SetRenderState(false, 108u, 1u);  // STENCILENABLE = 1
  rec.SetRenderState(false, 360u, 1u);  // SCISSORENABLE = 1
  // Negative controls: non-primary/non-cull/non-blendop regs MUST NOT clobber primary state!
  rec.SetRenderState(false, 64u, 0u);   // SEPARATEALPHABLENDENABLE
  rec.SetRenderState(false, 84u, 1u);   // SRCBLENDALPHA
  rec.SetRenderState(false, 88u, 1u);   // DESTBLENDALPHA
  rec.SetRenderState(false, 208u, 0u);  // non-cull (must NOT overwrite cull_mode=2!)
  rec.SetRenderState(false, 308u, 1u);  // non-blendop
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);

  const auto& cmds = rec.commands();
  assert(cmds.size() == 3u && cmds[1].opcode == SHIFT_UI4_CMD_DRAW_FF_MESH);
  const auto& rs = cmds[1].ff_mesh.rs;
  // Positive assertions (verifying 0-based Xenos -> 1-based D3D9 conversion + no clobber!):
  assert(rs.z_enable == 1u && rs.z_func == 7u && rs.z_write_enable == 0u);
  assert(rs.cull_mode == 2u);
  assert(rs.alpha_blend_enable == 1u && rs.src_blend == 6u && rs.dst_blend == 7u &&
         rs.blend_op == 1u);
  assert(rs.alpha_test_enable == 1u && rs.alpha_ref == 16u && rs.alpha_func == 5u);
  assert(rs.stencil_enable == 1u && rs.scissor_enable == 1u);

  // Verify Xenos BlendOp non-identity mappings (kMin=2->4, kMax=3->5, kRevSubtract=4->3, kSub=1->2)
  // and ZFUNC kLessEqual(3)->4, plus alpha-test (96/100/104) never clobbering Z (40/44/48).
  rec.ResetFrame(601u, 1280u, 720u);
  rec.BeginRender(false, 0u, 0u);
  rec.SetRenderState(false, 40u, 1u);
  rec.SetRenderState(false, 44u, 3u);   // kLessEqual(3) -> D3D9 4
  rec.SetRenderState(false, 48u, 1u);
  rec.SetRenderState(false, 80u, 4u);   // kRevSubtract(4) -> D3D9 3
  rec.SetRenderState(false, 100u, 128u);
  rec.SetRenderState(false, 96u, 0u);
  rec.SetRenderState(false, 104u, 6u);  // kGreaterEqual(6) -> D3D9 7
  rec.SetRenderState(false, 60u, 0u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  const auto& rs2 = rec.commands()[1].ff_mesh.rs;
  assert(rs2.z_enable == 1u && rs2.z_func == 4u && rs2.z_write_enable == 1u);
  assert(rs2.blend_op == 3u);
  assert(rs2.alpha_test_enable == 0u && rs2.alpha_ref == 128u && rs2.alpha_func == 7u);
  assert(rs2.alpha_blend_enable == 0u);
}

void TestFh2Tu2DigitalGaugeRttPassRoutingAndNegativeControls() {
  Ui4TextureRegistry reg;
  constexpr uint64_t kCarGaugeVa = 0x88110000u;
  constexpr uint64_t kUiGaugeVa = 0x88220000u;
  reg.RegisterRtt(kCarGaugeVa, SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE, "DigitalGaugeTexture", true, 512,
                  288);
  reg.RegisterRtt(kUiGaugeVa, SHIFT_UI4_TEX_RTT_PRESENTATION, "DigitalGaugeTextureUI", true, 1024,
                  576);
  Ui4CommandRecorder rec(&reg);

  const float tri[3 * 8] = {
      104, 190, 0, 0, 0, 1, 0, 0,
      154, 190, 0, 0, 0, 1, 1, 0,
      104, 240, 0, 0, 0, 1, 0, 1,
  };

  // 1. Nested immediate pass: outer Main UI4 (rt_sub=7, matching live FH2 frame 1126!) + inner
  // car DigitalGauge (512x288) -> inner promoted to pass_mode=1u & 512x288, outer remains
  // rt_target_id=0 1280x720, and viewport is restored to 1280x720 after the gauge pass ends.
  rec.ResetFrame(700u, 1280u, 720u);
  rec.SetRtInfo(2u, 7u);
  rec.BeginRender(false, 2u, 0u, 7u);
  rec.SetViewport(false, 0, 0, 1280, 720, 0, 1);
  // Inner DigitalGauge RTT pass (live FH2 frame 1126 reports rt_sub=7 on BeginRender!)
  rec.BeginRender(false, 2u, 0u, 7u);
  assert(rec.PromoteActivePassToOffscreenRtt(false, kCarGaugeVa, 512u, 288u, 1u));
  rec.SetViewport(false, 0, 0, 512, 288, 0, 1);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  // Subsequent main HUD draw MUST inherit restored 1280x720 viewport, not 512x288!
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);

  const auto stream = rec.BuildCommandStream(0u);
  assert(stream.command_count == 6u);  // BEGIN(0), BEGIN(car), DRAW, END(car), DRAW(main), END(0)
  size_t off = 0u;
  auto read_begin = [&]() {
    ShiftUi4CmdBeginPass bp{};
    std::memcpy(&bp, stream.command_bytes + off, sizeof(bp));
    off += bp.hdr.total_bytes;
    return bp;
  };
  auto read_end = [&]() {
    ShiftUi4CmdEndPass ep{};
    std::memcpy(&ep, stream.command_bytes + off, sizeof(ep));
    off += ep.hdr.total_bytes;
    return ep;
  };
  auto read_mesh = [&]() {
    ShiftUi4CmdDrawFfMesh dm{};
    std::memcpy(&dm, stream.command_bytes + off, sizeof(dm));
    off += dm.hdr.total_bytes;
    return dm;
  };
  const auto bp_outer = read_begin();
  assert(bp_outer.rt_target_id == 0u && bp_outer.rt_width == 1280u && bp_outer.rt_height == 720u &&
         bp_outer.pass_mode == 0u);
  const auto bp_car = read_begin();
  assert(bp_car.rt_target_id == kCarGaugeVa && bp_car.rt_width == 512u &&
         bp_car.rt_height == 288u && bp_car.pass_mode == 1u &&
         (bp_car.clear_flags & SHIFT_UI4_CLEAR_COLOR) != 0u);
  const auto dm_car = read_mesh();
  assert(Near(dm_car.rs.viewport[2], 512.0f) && Near(dm_car.rs.viewport[3], 288.0f));
  const auto ep_car = read_end();
  assert(ep_car.rt_target_id == kCarGaugeVa);
  const auto dm_main = read_mesh();
  assert(Near(dm_main.rs.viewport[2], 1280.0f) && Near(dm_main.rs.viewport[3], 720.0f));
  const auto ep_outer = read_end();
  assert(ep_outer.rt_target_id == 0u);

  // 2. Command-group bank DigitalGaugeTextureUI (1024x576, pass_mode=0u) replays cleanly.
  rec.ResetFrame(701u, 1280u, 720u);
  rec.BeginCommandGroup(2u, 3u, 2u);
  assert(rec.PromoteActivePassToOffscreenRtt(true, kUiGaugeVa, 1024u, 576u, 0u));
  rec.SetViewport(true, 0, 0, 1024, 576, 0, 1);
  rec.DrawPrimitive(true, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndCommandGroup(3u);
  rec.PlayCommandGroup(3u);
  const auto ui_stream = rec.BuildCommandStream(0u);
  assert(ui_stream.command_count == 3u);
  off = 0u;
  ShiftUi4CmdBeginPass bp_ui{};
  std::memcpy(&bp_ui, ui_stream.command_bytes, sizeof(bp_ui));
  assert(bp_ui.rt_target_id == kUiGaugeVa && bp_ui.rt_width == 1024u &&
         bp_ui.rt_height == 576u && bp_ui.pass_mode == 0u);

  // 3. Negative control 1: unpromoted rt_sub==2 pass MUST NOT leak onto main rt_target_id=0.
  rec.ResetFrame(702u, 1280u, 720u);
  const uint64_t unprom_before = rec.diagnostics().unpromoted_rtt_passes;
  rec.BeginRender(false, 2u, 0u, 2u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  const auto sup_stream = rec.BuildCommandStream(0u);
  assert(sup_stream.command_count == 0u);
  assert(rec.diagnostics().unpromoted_rtt_passes == unprom_before + 1u);

  // 4. Negative control 2: promotion after a draw has already been emitted MUST fail.
  rec.ResetFrame(703u, 1280u, 720u);
  rec.BeginRender(false, 2u, 0u, 2u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  assert(!rec.PromoteActivePassToOffscreenRtt(false, kCarGaugeVa, 512u, 288u, 1u));
  rec.EndRender(false);

  // 5. Negative control 3: full-canvas 1280x720 pass MUST NOT be hijacked into RTT.
  rec.ResetFrame(704u, 1280u, 720u);
  rec.BeginRender(false, 2u, 0u, 1u);
  assert(!rec.PromoteActivePassToOffscreenRtt(false, kCarGaugeVa, 1280u, 720u, 1u));
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  const auto main_stream = rec.BuildCommandStream(0u);
  assert(main_stream.command_count == 3u);
  ShiftUi4CmdBeginPass bp_main{};
  std::memcpy(&bp_main, main_stream.command_bytes, sizeof(bp_main));
  assert(bp_main.rt_target_id == 0u && bp_main.pass_mode == 0u);
}

void TestFh2Ui4RttKindClassificationAndNegativeControls() {
  using namespace lavender_shift::native_renderer::ui4_bridge;
  // Positive: car DigitalGaugeTexture (512x288) preserves SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE.
  assert(ClassifyFh2Ui4RttKind("DigitalGaugeTexture", 512u, 288u) ==
         SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE);
  assert(ClassifyFh2Ui4RttKind("DigitalGaugeTexture", 0u, 0u) ==
         SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE);
  // Negative controls: UI 1024x576 gauge and unrelated RTTs never masquerade as car gauge.
  assert(ClassifyFh2Ui4RttKind("DigitalGaugeTextureUI", 1024u, 576u) ==
         SHIFT_UI4_TEX_RTT_PRESENTATION);
  assert(ClassifyFh2Ui4RttKind("DigitalGaugeTexture", 1024u, 576u) ==
         SHIFT_UI4_TEX_RTT_PRESENTATION);
  assert(ClassifyFh2Ui4RttKind("map render texture", 512u, 512u) == SHIFT_UI4_TEX_MAP_RT);
  assert(ClassifyFh2Ui4RttKind("UIThumBig", 512u, 288u) == SHIFT_UI4_TEX_RTT_THUMBNAIL);
  assert(ClassifyFh2Ui4RttKind("LiveryTarget", 1024u, 1024u) == SHIFT_UI4_TEX_RTT_LIVERY);
  assert(ClassifyFh2Ui4RttKind("intro.wmv", 1280u, 720u) == SHIFT_UI4_TEX_MOVIE_YUV);

  // Re-registering via ObserveSetTexture path must NOT clobber SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE.
  Ui4TextureRegistry reg;
  reg.RegisterRtt(0x2E729960ull, SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE, "DigitalGaugeTexture", true,
                  512u, 288u);
  reg.RegisterRtt(0x2E729960ull, ClassifyFh2Ui4RttKind("DigitalGaugeTexture", 512u, 288u),
                  "DigitalGaugeTexture", true, 512u, 288u);
  RegisteredUi4Texture out{};
  assert(reg.Resolve(0x2E729960ull, out));
  assert(out.kind == SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE);
}

void TestWave13Ui4ElideGateLogFormatAndZeroXenosPolicies() {
  using namespace lavender_shift::native_renderer::forzatech_bridge;
  auto& bridge = Ui4PassiveBridge::Instance();
  bridge.SetNativeElideOverrideForTests(-1);
  bridge.SetNativeExecutorReady(false);
  bridge.ResetElideCounters();

  // Wave 3 Zero-Xenos default-on contract: lavender_ui4_native_elide defaults ON
  // after 60+ dB L1-L4 live compare=5 verification, while IsNativeElideActive() and
  // IsCaptureOrElideActive() stay strictly FALSE until native_executor_ready_ is set
  // (preventing passive capture overhead or submitted++ spam during Xenos bisect).
  assert(bridge.IsNativeElideEnabled());
  assert(!bridge.IsNativeElideActive());
  assert(!bridge.IsCaptureOrElideActive());

  // Negative control 1: elide=false with executor ready preserves 100% of Xenos draws.
  bridge.SetNativeExecutorReady(true);
  bridge.SetNativeElideOverrideForTests(0);
  assert(!bridge.IsNativeElideActive());
  assert(!bridge.IsCaptureOrElideActive());
  for (int i = 0; i < 5; ++i) {
    assert(!bridge.ShouldElideXenosUi4Draw());
  }
  assert(bridge.xenos_ui4_draws_elided() == 0u);
  assert(bridge.xenos_ui4_draws_submitted() == 5u);

  // Negative control 2: elide=true but native executor NOT ready preserves Xenos draws.
  bridge.ResetElideCounters();
  bridge.SetNativeExecutorReady(false);
  bridge.SetNativeElideOverrideForTests(1);
  assert(!bridge.IsNativeElideActive());
  assert(!bridge.IsCaptureOrElideActive());
  assert(!bridge.ShouldElideXenosUi4Draw());
  assert(bridge.xenos_ui4_draws_elided() == 0u);
  assert(bridge.xenos_ui4_draws_submitted() == 1u);

  // Positive control: elide=true + executor ready elides 100% of Xenos UI4 draws and
  // formats the exact Ui4Elide log line parsed by verify-zero-xenos-lifecycle.py.
  bridge.ResetElideCounters();
  bridge.SetNativeExecutorReady(true);
  bridge.SetNativeElideOverrideForTests(1);
  assert(bridge.IsNativeElideActive());
  assert(bridge.IsCaptureOrElideActive());
  for (int i = 0; i < 12; ++i) {
    assert(bridge.ShouldElideXenosUi4Draw());
  }
  assert(bridge.xenos_ui4_draws_elided() == 12u);
  assert(bridge.xenos_ui4_draws_submitted() == 0u);
  assert(bridge.FormatUi4ElideLogLine(240u) == "Ui4Elide (frame=240): elided=12 submitted=0");

  // Restore defaults.
  bridge.SetNativeElideOverrideForTests(-1);
  bridge.SetNativeExecutorReady(false);
  bridge.ResetElideCounters();

  // Zero-Xenos bypass & HUD composite policy parity with H1.
  assert(ShouldEnableUi4ZeroXenosBypass(true, true, true, 0u, false, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(false, true, true, 0u, false, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(true, false, true, 0u, false, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(true, true, false, 0u, false, false));
  for (uint32_t cmp = 1u; cmp <= 5u; ++cmp) {
    assert(!ShouldEnableUi4ZeroXenosBypass(true, true, true, cmp, false, false));
  }
  assert(!ShouldEnableUi4ZeroXenosBypass(true, true, true, 0u, true, false));
  assert(!ShouldEnableUi4ZeroXenosBypass(true, true, true, 0u, false, true));

  // Verify no double-linearization in SetMaterial (negative control: double-linearized 0.39 -> ~0.015).
  Ui4CommandRecorder rec;
  rec.ResetFrame(800u, 1280u, 720u);
  const float pink_srgb[4] = {0.98f, 0.0f, 0.39f, 1.0f};
  const float zero4[4] = {0, 0, 0, 1};
  const float blur[2] = {0, 0};
  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      10, 0, 0, 0, 0, 1, 1, 0,
      0, 10, 0, 0, 0, 1, 0, 1,
  };
  rec.SetMaterial(false, pink_srgb, pink_srgb, zero4, zero4, 0.0f, 1.0f, blur, false, false);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  assert(rec.commands().size() == 1u);
  const auto& mat = rec.commands()[0].ff_mesh.material;
  assert(mat.is_linear_input == 1u);
  assert(Near(mat.diffuse[2], SrgbToLinearChannel(0.39f), 1e-4f));
  assert(mat.diffuse[2] > 0.10f);
}

void TestSlice1MapPassOpcodesAndNegativeControls() {
  Ui4TextureRegistry reg;
  constexpr uint64_t kMapRtt = 0x88330000u;
  constexpr uint64_t kIconTex = 0x88330010u;
  reg.RegisterRtt(kMapRtt, SHIFT_UI4_TEX_MAP_RT, "map render texture", false, 512u, 512u);
  reg.RegisterXds(kIconTex, "HUD/MapIcons.xds", true, 256u, 256u);

  Ui4CommandRecorder rec(&reg);
  rec.ResetFrame(900u, 1280u, 720u);

  // Record a full RTT map pass (opcodes 11..13) + a FF draw referencing kMapRtt.
  RecordedMapPassBegin mpb{};
  mpb.rtt_stable_id = kMapRtt;
  mpb.width = 512u;
  mpb.height = 512u;
  mpb.use_rtt = 1u;
  mpb.viewport[2] = 512.0f;
  mpb.viewport[3] = 512.0f;
  mpb.viewport[5] = 1.0f;
  mpb.view_proj[0] = mpb.view_proj[5] = mpb.view_proj[10] = mpb.view_proj[15] = 1.0f;
  rec.RecordMapPassBegin(mpb);

  RecordedMapDraw md{};
  md.shader_mode = 2u;  // RenderMap_SignedDistance (0x835FC388)
  md.blend_mode = 0u;
  md.debug_type_id = 0x835FC388u;
  assert(reg.Resolve(kIconTex, md.tex));
  md.chunk_alpha = 0.9f;
  md.vertices = {
      {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, 0xFFFFFFFFu},
      {{10.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, 0xFFFFFFFFu},
      {{0.0f, 10.0f, 0.0f}, {0.0f, 1.0f}, 0xFFFFFFFFu},
  };
  md.indices = {0u, 1u, 2u};
  // Negative control: empty draw is rejected cleanly.
  RecordedMapDraw empty_md{};
  rec.RecordMapDraw(empty_md);
  rec.RecordMapDraw(md);
  rec.RecordMapPassEnd(kMapRtt);

  // Emit a custom map record with extended camera/viewport metadata.
  RecordedCustomDraw cmap{};
  cmap.opcode = SHIFT_UI4_CMD_CUSTOM_MAP;
  cmap.handle = 1u;
  cmap.rtt_stable_id = kMapRtt;
  cmap.use_material_vp = 1u;
  cmap.fov = 45.0f;
  cmap.near_z = 1.0f;
  cmap.far_z = 5000.0f;
  cmap.label = "CUIMapRenderer";
  rec.RecordCustomDetailed(cmap);

  // Reference kMapRtt in a UI4 FF draw so persistent map pass is emitted before the draw.
  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      100, 0, 0, 0, 0, 1, 1, 0,
      0, 100, 0, 0, 0, 1, 0, 1,
  };
  rec.BeginRender(false, 2u, 0u, 1u);
  rec.SetTexture(false, 0u, kMapRtt, true);
  rec.SetTextureColorOp(false, 0u, 4u, 2u, 1u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);

  const auto stream = rec.BuildCommandStream(0u);
  std::vector<ShiftUi4CmdOpcode> ops;
  assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(stream, ops));
  bool saw_begin = false, saw_draw = false, saw_end = false, saw_custom = false;
  for (auto op : ops) {
    if (op == SHIFT_UI4_CMD_MAP_PASS_BEGIN) saw_begin = true;
    if (op == SHIFT_UI4_CMD_MAP_DRAW) saw_draw = true;
    if (op == SHIFT_UI4_CMD_MAP_PASS_END) saw_end = true;
    if (op == SHIFT_UI4_CMD_CUSTOM_MAP) saw_custom = true;
  }
  assert(saw_begin && saw_draw && saw_end && saw_custom);

  // Verify JSON export contains map pass metadata.
  const std::string json = rec.ExportFrameJson();
  assert(json.find("\"shader_mode\":2") != std::string::npos);

  // Negative control: unreferenced RTT map pass on a subsequent frame MUST NOT emit MAP_PASS_*.
  rec.ResetFrame(901u, 1280u, 720u);
  rec.BeginRender(false, 2u, 0u, 1u);
  rec.ClearTexture(false, 0u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  const auto stream2 = rec.BuildCommandStream(0u);
  ops.clear();
  assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(stream2, ops));
  for (auto op : ops) {
    assert(op != SHIFT_UI4_CMD_MAP_PASS_BEGIN && op != SHIFT_UI4_CMD_MAP_DRAW &&
           op != SHIFT_UI4_CMD_MAP_PASS_END);
  }
}

void TestMinimapAndSelectMapPassIsolationAndIconParity() {
  Ui4TextureRegistry reg;
  constexpr uint64_t kMapRtt = 0x88770000u;
  constexpr uint64_t kMinimapSheet = 0x88770010u;
  constexpr uint64_t kSelectSheet = 0x88770020u;
  constexpr uint64_t kRawIconTex = 0x88770030u;
  reg.RegisterRtt(kMapRtt, SHIFT_UI4_TEX_MAP_RT, "map render texture", false, 1280u, 720u);
  reg.RegisterXds(kMinimapSheet, "Map/icons/MapIcons/EN/MapIconSheetSmall.xds", true, 512u, 512u);
  reg.RegisterXds(kSelectSheet, "Map/icons/MapIcons/EN/MapIconSheet.xds", true, 1024u, 1024u);
  std::vector<uint8_t> raw_px(2u * 2u * 4u, 0xFFu);
  reg.RegisterRawRgba(kRawIconTex, 2u, 2u, raw_px, true, "Map/icons/raw_icon.xds");

  RegisteredUi4Texture minimap_tex{}, select_tex{}, raw_tex{};
  assert(reg.Resolve(kMinimapSheet, minimap_tex));
  assert(reg.Resolve(kSelectSheet, select_tex));
  assert(reg.Resolve(kRawIconTex, raw_tex));

  Ui4CommandRecorder rec(&reg);
  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      200, 0, 0, 0, 0, 1, 1, 0,
      0, 200, 0, 0, 0, 1, 0, 1,
  };
  auto make_icon_draw = [](const RegisteredUi4Texture& t) {
    RecordedMapDraw md{};
    md.shader_mode = 2u;
    md.blend_mode = 0u;
    md.chunk_alpha = 1.0f;
    md.tex = t;
    md.vertices = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, 0xFFFFFFFFu},
        {{16.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, 0xFFFFFFFFu},
        {{0.0f, 16.0f, 0.0f}, {0.0f, 1.0f}, 0xFFFFFFFFu},
    };
    md.indices = {0u, 1u, 2u};
    return md;
  };

  // Frame 1: HUD minimap (use_rtt=1) emits raw RGBA upload BEFORE MAP_PASS_BEGIN and uses
  // exact guest map RTT stable_id + MapIconSheetSmall.xds.
  rec.ResetFrame(940u, 1280u, 720u);
  RecordedMapPassBegin mp_hud{};
  mp_hud.rtt_stable_id = kMapRtt;
  mp_hud.width = 1280u;
  mp_hud.height = 720u;
  mp_hud.use_rtt = 1u;
  rec.RecordMapPassBegin(mp_hud);
  rec.RecordMapDraw(make_icon_draw(minimap_tex));
  rec.RecordMapDraw(make_icon_draw(raw_tex));
  rec.RecordMapPassEnd(kMapRtt);
  rec.BeginRender(false, 2u, 0u, 1u);
  rec.SetTexture(false, 0u, kMapRtt, true);
  rec.SetTextureColorOp(false, 0u, 4u, 2u, 1u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);

  const auto s1 = rec.BuildCommandStream(0u);
  std::vector<ShiftUi4CmdOpcode> ops1;
  assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(s1, ops1));
  assert(ops1.size() >= 6u);
  assert(ops1[0] == SHIFT_UI4_CMD_UPLOAD_RGBA_TEX);
  assert(ops1[1] == SHIFT_UI4_CMD_MAP_PASS_BEGIN);
  assert(ops1[2] == SHIFT_UI4_CMD_MAP_DRAW);
  assert(ops1[3] == SHIFT_UI4_CMD_MAP_DRAW);
  assert(ops1[4] == SHIFT_UI4_CMD_MAP_PASS_END);

  // Frame 2: Player opens SELECT World Map (use_rtt=0, MapIconSheet.xds) while HUD minimap
  // is hidden (no kMapRtt draw). Inline SELECT pass MUST NOT erase the committed RTT minimap pass.
  rec.ResetFrame(941u, 1280u, 720u);
  RecordedMapPassBegin mp_sel{};
  mp_sel.rtt_stable_id = 0u;
  mp_sel.use_rtt = 0u;
  rec.RecordMapPassBegin(mp_sel);
  rec.RecordMapDraw(make_icon_draw(select_tex));
  rec.RecordMapPassEnd(0u);
  rec.BeginRender(false, 2u, 0u, 1u);
  rec.ClearTexture(false, 0u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);

  const std::string j2 = rec.ExportFrameJson();
  assert(j2.find("MapIconSheet.xds") != std::string::npos);
  assert(j2.find("MapIconSheetSmall.xds") == std::string::npos);

  // Frame 3: Player closes SELECT World Map and returns to driving; HUD minimap references
  // kMapRtt before the next CUIMapRenderer::Render runs. Preserved HUD RTT pass MUST emit
  // MapIconSheetSmall.xds and inline SELECT pass MUST NOT leak.
  rec.ResetFrame(942u, 1280u, 720u);
  rec.BeginRender(false, 2u, 0u, 1u);
  rec.SetTexture(false, 0u, kMapRtt, true);
  rec.SetTextureColorOp(false, 0u, 4u, 2u, 1u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);

  const std::string j3 = rec.ExportFrameJson();
  assert(j3.find("MapIconSheetSmall.xds") != std::string::npos);
  assert(j3.find("MapIconSheet.xds") == std::string::npos);

  // Frame 4 (Negative control): Pause menu references neither kMapRtt nor inline CUSTOM_MAP ->
  // ZERO map passes emitted.
  rec.ResetFrame(943u, 1280u, 720u);
  rec.BeginRender(false, 2u, 0u, 1u);
  rec.ClearTexture(false, 0u);
  rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
  rec.EndRender(false);
  const auto s4 = rec.BuildCommandStream(0u);
  std::vector<ShiftUi4CmdOpcode> ops4;
  assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(s4, ops4));
  for (auto op : ops4) {
    assert(op != SHIFT_UI4_CMD_MAP_PASS_BEGIN && op != SHIFT_UI4_CMD_MAP_DRAW &&
           op != SHIFT_UI4_CMD_MAP_PASS_END);
  }
}

void TestSlice2WmvColorGradeAndRawRgbaUpload() {
  // Verify retail BT.709 / BT.601 color-grade constants & PWL curve.
  const auto c709 = BuildWmvColorGradeConstants(true, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.5f);
  const auto c601 = BuildWmvColorGradeConstants(false, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.5f);
  assert(ValidateWmvColorGradeConstants(c709));
  assert(ValidateWmvColorGradeConstants(c601));
  assert(!Near(c709.c0[1], c601.c0[1], 0.05f));

  // Negative control: invalid luma scale fails validation.
  auto bad_c = c709;
  bad_c.c0[0] = -1.0f;
  assert(!ValidateWmvColorGradeConstants(bad_c));

  // Xenos PWL encode sanity: 0->0, 1->255, monotonic.
  assert(LinearToXenosPwlU8(0.0f) == 0u);
  assert(LinearToXenosPwlU8(1.0f) == 255u);
  assert(LinearToXenosPwlU8(0.5f) > LinearToXenosPwlU8(0.1f));

  // Convert a 4x4 synthetic YUV420 frame (mid-gray Y=128, V=128, U=128) to RGBA8.
  std::vector<uint8_t> y_plane(4u * 4u, 128u);
  std::vector<uint8_t> u_plane(2u * 2u, 128u);
  std::vector<uint8_t> v_plane(2u * 2u, 128u);
  std::vector<uint8_t> rgba;
  ConvertGuestYuv420ToRgba(y_plane.data(), 4u, v_plane.data(), 2u, u_plane.data(), 2u, 4u, 4u,
                           c709, rgba);
  assert(rgba.size() == 4u * 4u * 4u);
  assert(rgba[3] == 255u);
  // Neutral chroma => R, G, B match closely.
  assert(std::abs(int(rgba[0]) - int(rgba[1])) <= 2 && std::abs(int(rgba[1]) - int(rgba[2])) <= 2);

  // Verify RegisterRawRgba emits SHIFT_UI4_CMD_UPLOAD_RGBA_TEX (opcode 9) once per version,
  // skips duplicate frames, and re-emits when raw_version bumps.
  Ui4TextureRegistry reg;
  constexpr uint64_t kMovieTex = 0x88440000u;
  reg.RegisterRtt(kMovieTex, SHIFT_UI4_TEX_MOVIE_YUV, "FH2_Intro.wmv", false, 4u, 4u);
  reg.RegisterRawRgba(kMovieTex, 4u, 4u, rgba, /*is_srgb=*/true, "FH2_Intro.wmv");
  RegisteredUi4Texture rinfo{};
  assert(reg.Resolve(kMovieTex, rinfo));
  assert(rinfo.kind == SHIFT_UI4_TEX_RAW_RGBA && rinfo.raw_version == 1u);

  Ui4CommandRecorder rec(&reg);
  const float tri[3 * 8] = {
      0, 0, 0, 0, 0, 1, 0, 0,
      128, 0, 0, 0, 0, 1, 1, 0,
      0, 128, 0, 0, 0, 1, 0, 1,
  };
  auto run_frame = [&](uint64_t f) {
    rec.ResetFrame(f, 1280u, 720u);
    rec.BeginRender(false, 2u, 0u, 1u);
    rec.SetTexture(false, 0u, kMovieTex, true);
    rec.SetTextureColorOp(false, 0u, 4u, 2u, 1u);
    rec.DrawPrimitive(false, 4u, 0u, 1u, 3u, reinterpret_cast<const uint8_t*>(tri), sizeof(tri));
    rec.EndRender(false);
    const auto s = rec.BuildCommandStream(0u);
    std::vector<ShiftUi4CmdOpcode> ops;
    assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(s, ops));
    size_t uploads = 0u;
    for (auto op : ops) {
      if (op == SHIFT_UI4_CMD_UPLOAD_RGBA_TEX) ++uploads;
    }
    return uploads;
  };
  assert(run_frame(910u) == 1u);  // first upload
  assert(run_frame(911u) == 0u);  // cached, no redundant upload
  reg.RegisterRawRgba(kMovieTex, 4u, 4u, rgba, /*is_srgb=*/true, "FH2_Intro.wmv");
  assert(run_frame(912u) == 1u);  // version bumped -> re-uploaded!
  rec.ResetUploadedTextureCache();
  assert(run_frame(913u) == 1u);  // cache cleared -> re-uploaded!

  // Consumer-ACK mode: unacknowledged frames (e.g. boot/loading frames dropped before
  // native rendering starts) MUST keep emitting UPLOAD_RGBA_TEX until the GPU consumer
  // confirms delivery via AcknowledgeSubmittedFrame(frame_index).
  rec.ResetUploadedTextureCache();
  rec.SetRequireUploadAck(true);
  assert(run_frame(603u) == 1u);  // boot frame, not yet consumed by native GPU
  assert(run_frame(604u) == 1u);  // still unacknowledged -> must re-emit
  assert(run_frame(638u) == 1u);  // first native frame receives the upload
  rec.AcknowledgeSubmittedFrame(638u);
  assert(run_frame(639u) == 0u);  // acknowledged -> zero redundant uploads
  reg.RegisterRawRgba(kMovieTex, 4u, 4u, rgba, /*is_srgb=*/true, "FH2_Intro.wmv");
  assert(run_frame(640u) == 1u);  // version bump -> re-emits until ACKed
  assert(run_frame(641u) == 1u);  // frame 640 dropped -> still re-emits
  rec.AcknowledgeSubmittedFrame(641u);
  assert(run_frame(642u) == 0u);  // ACKed -> stops re-emitting
}

void TestSlice3PresentationCustomExtWire() {
  Ui4CommandRecorder rec;
  rec.ResetFrame(920u, 1280u, 720u);
  RecordedCustomDraw cp{};
  cp.opcode = SHIFT_UI4_CMD_CUSTOM_PRESENT;
  cp.handle = 3u;
  cp.rtt_stable_id = 0x88550000u;
  cp.mask_tex_id = 0x88550010u;
  cp.lighting_preset_id = 2u;
  cp.rotate_90 = 1u;
  cp.fov = 20.0f;
  cp.near_z = 0.25f;
  cp.far_z = 500.0f;
  cp.label = "CUI4PresentationRenderer";
  rec.RecordCustomDetailed(cp);

  const auto s = rec.BuildCommandStream(0u);
  assert(s.command_count == 1u);
  std::vector<ShiftUi4CmdOpcode> ops;
  assert(Ui4CommandRecorder::ParseBinaryStreamOpcodes(s, ops));
  assert(ops.size() == 1u && ops[0] == SHIFT_UI4_CMD_CUSTOM_PRESENT);
  ShiftUi4CmdCustomPresent cwire{};
  std::memcpy(&cwire, s.command_bytes, sizeof(cwire));
  assert(cwire.hdr.total_bytes >= sizeof(cwire) + sizeof(ShiftUi4CustomPresentExt));
}

void TestSlice4SimpleModelGeometryAndOverlayBytes() {
  // Verify ComputeSimpleModelFitScale (FH2 TU2 0x82DD4430, threshold 1e-8f at 0x8200F4E4).
  SimpleModelTransformParams tp{};
  tp.world[0] = tp.world[5] = tp.world[10] = tp.world[15] = 1.0f;
  tp.view[0] = tp.view[5] = tp.view[10] = tp.view[15] = 1.0f;
  tp.proj[0] = tp.proj[5] = tp.proj[10] = tp.proj[15] = 1.0f;
  tp.fit_scale[0] = 2.0f;
  tp.fit_scale[1] = 2.0f;
  tp.fit_scale[2] = 2.0f;
  tp.aabb_min[0] = -1.0f;
  tp.aabb_min[1] = -2.0f;
  tp.aabb_min[2] = -0.5f;
  tp.aabb_max[0] = 1.0f;
  tp.aabb_max[1] = 2.0f;
  tp.aabb_max[2] = 0.5f;
  tp.fit_to_bounds = true;
  // Dominant axis is Y (extent = 4.0) => fit_scale[1] / 4.0 = 0.5f.
  assert(Near(ComputeSimpleModelFitScale(tp.aabb_min, tp.aabb_max, tp.fit_scale, tp.fit_to_bounds),
              0.5f));

  // Negative control: degenerate AABB (< 1e-8f) does NOT divide by zero.
  SimpleModelTransformParams deg = tp;
  deg.aabb_min[0] = deg.aabb_max[0] = 0.0f;
  deg.aabb_min[1] = deg.aabb_max[1] = 0.0f;
  deg.aabb_min[2] = deg.aabb_max[2] = 0.0f;
  assert(Near(
      ComputeSimpleModelFitScale(deg.aabb_min, deg.aabb_max, deg.fit_scale, deg.fit_to_bounds),
      1.0f));

  float wvp[16]{};
  ComputeSimpleModelWvp(tp, wvp);
  assert(Near(wvp[15], 1.0f));

  float rgba[4]{};
  UnpackGuestArgbBeToRgba(0x80FF4020u, rgba);
  assert(Near(rgba[0], 1.0f, 1e-3f) && Near(rgba[3], 128.0f / 255.0f, 1e-3f));

  // Expand a 4-vertex triangle strip (X360 prim_type=5) into 6 overlay32 vertices (2 triangles).
  uint8_t vb_be[4 * 20]{};
  auto put_v = [&](size_t idx, float x, float y, float z, float u, float v) {
    WriteBeF32(vb_be + idx * 20 + 0, x);
    WriteBeF32(vb_be + idx * 20 + 4, y);
    WriteBeF32(vb_be + idx * 20 + 8, z);
    WriteBeF32(vb_be + idx * 20 + 12, u);
    WriteBeF32(vb_be + idx * 20 + 16, v);
  };
  put_v(0, 0, 0, 0, 0, 0);
  put_v(1, 1, 0, 0, 1, 0);
  put_v(2, 0, 1, 0, 0, 1);
  put_v(3, 1, 1, 0, 1, 1);
  const uint16_t strip_ib[4] = {0, 1, 2, 3};
  std::vector<uint8_t> out_vb;
  uint32_t out_cnt = 0u;
  assert(ExpandSimpleModelIndexedToOverlay32(vb_be, sizeof(vb_be), 20u,
                                             reinterpret_cast<const uint8_t*>(strip_ib), 4u, false,
                                             5u, out_vb, out_cnt));
  assert(out_cnt == 6u && out_vb.size() == 6u * 32u);

  // Negative control: OOB index in strip MUST be skipped -> returns false when no valid tris remain.
  const uint16_t bad_ib[3] = {0, 1, 99};
  std::vector<uint8_t> bad_vb;
  uint32_t bad_cnt = 0u;
  assert(!ExpandSimpleModelIndexedToOverlay32(vb_be, sizeof(vb_be), 20u,
                                              reinterpret_cast<const uint8_t*>(bad_ib), 3u, false,
                                              4u, bad_vb, bad_cnt));

  // Verify DRAW_OVERLAY wire record embeds the real expanded vertex bytes (not zeroed fallback!).
  Ui4CommandRecorder rec;
  rec.ResetFrame(930u, 1280u, 720u);
  RecordedOverlayDraw ov{};
  ov.prim_type = "quad";
  ov.vertex_count = out_cnt;
  ov.vertex_bytes = out_vb;
  rec.OverlayDraw(ov);
  const auto s = rec.BuildCommandStream(0u);
  assert(s.command_count == 1u);
  ShiftUi4CmdDrawOverlay dov{};
  std::memcpy(&dov, s.command_bytes, sizeof(dov));
  assert(dov.hdr.opcode == SHIFT_UI4_CMD_DRAW_OVERLAY && dov.vertex_count == 6u);
  float vx1 = 0.0f;
  std::memcpy(&vx1, s.command_bytes + sizeof(dov) + 32u, sizeof(vx1));
  assert(Near(vx1, 1.0f));
}

#if defined(LAVENDER_UI4_FULL_SLICE_CPP_TESTS) && LAVENDER_UI4_FULL_SLICE_CPP_TESTS
void TestSlice3PresentationShowroomFh2() {
  using namespace lavender_shift::native_renderer::forzatech_bridge;
  // Verify FH2 verified constants & studio track mapping.
  assert(kGuestUi4ForzaUiManagerPtrAddr == 0x8342220Cu);
  assert(kPresMgrSlotsBeginOfs == 4856u && kPresMgrSlotsEndOfs == 4860u);
  assert(kGuestThumbnailManagerPtrAddr == 0x83427808u);
  assert(ResolveInteractiveShowroomTrackId("UIAutoshow") == 300u);
  assert(ResolveInteractiveShowroomTrackId("UIPaintshop") == 301u);
  assert(ResolveInteractiveShowroomTrackId("UIWorkshop") == 304u);
  // Negative controls: thumbnail studios & open world must NOT route as interactive showroom!
  assert(ResolveInteractiveShowroomTrackId("UIThumbnail") == 0u);
  assert(ResolveInteractiveShowroomTrackId("UIThumBig") == 0u);
  assert(ResolveInteractiveShowroomTrackId("Anthem") == 0u);
  assert(ResolveThumbnailStudioTrackId("UIThumbnail") == 302u);
  assert(ResolveThumbnailStudioTrackId("UIThumBig") == 303u);

  // Build synthetic big-endian guest memory proving DecodePresentationShowroom reads
  // ForzaUI::CUI4ForzaUIManager (0x8342220C -> +4856..+4860) and env-map ready byte (+50).
  struct FakeGuest {
    std::vector<uint8_t> mem;
    enum : uint32_t {
      kBaseVa = 0x10000u,
      kMgrVa = 0x10100u,
      kSlotsVecVa = 0x11F00u,
      kSlotsVa = 0x12000u,
      kSceneVa = 0x13000u,
      kCarVa = 0x14000u,
      kDrawCtxVa = 0x16000u,
    };
    static bool Read(void* u, uint32_t addr, void* out, size_t n) {
      auto* self = static_cast<FakeGuest*>(u);
      if (addr == kGuestUi4ForzaUiManagerPtrAddr && n == 4u) {
        WriteBe32(static_cast<uint8_t*>(out), kMgrVa);
        return true;
      }
      if (addr == kGuestThumbnailManagerPtrAddr && n == 4u) {
        WriteBe32(static_cast<uint8_t*>(out), 0u);
        return true;
      }
      if (addr < kBaseVa || addr + n > kBaseVa + self->mem.size()) return false;
      std::memcpy(out, self->mem.data() + (addr - kBaseVa), n);
      return true;
    }
    static bool Write(void* u, uint32_t addr, const void* src, size_t n) {
      auto* self = static_cast<FakeGuest*>(u);
      if (addr < kBaseVa || addr + n > kBaseVa + self->mem.size()) return false;
      std::memcpy(self->mem.data() + (addr - kBaseVa), src, n);
      return true;
    }
  };
  FakeGuest g;
  g.mem.assign(0x10000u, 0u);
  auto write_u32 = [&](uint32_t va, uint32_t val) {
    WriteBe32(g.mem.data() + (va - FakeGuest::kBaseVa), val);
  };
  auto write_str = [&](uint32_t va, const char* s) {
    const size_t n = std::strlen(s);
    std::memcpy(g.mem.data() + (va - FakeGuest::kBaseVa), s, n);
    WriteBe32(g.mem.data() + (va - FakeGuest::kBaseVa) + 16u, static_cast<uint32_t>(n));
    WriteBe32(g.mem.data() + (va - FakeGuest::kBaseVa) + 20u, 15u);
  };
  write_u32(FakeGuest::kMgrVa + kPresMgrSlotsBeginOfs, FakeGuest::kSlotsVecVa);
  write_u32(FakeGuest::kMgrVa + kPresMgrSlotsEndOfs, FakeGuest::kSlotsVecVa + 4u);
  write_u32(FakeGuest::kSlotsVecVa, FakeGuest::kSlotsVa);
  write_u32(FakeGuest::kSlotsVa + kPresSlotSceneMgrOfs, FakeGuest::kSceneVa);
  write_u32(FakeGuest::kSlotsVa + kPresSlotCarOfs, FakeGuest::kCarVa);
  g.mem[FakeGuest::kSceneVa - FakeGuest::kBaseVa + kSceneMgrLoaded48Ofs] = 1u;
  g.mem[FakeGuest::kSceneVa - FakeGuest::kBaseVa + kSceneMgrStreamed49Ofs] = 1u;
  g.mem[FakeGuest::kSceneVa - FakeGuest::kBaseVa + kSceneMgrEnvMapReady50Ofs] = 0u;
  write_str(FakeGuest::kSceneVa + kPresSceneTrackNameOfs, "UIAutoshow");
  write_u32(FakeGuest::kCarVa + kPresCarIdOfs, 412u);
  write_str(FakeGuest::kCarVa + kPresCarMediaNameOfs, "AUD_R8_13");
  g.mem[FakeGuest::kCarVa - FakeGuest::kBaseVa + kPresCarVisibleOfs] = 1u;
  WriteBeF32(g.mem.data() + (FakeGuest::kCarVa - FakeGuest::kBaseVa) + kPresCarAlphaOfs, 1.0f);

  assert(!IsGuestThumbnailGeneratorActive(&FakeGuest::Read, &g));
  assert(AdvancePresentationShowroomEnvMapReady(&FakeGuest::Read, &FakeGuest::Write, &g) == 1u);
  assert(g.mem[FakeGuest::kSceneVa - FakeGuest::kBaseVa + kSceneMgrEnvMapReady50Ofs] == 1u);

  PresentationShowroomSnapshot st{};
  assert(DecodePresentationShowroom(&FakeGuest::Read, &g, FakeGuest::kMgrVa, FakeGuest::kDrawCtxVa,
                                    1000u, st));
  assert(st.track_id == 300u && st.car_id == 412u && std::string(st.media_name) == "AUD_R8_13");

  // Negative control: degenerate all-zero draw context fails camera build cleanly.
  float zero_m[16]{};
  double vp[16]{}, eye[3]{};
  float fov = 0.0f, near_z = 0.0f, p00 = 0.0f, p11 = 0.0f;
  assert(!BuildVulkanShowroomCameraFromDrawContext(zero_m, zero_m, zero_m, 16.0f / 9.0f, vp, eye,
                                                   fov, near_z, p00, p11));
}

void TestSlice5LiveryBakerAndNegativeControls() {
  // Verify sRGB -> linear, triangle rasterization, masked section blit, base composite,
  // downsample, and tiled writeback + negative controls.
  assert(Near(LiverySrgbToLinear(0.0f), 0.0f));
  assert(Near(LiverySrgbToLinear(1.0f), 1.0f));
  assert(LiverySrgbToLinear(0.5f) < 0.25f);

  LiveryLeafDraw leaf{};
  leaf.vinyl_color[0] = 1.0f;
  leaf.vinyl_color[1] = 0.0f;
  leaf.vinyl_color[2] = 0.0f;
  leaf.vinyl_color[3] = 0.5f;
  leaf.vertices = {
      {-1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
      {3.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f},
      {-1.0f, 3.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
  };
  std::vector<float> side_buf;
  assert(RasterizeLiveryLeavesPremul({leaf}, 4u, 4u, side_buf));
  assert(side_buf.size() == 4u * 4u * 4u);
  assert(Near(side_buf[0], 0.5f, 1e-3f) && Near(side_buf[3], 0.5f, 1e-3f));

  // Blit with a 50% K8 mask into a 4x4 atlas.
  std::vector<uint8_t> mask_k8(16u, 128u);
  std::vector<float> atlas(4u * 4u * 4u, 0.0f);
  LiveryBlitSectionParams bp{};
  bp.width = 4u;
  bp.height = 4u;
  bp.mask_width = 4u;
  bp.mask_height = 4u;
  bp.mask_k8 = mask_k8.data();
  assert(BlitSectionToLiveryAtlas(side_buf.data(), 4u, 4u, atlas, 4u, 4u, bp));
  assert(atlas[0] > 0.20f && atlas[0] < 0.30f);

  // Composite over solid linear blue base (0,0,1,1) -> red + attenuated blue.
  std::vector<float> base_tex(4u * 4u * 4u, 0.0f);
  for (size_t i = 0u; i < 16u; ++i) {
    base_tex[i * 4u + 2u] = 1.0f;
    base_tex[i * 4u + 3u] = 1.0f;
  }
  std::vector<float> composed;
  assert(CompositeLiveryOverBase(atlas.data(), base_tex.data(), 4u, 4u, 1.0f, true, composed));
  assert(composed[0] > 0.20f && composed[2] < 0.80f && Near(composed[3], 1.0f));

  // Downsample 4x4 -> 2x2.
  std::vector<uint8_t> down;
  uint32_t dw = 0u, dh = 0u;
  assert(UnpremultiplyAndDownsample2x(side_buf.data(), 4u, 4u, down, dw, dh));
  assert(dw == 2u && dh == 2u && down.size() == 2u * 2u * 4u && down[0] >= 250u);

  // Tiled livery fetch parse + pack + negative control (unsupported format 0x01 rejected).
  const uint32_t valid_fetch[3] = {
      (1u << 31u) | (1u << 22u),  // tiled=1, pitch=32
      0x00100000u | (2u << 6u) | 0x06u,  // phys=0x100000, endian=2, fmt=k_8_8_8_8
      (31u) | (31u << 13u),       // 32x32
  };
  uint32_t phys = 0u, w = 0u, h = 0u, pitch = 0u, fmt = 0u, bytes = 0u;
  assert(ParseGuestTiledLiveryFetch(valid_fetch, phys, w, h, pitch, fmt, bytes));
  assert(phys == 0x00100000u && w == 32u && h == 32u && bytes == 32u * 32u * 4u);
  std::vector<uint8_t> dst_tiled(bytes, 0u);
  std::vector<uint8_t> src_rgba(32u * 32u * 4u, 0xCCu);
  assert(PackRgba8IntoGuestTiledLivery(w, h, pitch, fmt, dst_tiled.data(), dst_tiled.size(),
                                       src_rgba.data()));
  const uint32_t bad_fetch[3] = {
      (1u << 31u) | (1u << 22u), 0x00100000u | (2u << 6u) | 0x01u, 31u | (31u << 13u)};
  assert(!ParseGuestTiledLiveryFetch(bad_fetch, phys, w, h, pitch, fmt, bytes));
}

void TestSlice6ProfileThumbnailAndWriteback() {
  // Verify FH2 Title ID 4D530AA4 & path parser + negative controls.
  assert(kFh2ProfileTitleId == "4D530AA4");
  std::string xuid, fname;
  assert(ParseProfileThumbnailXdcPath("E0000123456789AB:\\thumbnails\\thumbnail_0.xdc", xuid,
                                      fname));
  assert(xuid == "E0000123456789AB" && fname == "thumbnail_0.xdc");
  // Negative controls: path traversal & non-profile paths MUST be rejected.
  assert(!ParseProfileThumbnailXdcPath("E0000123456789AB:\\thumbnails\\..\\secret.xdc", xuid,
                                       fname));
  assert(!ParseProfileThumbnailXdcPath("game:\\HUD\\BIGPANE01.xds", xuid, fname));

  // Verify tiled RGBA8 writeback normal & rot90=true + negative controls.
  const uint32_t fetch[6] = {
      (1u << 31u) | (1u << 22u) | 2u,     // tiled=1, pitch=32, type=2 (texture)
      0x00200000u | (2u << 6u) | 0x06u,   // phys=0x200000, endian=2, fmt=k_8_8_8_8
      (31u) | (31u << 13u),               // 32x32
      (2u << 1u) | (1u << 4u) | (0u << 7u) | (3u << 10u),
      0u,
      (1u << 9u),                         // dim_type=1 (2D)
  };
  GuestTiledRgba8Info info{};
  assert(ParseGuestTiledRgba8Fetch(fetch, 32u, 32u, info));
  assert(info.phys_addr == 0x00200000u && info.pitch == 32u && info.layout_bytes == 32u * 32u * 4u);
  // Negative control: non-2D fetch rejected.
  uint32_t bad_fetch_dim[6];
  std::memcpy(bad_fetch_dim, fetch, sizeof(fetch));
  bad_fetch_dim[5] = 0u;
  GuestTiledRgba8Info bad_info{};
  assert(!ParseGuestTiledRgba8Fetch(bad_fetch_dim, 32u, 32u, bad_info));

  std::vector<uint8_t> phys_mem(info.layout_bytes, 0u);
  std::vector<uint8_t> src(16u * 8u * 4u, 0x80u);
  assert(PackRgba8IntoGuestTiledTexture(info, phys_mem.data(), phys_mem.size(), src.data(), 16u,
                                        8u, 0u, 0u, /*rot90=*/false, /*clear_full_texture=*/true));
  assert(PackRgba8IntoGuestTiledTexture(info, phys_mem.data(), phys_mem.size(), src.data(), 16u,
                                        8u, 4u, 4u, /*rot90=*/true, /*clear_full_texture=*/false));
  // Negative control: destination rect exceeding texture bounds MUST fail loudly.
  assert(!PackRgba8IntoGuestTiledTexture(info, phys_mem.data(), phys_mem.size(), src.data(), 32u,
                                         32u, 8u, 8u, /*rot90=*/false, false));
}
#endif

}  // namespace

int main() {
  TestStageOpTablesAndMath();
  TestTextureRegistryZeroFallback();
  TestDualBankAndCommandGroupRing();
  TestFh2Tu2TextRenderInfo188BDecoder();
  TestGuestTextureResourceDecoder();
  TestFh2Tu2DrawTextCompleteParamsAndVbIbDecoders();
  TestGuestSlotSyncCarryOverLinearFlagAndNativeElide();
  TestUi4StreamLatchDt0AndNegativeControls();
  TestAtomicUi4PassAndCommandGroupCommit();
  TestFh2Tu2D3dRenderStateByteOffsets();
  TestFh2Tu2DigitalGaugeRttPassRoutingAndNegativeControls();
  TestFh2Ui4RttKindClassificationAndNegativeControls();
  TestWave13Ui4ElideGateLogFormatAndZeroXenosPolicies();
  TestSlice1MapPassOpcodesAndNegativeControls();
  TestMinimapAndSelectMapPassIsolationAndIconParity();
  TestSlice2WmvColorGradeAndRawRgbaUpload();
  TestSlice3PresentationCustomExtWire();
  TestSlice4SimpleModelGeometryAndOverlayBytes();
#if defined(LAVENDER_UI4_FULL_SLICE_CPP_TESTS) && LAVENDER_UI4_FULL_SLICE_CPP_TESTS
  TestSlice3PresentationShowroomFh2();
  TestSlice5LiveryBakerAndNegativeControls();
  TestSlice6ProfileThumbnailAndWriteback();
#endif
  std::cout << "fh2_ui4_bridge_tests: ALL PASS\n";
  return 0;
}
