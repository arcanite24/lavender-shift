#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "ui/hostui/fh1_archive.h"
#include "ui/hostui/ui4_scene_loader.h"

namespace {

using lavender_shift::hostui::Affine2D;
using lavender_shift::hostui::BakeUi4MaterialTexture;
using lavender_shift::hostui::ComputeNodeWorldMatrix;
using lavender_shift::hostui::Fh1Archive;
using lavender_shift::hostui::LoadUi4Scene;
using lavender_shift::hostui::LoadUi4SceneFromBuffers;
using lavender_shift::hostui::Ui4Scene;

void WriteBeF32(std::vector<uint8_t>& buf, size_t offset, float v) {
  uint32_t u = 0;
  std::memcpy(&u, &v, sizeof(u));
  buf[offset + 0] = uint8_t((u >> 24) & 0xFFu);
  buf[offset + 1] = uint8_t((u >> 16) & 0xFFu);
  buf[offset + 2] = uint8_t((u >> 8) & 0xFFu);
  buf[offset + 3] = uint8_t(u & 0xFFu);
}

void CheckRetailScene() {
  const std::filesystem::path game_root = ".local/game/disc";
  const auto ui_zip_path = game_root / "media" / "UI.zip";
  const auto horizon_zip_path = game_root / "media" / "ui" / "textures" / "Horizon.zip";
  const auto ui_tex_zip_path = game_root / "media" / "ui" / "Textures.zip";
  if (!std::filesystem::exists(ui_zip_path) || !std::filesystem::exists(horizon_zip_path)) {
    std::printf("SKIP retail FH2 838_I_PRO_OPTIONS_SET_DIFFICULTY check (no local game archives)\n");
    return;
  }

  auto ui_zip = Fh1Archive::Open(ui_zip_path);
  auto horizon_zip = Fh1Archive::Open(horizon_zip_path);
  auto ui_tex_zip = Fh1Archive::Open(ui_tex_zip_path);
  assert(ui_zip && horizon_zip);

  const auto fbf = ui_zip->Read("Scenes/ui4/838_I_PRO_OPTIONS_SET_DIFFICULTY.fbf");
  const auto bsg = ui_zip->Read("Scenes/ui4/838_I_PRO_OPTIONS_SET_DIFFICULTY.bsg");
  const auto bgf = ui_zip->Read("Scenes/ui4/838_I_PRO_OPTIONS_SET_DIFFICULTY.bgf");
  assert(fbf && bsg && bgf);

  const auto scene = LoadUi4Scene(*ui_zip, "838_I_PRO_OPTIONS_SET_DIFFICULTY");
  assert(scene.has_value());
  // Verified FH2 retail 838_I_PRO_OPTIONS_SET_DIFFICULTY counts.
  assert(scene->nodes.size() == 383u);
  assert(scene->materials.size() == 131u);
  assert(scene->spinner_slots.size() == Ui4Scene::kMaxSpinnerSlots);
  assert(scene->blade_idx >= 0);
  assert(scene->title_tape_idx >= 0);
  assert(scene->title_text_idx >= 0);
  assert(scene->title_prev_text_idx >= 0);
  assert(scene->title_bg_idx >= 0);
  assert(scene->menu_backer_idx >= 0);
  assert(scene->desc_group_idx >= 0);
  assert(scene->desc_title_idx >= 0);
  assert(scene->desc_body_idx >= 0);
  assert(scene->desc_title_backer_idx >= 0);
  assert(scene->desc_backer_idx >= 0);
  assert(scene->nav_idx >= 0);
  assert(scene->nav_pointer_idx >= 0);
  assert(scene->nav_rail_rect_idx >= 0);
  assert(scene->footer_idx >= 0);
  assert(scene->bg_fade_idx >= 0);
  assert(scene->button_grad_idx >= 0);
  assert(scene->help_slots.size() >= 2u);

  // Signature vertical scrollbar rotation (-pi/2).
  const float nav_rot = scene->nodes[size_t(scene->nav_idx)].rot[2];
  assert(nav_rot >= -1.58f && nav_rot <= -1.56f);

  // BGF pivot sync on spinner arrows + FH2 SelectBar/Divider presence.
  const auto& slot0 = scene->spinner_slots[0];
  assert(slot0.select_bar >= 0 && slot0.divider >= 0);
  assert(slot0.arrow_prev_quad >= 0 && slot0.arrow_next_quad >= 0);
  const auto& prev_arrow = scene->nodes[size_t(slot0.arrow_prev_quad)];
  const auto& next_arrow = scene->nodes[size_t(slot0.arrow_next_quad)];
  assert(std::fabs(prev_arrow.pivot[0] - 50.0f) < 0.01f);
  assert(std::fabs(prev_arrow.pivot[1] + 50.0f) < 0.01f);
  assert(std::fabs(next_arrow.pivot[0] + 50.0f) < 0.01f);
  assert(std::fabs(next_arrow.pivot[1] + 50.0f) < 0.01f);

  // All 102 texture references resolve across Horizon.zip (93) + media/ui/Textures.zip (9).
  size_t tex_count = 0;
  for (const auto& mat : scene->materials) {
    for (const auto& tb : mat.textures) {
      assert(!tb.member.empty());
      if (tb.in_ui_textures) {
        assert(ui_tex_zip && ui_tex_zip->Contains(tb.member));
      } else {
        assert(horizon_zip->Contains(tb.member));
      }
      ++tex_count;
    }
  }
  assert(tex_count == 102u);

  // Verify baking succeeds for ScreenTitleBg (Textures.zip) and OPT_BAR_ARROW (Horizon.zip).
  {
    const int32_t title_mat = scene->nodes[size_t(scene->title_bg_idx)].material_index;
    assert(title_mat >= 0);
    const auto baked = BakeUi4MaterialTexture(scene->materials[size_t(title_mat)], *horizon_zip,
                                              ui_tex_zip ? &*ui_tex_zip : nullptr);
    assert(baked && baked->image.width > 0 && baked->image.height > 0);
    const int32_t arrow_mat = scene->nodes[size_t(slot0.arrow_next_quad)].material_index;
    assert(arrow_mat >= 0);
    const auto arrow_baked = BakeUi4MaterialTexture(
        scene->materials[size_t(arrow_mat)], *horizon_zip, ui_tex_zip ? &*ui_tex_zip : nullptr);
    assert(arrow_baked);
    uint64_t opaque_px = 0;
    for (size_t i = 3; i < arrow_baked->image.rgba.size(); i += 4) {
      if (arrow_baked->image.rgba[i] > 128u) ++opaque_px;
    }
    assert(opaque_px > 50u);
    std::printf("  textures baked OK: ScreenTitleBg (%ux%u), arrow opaque px=%llu\n",
                baked->image.width, baked->image.height,
                static_cast<unsigned long long>(opaque_px));
  }

  // Verify projected interactive text anchors stay inside the 90% safe area [64..1216] x [36..684].
  auto check_safe = [&](int32_t node_idx, const char* name) {
    assert(node_idx >= 0);
    const Affine2D m = ComputeNodeWorldMatrix(*scene, node_idx);
    float ux = 0.0f, uy = 0.0f;
    m.TransformPoint(0.0f, 0.0f, ux, uy);
    const float sx = 640.0f + ux;
    const float sy = 360.0f - uy;
    assert(sx >= 64.0f && sx <= 1216.0f && sy >= 36.0f && sy <= 684.0f);
    std::printf("  safe OK: %s (%.1f, %.1f)\n", name, sx, sy);
  };
  check_safe(scene->title_prev_text_idx, "TitleTapeText_Previous");
  check_safe(scene->title_text_idx, "TitleTapeText");
  check_safe(scene->spinner_slots[0].label, "Row0 Label");
  check_safe(scene->spinner_slots[9].label, "Row9 Label");
  check_safe(scene->desc_title_idx, "Description Title");
  check_safe(scene->help_slots[0].text, "HelpButton0 Text");
  check_safe(scene->help_slots[1].text, "HelpButton1 Text");

  // NC1: Truncated / corrupted FBF fails cleanly.
  std::vector<uint8_t> bad_fbf(fbf->begin(), fbf->begin() + std::min<size_t>(fbf->size(), 32u));
  assert(!LoadUi4SceneFromBuffers(bad_fbf, *bsg, *bgf, true).has_value());
  std::printf("  NC1 PASS: truncated FBF rejected\n");

  // NC2: Mutating DIFFICULTY_SPINNER_ITEM BSG pos.y by -56 shifts screen Y by +56.
  std::vector<uint8_t> shifted_bsg = *bsg;
  const size_t row0_off = 48u + size_t(slot0.root) * 96u;
  const float orig_y = scene->nodes[size_t(slot0.root)].pos[1];
  WriteBeF32(shifted_bsg, row0_off + 16u, orig_y - 56.0f);
  const auto shifted_scene = LoadUi4SceneFromBuffers(*fbf, shifted_bsg, *bgf, true);
  assert(shifted_scene.has_value());
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  ComputeNodeWorldMatrix(*scene, slot0.root).TransformPoint(0.0f, 0.0f, x0, y0);
  ComputeNodeWorldMatrix(*shifted_scene, slot0.root).TransformPoint(0.0f, 0.0f, x1, y1);
  const float blade_rot = scene->nodes[size_t(scene->blade_idx)].rot[2];
  const float screen_dy = (360.0f - y1) - (360.0f - y0);
  const float expected_dy = 56.0f * std::cos(blade_rot);
  assert(std::fabs(screen_dy - expected_dy) < 0.5f);
  std::printf("  NC2 PASS: BSG mutation shifted screen Y by %.2f px (expected %.2f)\n", screen_dy,
              expected_dy);

  // NC3: Disabling BGF pivot sync shifts BUTTON_ARROW_PREV/Front_Body significantly.
  const auto unsynced = LoadUi4SceneFromBuffers(*fbf, *bsg, *bgf, false);
  assert(unsynced.has_value());
  float ax0 = 0.0f, ay0 = 0.0f, ax1 = 0.0f, ay1 = 0.0f;
  ComputeNodeWorldMatrix(*scene, slot0.arrow_prev_quad).TransformPoint(0.0f, 0.0f, ax0, ay0);
  ComputeNodeWorldMatrix(*unsynced, slot0.arrow_prev_quad).TransformPoint(0.0f, 0.0f, ax1, ay1);
  const float dist = std::hypot(ax1 - ax0, ay1 - ay0);
  assert(dist > 4.0f);
  std::printf("  NC3 PASS: omitting BGF pivot sync shifted arrow quad by %.2f px\n", dist);
}

void CheckSyntheticNegativeControls() {
  const std::vector<uint8_t> empty;
  assert(!LoadUi4SceneFromBuffers(empty, empty, empty, true).has_value());
  const Affine2D m =
      Affine2D::Multiply(Affine2D::Translate(10.0f, 20.0f), Affine2D::Scale(2.0f, 3.0f));
  float x = 0.0f, y = 0.0f;
  m.TransformPoint(5.0f, -4.0f, x, y);
  assert(std::fabs(x - 20.0f) < 1e-4f);
  assert(std::fabs(y - 8.0f) < 1e-4f);
}

}  // namespace

int main() {
  CheckSyntheticNegativeControls();
  CheckRetailScene();
  std::printf("lavender_shift_ui4_menu_scene_tests: PASS\n");
  return 0;
}
