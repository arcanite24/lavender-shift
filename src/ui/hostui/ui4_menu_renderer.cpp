#include "ui/hostui/ui4_menu_renderer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include <rex/logging.h>
#include <rex/ui/immediate_drawer.h>

#include "ui/hostui/fh1_archive.h"
#include "ui/hostui/painter.h"

namespace lavender_shift::hostui {
namespace {

using rex::ui::ImmediateTextureFilter;

// Retail point-to-pixel scale verified for Forza Horizon UI4 vector fonts at 1280x720.
constexpr float kPointToPixel = 4.0f / 3.0f;

// Verified retail BGF colors from FH2 838_I_PRO_OPTIONS_SET_DIFFICULTY.bgf:
// - MenuBacker:    #F5F5F5 (0.96, 0.96, 0.96)
// - SelectBar:     #FF5724 (1.00, 0.34, 0.14)
// - Divider:       #E0E0E0 (0.88, 0.88, 0.88)
// - Slate panels:  #292E33 (0.16, 0.18, 0.20)
// - Title text:    #262626 (0.15, 0.15, 0.15) on white ScreenTitleBg
constexpr uint32_t kFh2MenuBacker = Rgba(245, 245, 245, 245);
constexpr uint32_t kFh2SelectBar = Rgba(255, 87, 36, 255);
constexpr uint32_t kFh2Divider = Rgba(224, 224, 224, 255);
constexpr uint32_t kFh2RowText = Rgba(41, 46, 51, 255);
constexpr uint32_t kFh2RowTextDisabled = Rgba(41, 46, 51, 96);
constexpr uint32_t kFh2TitleText = Rgba(38, 38, 38, 255);
constexpr uint32_t kFh2TitleBg = Rgba(255, 255, 255, 245);
constexpr uint32_t kFh2DescHeaderBg = Rgba(41, 46, 51, 245);
constexpr uint32_t kFh2DescBodyBg = Rgba(41, 46, 51, 178);
constexpr uint32_t kFh2DescText = Rgba(245, 245, 245, 255);
constexpr uint32_t kFh2NavRail = Rgba(41, 46, 51, 64);
constexpr uint32_t kFh2NavPointer = Rgba(255, 87, 36, 230);
constexpr uint32_t kFh2ButtonGrad = Rgba(255, 255, 255, 115);
constexpr uint32_t kFh2BgFade = Rgba(0, 0, 0, 80);

// Legacy pill-scene palette (when rendering an FH1-style 838 scene).
constexpr uint32_t kLegacyFocusedPill = Rgba(250, 0, 100, 255);
constexpr uint32_t kLegacyUnfocusedPill = Rgba(33, 33, 33, 240);
constexpr uint32_t kLegacyEmptyPill = Rgba(33, 33, 33, 128);
constexpr uint32_t kLegacyRowText = Rgba(233, 233, 233, 255);
constexpr uint32_t kLegacyDisabledText = Rgba(233, 233, 233, 96);
constexpr uint32_t kLegacyDescHeaderBg = Rgba(224, 224, 224, 255);
constexpr uint32_t kLegacyDescHeaderText = Rgba(33, 33, 33, 255);
constexpr uint32_t kLegacyDescPanelBg = Rgba(15, 15, 15, 230);
constexpr uint32_t kLegacyDescBodyText = Rgba(192, 192, 192, 255);
constexpr uint32_t kLegacyButtonPillBg = Rgba(33, 33, 33, 240);
constexpr uint32_t kLegacyTapeDark = Rgba(14, 14, 16, 255);
constexpr uint32_t kLegacyNavRail = Rgba(33, 33, 33, 220);

constexpr uint32_t kFocusedText = Rgba(255, 255, 255, 255);
constexpr uint32_t kButtonText = Rgba(245, 245, 245, 255);
constexpr uint32_t kOrange = Rgba(255, 106, 19, 255);
constexpr uint32_t kBgNoiseTint = Rgba(0, 0, 0, 48);
constexpr uint32_t kWhite = Rgba(255, 255, 255, 255);

Ui4FontFace MapFontFace(std::string_view font_name) {
  if (font_name.find("horizon_e") != std::string_view::npos) return Ui4FontFace::kDisplay;
  if (font_name.find("horizon_d") != std::string_view::npos) return Ui4FontFace::kHeading;
  if (font_name.find("horizon_a") != std::string_view::npos) return Ui4FontFace::kBody;
  return Ui4FontFace::kLabel;
}

float TextPixels(const Ui4Node& node, float fallback_pt) {
  const float pt = node.text ? float(node.text->size) : fallback_pt;
  return pt * kPointToPixel;
}

float TextAlign(const Ui4Node& node, float fallback_align) {
  if (!node.text) return fallback_align;
  if (node.text->horz_align == 1u) return 0.5f;
  if (node.text->horz_align == 2u) return 1.0f;
  return 0.0f;
}

template <typename Row>
std::string_view RowDescription(const Row& row) {
  if constexpr (requires(const Row& r) { r.description; }) {
    return row.description;
  } else {
    return {};
  }
}

void ExpandHitRect(Ui4RowHitRect& rect, const Affine2D& world_ui4, float half_w, float half_h,
                   const Ui4MenuDrawContext& ctx) {
  const float xs[4] = {-half_w, half_w, half_w, -half_w};
  const float ys[4] = {-half_h, -half_h, half_h, half_h};
  for (int i = 0; i < 4; ++i) {
    float ux = 0.0f, uy = 0.0f, wx = 0.0f, wy = 0.0f;
    world_ui4.TransformPoint(xs[i], ys[i], ux, uy);
    ctx.ToWindowPoint(ux, uy, wx, wy);
    rect.x0 = std::min(rect.x0, wx);
    rect.y0 = std::min(rect.y0, wy);
    rect.x1 = std::max(rect.x1, wx);
    rect.y1 = std::max(rect.y1, wy);
  }
}

uint32_t LerpColor(uint32_t a, uint32_t b, float t) {
  t = std::clamp(t, 0.0f, 1.0f);
  auto ch = [t](uint32_t x, uint32_t y) -> uint32_t {
    return uint32_t(float(x) + (float(y) - float(x)) * t + 0.5f);
  };
  return Rgba(ch(a & 0xFFu, b & 0xFFu), ch((a >> 8) & 0xFFu, (b >> 8) & 0xFFu),
              ch((a >> 16) & 0xFFu, (b >> 16) & 0xFFu),
              ch((a >> 24) & 0xFFu, (b >> 24) & 0xFFu));
}

}  // namespace

Ui4MenuRenderer::Ui4MenuRenderer(Ui4Scene scene, std::vector<MaterialGpu> materials)
    : scene_(std::move(scene)), materials_(std::move(materials)) {}

std::unique_ptr<Ui4MenuRenderer> Ui4MenuRenderer::Create(rex::ui::ImmediateDrawer& drawer,
                                                         const Fh1Archive& ui_archive,
                                                         const Fh1Archive& horizon_archive,
                                                         const Fh1Archive* ui_textures_archive) {
  auto scene = LoadUi4Scene(ui_archive, "838_I_PRO_OPTIONS_SET_DIFFICULTY");
  if (!scene || scene->spinner_slots.empty() ||
      (scene->title_text_idx < 0 && scene->title_prev_text_idx < 0)) {
    REXLOG_WARN("UI4 menu renderer: failed to load 838_I_PRO_OPTIONS_SET_DIFFICULTY");
    return nullptr;
  }

  std::vector<MaterialGpu> materials(scene->materials.size());
  size_t loaded_count = 0;
  for (size_t i = 0; i < scene->materials.size(); ++i) {
    const auto baked =
        BakeUi4MaterialTexture(scene->materials[i], horizon_archive, ui_textures_archive);
    if (!baked) continue;
    materials[i].crop_scale_x = baked->crop_scale_x;
    materials[i].crop_scale_y = baked->crop_scale_y;
    materials[i].crop_tx = baked->crop_tx;
    materials[i].crop_ty = baked->crop_ty;
    materials[i].texture = drawer.CreateTexture(int(baked->image.width), int(baked->image.height),
                                                ImmediateTextureFilter::kLinear, false,
                                                baked->image.rgba.data());
    if (materials[i].texture) {
      ++loaded_count;
    }
  }
  REXLOG_INFO(
      "UI4 menu renderer loaded 838_I_PRO_OPTIONS_SET_DIFFICULTY ({} nodes, {} spinner rows, "
      "{}/{} material textures baked)",
      scene->nodes.size(), scene->spinner_slots.size(), loaded_count, scene->materials.size());
  return std::unique_ptr<Ui4MenuRenderer>(
      new Ui4MenuRenderer(std::move(*scene), std::move(materials)));
}

void Ui4MenuRenderer::OnAdjust(int direction) {
  if (direction < 0) {
    arrow_nudge_l_ = 5.0f;
  } else if (direction > 0) {
    arrow_nudge_r_ = 5.0f;
  }
}

void Ui4MenuRenderer::ResetAnimation() {
  last_screen_ = nullptr;
  last_frame_time_ = {};
  arrow_nudge_l_ = 0.0f;
  arrow_nudge_r_ = 0.0f;
}

void Ui4MenuRenderer::DrawModelNode(int32_t node_idx, uint32_t color,
                                    std::span<const Ui4LocalOverride> overrides,
                                    Ui4MenuDrawContext& ctx) const {
  if (node_idx < 0 || size_t(node_idx) >= scene_.nodes.size()) return;
  const Ui4Node& node = scene_.nodes[size_t(node_idx)];
  rex::ui::ImmediateTexture* tex = nullptr;
  float crop_sx = 1.0f;
  float crop_sy = 1.0f;
  float crop_tx = 0.0f;
  float crop_ty = 0.0f;
  if (node.material_index >= 0 && size_t(node.material_index) < materials_.size()) {
    const MaterialGpu& mat = materials_[size_t(node.material_index)];
    tex = mat.texture.get();
    crop_sx = mat.crop_scale_x;
    crop_sy = mat.crop_scale_y;
    crop_tx = mat.crop_tx;
    crop_ty = mat.crop_ty;
  }
  Affine2D m = ComputeNodeWorldMatrix(scene_, node_idx, overrides);
  if (std::fabs(crop_sx - 1.0f) > 1e-4f || std::fabs(crop_sy - 1.0f) > 1e-4f ||
      std::fabs(crop_tx) > 1e-4f || std::fabs(crop_ty) > 1e-4f) {
    m = Affine2D::Multiply(m, Affine2D::Multiply(Affine2D::Translate(crop_tx, crop_ty),
                                                 Affine2D::Scale(crop_sx, crop_sy)));
  }
  ctx.DrawTransformedQuad(m, 50.0f, 50.0f, color, tex);
}

void Ui4MenuRenderer::DrawTitleTape(const MenuScreen& screen, Ui4MenuDrawContext& ctx) const {
  std::vector<Ui4LocalOverride> overrides(scene_.nodes.size());
  const bool fh2_title = scene_.title_bg_idx >= 0;
  const int32_t title_node_idx =
      (fh2_title && scene_.title_prev_text_idx >= 0) ? scene_.title_prev_text_idx
                                                     : scene_.title_text_idx;

  if (title_node_idx >= 0) {
    const Ui4Node& tnode = scene_.nodes[size_t(title_node_idx)];
    const float px = TextPixels(tnode, fh2_title ? 28.0f : 40.0f);
    const Ui4FontFace face = tnode.text ? MapFontFace(tnode.text->font) : Ui4FontFace::kDisplay;
    const float text_w = ctx.MeasureText(face, px, screen.title());
    if (fh2_title) {
      // ScreenTitleBg starts at 441 px wide; grow rightward when a title is wider.
      const float base_w = 380.0f;
      if (text_w > base_w) {
        const float extra = std::min(text_w - base_w, 320.0f);
        auto& ov = overrides[size_t(scene_.title_bg_idx)];
        ov.active = true;
        ov.sx = (441.0f + extra) / 441.0f;
        ov.dx = extra * 0.5f;
      }
    } else {
      const float base_w = 240.0f;
      if (text_w > base_w) {
        const float extra = std::min(text_w - base_w, 260.0f);
        if (scene_.title_dirt_idx >= 0) {
          auto& ov = overrides[size_t(scene_.title_dirt_idx)];
          ov.active = true;
          ov.sx = (620.0f + extra) / 620.0f;
          ov.dx = extra * 0.5f;
        }
        if (scene_.title_crisp_idx >= 0) {
          auto& ov = overrides[size_t(scene_.title_crisp_idx)];
          ov.active = true;
          ov.dx = extra * 0.5f;
        }
        if (scene_.title_smudge_idx >= 0) {
          auto& ov = overrides[size_t(scene_.title_smudge_idx)];
          ov.active = true;
          ov.dx = extra * 0.5f;
        }
      }
    }
  }

  if (fh2_title) {
    DrawModelNode(scene_.title_bg_idx, kFh2TitleBg, overrides, ctx);
  } else {
    DrawModelNode(scene_.title_dirt_idx, kLegacyTapeDark, overrides, ctx);
    DrawModelNode(scene_.title_smudge_idx, kLegacyTapeDark, overrides, ctx);
    DrawModelNode(scene_.title_crisp_idx, kLegacyTapeDark, overrides, ctx);
    DrawModelNode(scene_.title_clipon_idx, kLegacyTapeDark, overrides, ctx);
    DrawModelNode(scene_.title_clipon2_idx, kLegacyTapeDark, overrides, ctx);
  }

  if (title_node_idx >= 0) {
    const Ui4Node& tnode = scene_.nodes[size_t(title_node_idx)];
    const Ui4FontFace face = tnode.text ? MapFontFace(tnode.text->font) : Ui4FontFace::kDisplay;
    const float px = TextPixels(tnode, fh2_title ? 28.0f : 40.0f);
    const Affine2D m = ComputeNodeWorldMatrix(scene_, title_node_idx, overrides);
    const uint32_t color = fh2_title ? kFh2TitleText : kLegacyRowText;
    ctx.DrawTextTransformed(face, px, screen.title(), m, color, TextAlign(tnode, 0.0f), true);
  }
}

void Ui4MenuRenderer::DrawRowsAndNav(const MenuScreen& screen,
                                     std::vector<Ui4RowHitRect>& out_row_rects,
                                     Ui4MenuDrawContext& ctx, float dt_sec) {
  const auto& rows = screen.rows();
  const size_t slot_count = scene_.spinner_slots.size();
  out_row_rects.assign(rows.size(), Ui4RowHitRect{0.0f, 0.0f, -1.0f, -1.0f});

  size_t first = 0;
  if (rows.size() > slot_count && screen.focus() >= slot_count / 2) {
    first = std::min(screen.focus() - slot_count / 2, rows.size() - slot_count);
  }

  const float target_vis =
      rows.size() > 0 ? float(screen.focus() - std::min(screen.focus(), first)) : 0.0f;
  const float blend = 1.0f - std::exp(-std::clamp(dt_sec, 0.0f, 0.1f) * 24.0f);
  focus_anim_ += (target_vis - focus_anim_) * blend;
  arrow_nudge_l_ = std::max(0.0f, arrow_nudge_l_ - dt_sec * 35.0f);
  arrow_nudge_r_ = std::max(0.0f, arrow_nudge_r_ - dt_sec * 35.0f);

  const bool fh2_list = scene_.menu_backer_idx >= 0 ||
                        (!scene_.spinner_slots.empty() && scene_.spinner_slots[0].select_bar >= 0);

  if (scene_.menu_backer_idx >= 0) {
    DrawModelNode(scene_.menu_backer_idx, kFh2MenuBacker, {}, ctx);
  }

  std::vector<Ui4LocalOverride> overrides(scene_.nodes.size());

  // Pass 1: Row backgrounds / selection highlights / hairlines.
  for (size_t s = 0; s < slot_count; ++s) {
    const Ui4SpinnerSlot& slot = scene_.spinner_slots[s];
    const size_t row_idx = first + s;
    if (row_idx >= rows.size()) {
      if (!fh2_list) {
        DrawModelNode(slot.empty_left, kLegacyEmptyPill, {}, ctx);
        DrawModelNode(slot.empty_right, kLegacyEmptyPill, {}, ctx);
      }
      continue;
    }
    const bool focused = (row_idx == screen.focus());
    const float prox =
        focused ? 1.0f : std::clamp(1.0f - std::fabs(float(s) - focus_anim_), 0.0f, 0.25f);

    Ui4RowHitRect rect{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                       -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    if (slot.select_bar >= 0) {
      if (focused) {
        DrawModelNode(slot.select_bar, kFh2SelectBar, {}, ctx);
      } else if (prox > 0.02f) {
        DrawModelNode(slot.select_bar, Fade(kFh2SelectBar, prox * 0.45f), {}, ctx);
      }
      if (!focused && slot.divider >= 0 && row_idx + 1 < rows.size()) {
        DrawModelNode(slot.divider, kFh2Divider, {}, ctx);
      }
      ExpandHitRect(rect, ComputeNodeWorldMatrix(scene_, slot.select_bar), 50.0f, 50.0f, ctx);
    } else {
      const uint32_t bar_color =
          focused ? kLegacyFocusedPill
                  : LerpColor(kLegacyUnfocusedPill, kLegacyFocusedPill, prox * 0.6f);
      DrawModelNode(slot.sel_left, bar_color, {}, ctx);
      DrawModelNode(slot.sel_right, bar_color, {}, ctx);
      if (slot.sel_left >= 0) {
        ExpandHitRect(rect, ComputeNodeWorldMatrix(scene_, slot.sel_left), 50.0f, 50.0f, ctx);
      }
      if (slot.sel_right >= 0) {
        ExpandHitRect(rect, ComputeNodeWorldMatrix(scene_, slot.sel_right), 50.0f, 50.0f, ctx);
      }
    }
    if (rect.x1 > rect.x0) {
      out_row_rects[row_idx] = rect;
    }
  }

  // Pass 2: Row labels, values, RESTART badges, and OPT_BAR_ARROW arrows.
  for (size_t s = 0; s < slot_count; ++s) {
    const size_t row_idx = first + s;
    if (row_idx >= rows.size()) break;
    const Ui4SpinnerSlot& slot = scene_.spinner_slots[s];
    const MenuRow& row = rows[row_idx];
    const bool focused = (row_idx == screen.focus());
    const bool enabled = row.is_enabled();
    const uint32_t text_color =
        !enabled ? (fh2_list ? kFh2RowTextDisabled : kLegacyDisabledText)
                 : (focused ? kFocusedText : (fh2_list ? kFh2RowText : kLegacyRowText));

    float label_width = 0.0f;
    if (slot.label >= 0) {
      const Ui4Node& lnode = scene_.nodes[size_t(slot.label)];
      const Ui4FontFace face = lnode.text ? MapFontFace(lnode.text->font) : Ui4FontFace::kHeading;
      label_width = ctx.DrawTextTransformed(face, TextPixels(lnode, 12.0f), row.label,
                                            ComputeNodeWorldMatrix(scene_, slot.label), text_color,
                                            TextAlign(lnode, 0.0f), true);
    }

    if (row.value && slot.current >= 0) {
      const Ui4Node& vnode = scene_.nodes[size_t(slot.current)];
      const Ui4FontFace face = vnode.text ? MapFontFace(vnode.text->font) : Ui4FontFace::kLabel;
      const std::string val_text = row.value();
      ctx.DrawTextTransformed(face, TextPixels(vnode, 12.0f), val_text,
                              ComputeNodeWorldMatrix(scene_, slot.current), text_color,
                              TextAlign(vnode, 0.5f), true);
    }

    if (focused && row.adjust && enabled) {
      if (slot.arrow_prev_quad >= 0) {
        auto& ov = overrides[size_t(slot.arrow_prev_quad)];
        ov.active = true;
        ov.dx = -arrow_nudge_l_;
        DrawModelNode(slot.arrow_prev_quad, kWhite, overrides, ctx);
        ov.active = false;
      }
      if (slot.arrow_next_quad >= 0) {
        auto& ov = overrides[size_t(slot.arrow_next_quad)];
        ov.active = true;
        ov.dx = arrow_nudge_r_;
        DrawModelNode(slot.arrow_next_quad, kWhite, overrides, ctx);
        ov.active = false;
      }
    }

    const bool pending = row.restart_pending && row.restart_pending();
    if (row.restart_required || pending) {
      const uint32_t badge_color =
          pending ? (focused ? kWhite : kOrange)
                  : (fh2_list ? kFh2RowTextDisabled : kLegacyDisabledText);
      if (fh2_list && slot.label >= 0) {
        // In FH2's 838 scene, Text_Percent sits outside MenuBacker over DescBacker;
        // place RESTART inline after the label so it stays inside the row bar.
        const Affine2D badge_m = Affine2D::Multiply(ComputeNodeWorldMatrix(scene_, slot.label),
                                                    Affine2D::Translate(label_width + 10.0f, 0.0f));
        ctx.DrawTextTransformed(Ui4FontFace::kLabel, 10.0f * kPointToPixel, "RESTART", badge_m,
                                badge_color, 0.0f, true);
      } else if (slot.percent >= 0) {
        const Ui4Node& pnode = scene_.nodes[size_t(slot.percent)];
        const Ui4FontFace face = pnode.text ? MapFontFace(pnode.text->font) : Ui4FontFace::kLabel;
        ctx.DrawTextTransformed(face, TextPixels(pnode, 12.0f) * 0.85f, "RESTART",
                                ComputeNodeWorldMatrix(scene_, slot.percent), badge_color, 0.0f,
                                true);
      }
    }
  }

  // Pass 3: Vertical NAV_POSITION_INDICATOR scrollbar on left edge of list.
  if (scene_.nav_idx >= 0) {
    if (scene_.nav_rail_rect_idx >= 0) {
      DrawModelNode(scene_.nav_rail_rect_idx, kFh2NavRail, {}, ctx);
    } else {
      DrawModelNode(scene_.nav_rail_lcap_idx, kLegacyNavRail, {}, ctx);
      DrawModelNode(scene_.nav_rail_mid_idx, kLegacyNavRail, {}, ctx);
      DrawModelNode(scene_.nav_rail_rcap_idx, kLegacyNavRail, {}, ctx);
    }
    if (scene_.nav_pointer_idx >= 0) {
      const float frac = rows.size() > 1 ? float(screen.focus()) / float(rows.size() - 1) : 0.0f;
      // NAV_POSITION_INDICATOR is rotated -pi/2 so local +X runs down the list.
      const float travel = scene_.nav_rail_rect_idx >= 0 ? 371.0f : 252.0f;
      std::vector<Ui4LocalOverride> nav_ov(scene_.nodes.size());
      nav_ov[size_t(scene_.nav_pointer_idx)].active = true;
      nav_ov[size_t(scene_.nav_pointer_idx)].dx = frac * travel;
      DrawModelNode(scene_.nav_pointer_idx, fh2_list ? kFh2NavPointer : kLegacyFocusedPill, nav_ov,
                    ctx);
      DrawModelNode(scene_.nav_pointer_spec_idx, Fade(kWhite, 0.5f), nav_ov, ctx);
    }
  }
}

void Ui4MenuRenderer::DrawDescriptionCard(const MenuScreen& screen,
                                          Ui4MenuDrawContext& ctx) const {
  if (scene_.desc_group_idx < 0) return;

  const bool fh2_desc = scene_.desc_backer_idx >= 0 || scene_.desc_title_backer_idx >= 0;
  if (fh2_desc) {
    DrawModelNode(scene_.desc_backer_idx, kFh2DescBodyBg, {}, ctx);
    DrawModelNode(scene_.desc_title_backer_idx, kFh2DescHeaderBg, {}, ctx);
  } else {
    DrawModelNode(scene_.desc_panel_idx, kLegacyDescPanelBg, {}, ctx);
    DrawModelNode(scene_.desc_pill_idx, kLegacyDescHeaderBg, {}, ctx);
    DrawModelNode(scene_.desc_clipon_idx, kLegacyDescHeaderBg, {}, ctx);
  }

  const auto& rows = screen.rows();
  const MenuRow* focused_row = screen.focus() < rows.size() ? &rows[screen.focus()] : nullptr;
  const std::string heading = focused_row ? focused_row->label : screen.title();

  if (scene_.desc_title_idx >= 0) {
    const Ui4Node& tnode = scene_.nodes[size_t(scene_.desc_title_idx)];
    const Ui4FontFace face = tnode.text ? MapFontFace(tnode.text->font) : Ui4FontFace::kHeading;
    const float px = fh2_desc ? std::min(TextPixels(tnode, 15.0f), 20.0f) : TextPixels(tnode, 16.0f);
    ctx.DrawTextTransformed(face, px, heading, ComputeNodeWorldMatrix(scene_, scene_.desc_title_idx),
                            fh2_desc ? kFh2DescText : kLegacyDescHeaderText, TextAlign(tnode, 0.0f),
                            true);
  }

  if (scene_.desc_body_idx >= 0) {
    const Ui4Node& bnode = scene_.nodes[size_t(scene_.desc_body_idx)];
    const Ui4FontFace face = bnode.text ? MapFontFace(bnode.text->font) : Ui4FontFace::kBody;
    const float px = std::max(TextPixels(bnode, 12.0f), 16.0f);
    // FH2 DescBacker is 254 UI4 units wide with 19 px left inset -> 216 px inner wrap width.
    const float wrap_width = fh2_desc ? 216.0f : 250.0f;
    Affine2D m = Affine2D::Multiply(ComputeNodeWorldMatrix(scene_, scene_.desc_body_idx),
                                    Affine2D::Translate(0.0f, fh2_desc ? -20.0f : -18.0f));
    float used = 0.0f;

    std::string body = screen.body();
    const std::string_view row_desc = focused_row ? RowDescription(*focused_row) : std::string_view{};
    if (!row_desc.empty()) {
      if (!body.empty()) body += "\n\n";
      body += row_desc;
    }
    if (!body.empty()) {
      used += ctx.DrawWrappedTransformed(face, px, body, m, wrap_width,
                                         fh2_desc ? kFh2DescText : kLegacyDescBodyText, 11);
    }

    const std::string note = screen.note();
    if (!note.empty()) {
      const float gap = body.empty() ? 0.0f : (used + 10.0f);
      const Affine2D note_m = Affine2D::Multiply(m, Affine2D::Translate(0.0f, -gap));
      ctx.DrawWrappedTransformed(Ui4FontFace::kLabel, 13.0f * kPointToPixel, note, note_m,
                                 wrap_width, kOrange, 4);
    }
  }
}

void Ui4MenuRenderer::DrawButtonBar(const MenuScreen& screen, bool is_root_screen,
                                    Ui4MenuDrawContext& ctx) const {
  if (scene_.button_grad_idx >= 0 &&
      screen.live_preview_mode() != LivePreviewMode::kSideBySide) {
    DrawModelNode(scene_.button_grad_idx, kFh2ButtonGrad, {}, ctx);
  }
  if (scene_.help_slots.empty()) return;
  const auto& rows = screen.rows();
  const MenuRow* focused = screen.focus() < rows.size() ? &rows[screen.focus()] : nullptr;

  struct Entry {
    HelpButton button;
    const char* label;
  };
  std::vector<Entry> entries;
  if (focused && focused->value && focused->adjust) {
    entries.push_back({HelpButton::kA, "CHANGE"});
  } else {
    entries.push_back({HelpButton::kA, "SELECT"});
  }
  entries.push_back({HelpButton::kB, is_root_screen ? "RESUME" : "BACK"});
  if (screen.live_preview_supported()) {
    entries.push_back({HelpButton::kY,
                       screen.live_preview_mode() == LivePreviewMode::kSideBySide
                           ? "PEEK WORLD (TAB)"
                           : "LIVE PREVIEW (TAB)"});
  }

  const size_t count = std::min(entries.size(), scene_.help_slots.size());
  for (size_t i = 0; i < count; ++i) {
    const Ui4HelpSlot& hs = scene_.help_slots[i];
    DrawModelNode(hs.pill, kLegacyButtonPillBg, {}, ctx);
    DrawModelNode(hs.pin, kLegacyButtonPillBg, {}, ctx);

    if (hs.logo >= 0) {
      rex::ui::ImmediateTexture* icon = ctx.HelpButtonIcon(entries[i].button);
      if (icon) {
        ctx.DrawTransformedQuad(ComputeNodeWorldMatrix(scene_, hs.logo), 50.0f, 50.0f, kWhite,
                                icon);
      }
    }
    if (hs.text >= 0) {
      const Ui4Node& tnode = scene_.nodes[size_t(hs.text)];
      const Ui4FontFace face = tnode.text ? MapFontFace(tnode.text->font) : Ui4FontFace::kLabel;
      ctx.DrawTextTransformed(face, TextPixels(tnode, 12.0f), entries[i].label,
                              ComputeNodeWorldMatrix(scene_, hs.text), kButtonText,
                              TextAlign(tnode, 0.0f), true);
    }
  }
}

void Ui4MenuRenderer::Draw(const MenuScreen& screen, bool is_root_screen,
                           std::vector<Ui4RowHitRect>& out_row_rects, Ui4MenuDrawContext& ctx) {
  const auto now = std::chrono::steady_clock::now();
  float dt_sec = 0.0f;
  if (last_screen_ != &screen) {
    last_screen_ = &screen;
    last_frame_time_ = now;
    focus_anim_ = float(screen.focus());
  } else if (last_frame_time_.time_since_epoch().count() != 0) {
    dt_sec = std::chrono::duration<float>(now - last_frame_time_).count();
    last_frame_time_ = now;
  }

  const bool side_by_side = (screen.live_preview_mode() == LivePreviewMode::kSideBySide);
  if (!side_by_side) {
    DrawModelNode(scene_.bg_fade_idx, kFh2BgFade, {}, ctx);
    DrawModelNode(scene_.bg_noise_idx, kBgNoiseTint, {}, ctx);
  }
  DrawTitleTape(screen, ctx);
  DrawRowsAndNav(screen, out_row_rects, ctx, dt_sec);
  if (!side_by_side) {
    DrawDescriptionCard(screen, ctx);
  }
  DrawButtonBar(screen, is_root_screen, ctx);
}

}  // namespace lavender_shift::hostui
