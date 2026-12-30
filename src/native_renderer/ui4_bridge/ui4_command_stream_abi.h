// Clean-room C ABI wrapper & verified FH2 TU2 fixed-function math constants for
// Anark Gameface 4.0.7 (UI4) Option C native Vulkan execution.
// Deduplicates directly against <shift/forzatech_ui4_stream_api.h> and
// <shift/forzatech_ui4_stream_wire.h> (Render ABI v27 / Stream v1).
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#if defined(LAVENDER_SHIFT_HAS_FORZATECH_RENDER) && LAVENDER_SHIFT_HAS_FORZATECH_RENDER
#include <shift/forzatech_ui4_stream_api.h>
#include <shift/forzatech_ui4_stream_wire.h>
#define SHIFT_UI4_COMMAND_STREAM_ABI_VERSION SHIFT_UI4_STREAM_ABI_VERSION
#define SHIFT_UI4_MAX_TEX_STAGES SHIFT_UI4_MAX_STAGES
#define SHIFT_UI4_CMD_GROUP_RING_SIZE 12u
// Host-diagnostic extension opcode for offscreen RTT telemetry records (JSON-only; not emitted to wire).
// Starts at 14 to avoid clashing with SHIFT_UI4_CMD_UPLOAD_RGBA_TEX (9), CLEAR_DEPTH (10),
// and MAP_PASS_BEGIN/MAP_DRAW/MAP_PASS_END (11..13, Render ABI v29).
#define SHIFT_UI4_CMD_OFFSCREEN_RTT static_cast<ShiftUi4CmdOpcode>(14)
#ifdef __cplusplus
extern "C" {
#endif
typedef enum ShiftUi4TextureKind {
  SHIFT_UI4_TEX_NONE = 0,
  SHIFT_UI4_TEX_XDS_VFS = 1,
  SHIFT_UI4_TEX_RTT_PRESENTATION = 2,
  SHIFT_UI4_TEX_RTT_LIVERY = 3,
  SHIFT_UI4_TEX_RTT_THUMBNAIL = 4,
  SHIFT_UI4_TEX_MOVIE_YUV = 5,
  SHIFT_UI4_TEX_MAP_RT = 6,
  SHIFT_UI4_TEX_RAW_RGBA = 7,
  SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE = 8,
} ShiftUi4TextureKind;
#ifdef __cplusplus
}
#endif
#else
#ifdef __cplusplus
extern "C" {
#endif
#define SHIFT_UI4_COMMAND_STREAM_ABI_VERSION 1u
#define SHIFT_UI4_STREAM_ABI_VERSION 1u
#define SHIFT_UI4_MAX_TEX_STAGES 8u
#define SHIFT_UI4_MAX_STAGES 8u
#define SHIFT_UI4_MAX_LIGHTS 8u
#define SHIFT_UI4_CMD_GROUP_RING_SIZE 12u
#define SHIFT_UI4_CLEAR_COLOR (1u << 0)
#define SHIFT_UI4_CLEAR_DEPTH (1u << 1)
#define SHIFT_UI4_CLEAR_STENCIL (1u << 2)
#define SHIFT_UI4_FF_FLAG_BIG_PANE01 (1u << 0)
#define SHIFT_UI4_FF_FLAG_INDEX32 (1u << 1)
#define SHIFT_UI4_FF_FLAG_GAMMA2_ENCODE (1u << 2)
#define SHIFT_UI4_FF_FLAG_FM3_PIXEL_SNAP (1u << 3)
#define SHIFT_UI4_FF_FLAG_OVERRIDE_PASS_MODES (1u << 4)

typedef enum ShiftUi4TextureKind {
  SHIFT_UI4_TEX_NONE = 0,
  SHIFT_UI4_TEX_XDS_VFS = 1,
  SHIFT_UI4_TEX_RTT_PRESENTATION = 2,
  SHIFT_UI4_TEX_RTT_LIVERY = 3,
  SHIFT_UI4_TEX_RTT_THUMBNAIL = 4,
  SHIFT_UI4_TEX_MOVIE_YUV = 5,
  SHIFT_UI4_TEX_MAP_RT = 6,
  SHIFT_UI4_TEX_RAW_RGBA = 7,
  SHIFT_UI4_TEX_RTT_DIGITAL_GAUGE = 8,
} ShiftUi4TextureKind;

typedef struct ShiftUi4TextureRef {
  uint64_t stable_id;
  uint8_t kind;
  uint8_t is_srgb;
  uint16_t width;
  uint16_t height;
  uint16_t reserved;
  const char* vfs_path;
} ShiftUi4TextureRef;

typedef struct ShiftUi4FixedFuncMaterial {
  float ambient[4];
  float diffuse[4];
  float emissive[4];
  float specular[4];
  float specular_power;
  float opacity;
  float blur_step[2];
  uint8_t specular_enabled;
  uint8_t is_linear_input;
  uint8_t reserved[2];
} ShiftUi4FixedFuncMaterial;

typedef struct ShiftUi4FixedFuncLight {
  float position[4];
  float neg_dir_is_dir[4];
  float ambient[4];
  float diffuse[4];
  float specular[4];
  float attenuation[4];
  float spot_flags[4];
} ShiftUi4FixedFuncLight;

typedef struct ShiftUi4TexStageState {
  ShiftUi4TextureRef tex;
  float uv_transform[16];
  float color_stage[4];
  float alpha_stage[4];
  float saturation;
  uint8_t addr_u;
  uint8_t addr_v;
  uint8_t filter_min;
  uint8_t filter_mag;
  uint32_t border_argb;
} ShiftUi4TexStageState;

typedef struct ShiftUi4RenderState {
  uint8_t alpha_blend_enable, src_blend, dst_blend, blend_op;
  uint8_t alpha_test_enable, alpha_func, alpha_ref, cull_mode;
  uint8_t z_enable, z_write_enable, z_func, scissor_enable;
  uint8_t stencil_enable, stencil_func, stencil_ref, stencil_pass;
  int32_t scissor_rect[4];
  float viewport[6];
} ShiftUi4RenderState;

typedef struct ShiftUi4TextEffects {
  uint8_t shadow_enabled, outline_enabled, bevel_enabled, wordwrap;
  uint32_t shadow_argb, outline_argb;
  float shadow_offset[2];
  float outline_thickness;
  float bevel_offset[2];
  float bevel_strength;
} ShiftUi4TextEffects;

typedef enum ShiftUi4CmdOpcode {
  SHIFT_UI4_CMD_BEGIN_PASS = 1,
  SHIFT_UI4_CMD_END_PASS = 2,
  SHIFT_UI4_CMD_DRAW_FF_MESH = 3,
  SHIFT_UI4_CMD_DRAW_TEXT = 4,
  SHIFT_UI4_CMD_DRAW_OVERLAY = 5,
  SHIFT_UI4_CMD_CUSTOM_MAP = 6,
  SHIFT_UI4_CMD_CUSTOM_MOVIE = 7,
  SHIFT_UI4_CMD_CUSTOM_PRESENT = 8,
  SHIFT_UI4_CMD_UPLOAD_RGBA_TEX = 9,
  SHIFT_UI4_CMD_CLEAR_DEPTH = 10,
  SHIFT_UI4_CMD_MAP_PASS_BEGIN = 11,
  SHIFT_UI4_CMD_MAP_DRAW = 12,
  SHIFT_UI4_CMD_MAP_PASS_END = 13,
  SHIFT_UI4_CMD_OFFSCREEN_RTT = 14,
} ShiftUi4CmdOpcode;

typedef struct ShiftUi4CmdHeader {
  uint32_t opcode;
  uint32_t total_bytes;
} ShiftUi4CmdHeader;

typedef struct ShiftUi4CmdBeginPass {
  ShiftUi4CmdHeader hdr;
  uint64_t rt_target_id;
  uint32_t rt_width;
  uint32_t rt_height;
  uint32_t clear_flags;
  uint32_t clear_argb;
  uint8_t ortho_half_pixel_mode;
  uint8_t gamma2_encode;
  uint8_t fm3_pixel_snap;
  uint8_t pass_mode;
} ShiftUi4CmdBeginPass;

typedef struct ShiftUi4CmdEndPass {
  ShiftUi4CmdHeader hdr;
  uint64_t rt_target_id;
} ShiftUi4CmdEndPass;

typedef struct ShiftUi4CmdDrawFfMesh {
  ShiftUi4CmdHeader hdr;
  float world[16];
  float view[16];
  float proj[16];
  ShiftUi4FixedFuncMaterial material;
  ShiftUi4RenderState rs;
  uint32_t light_count;
  uint32_t stage_count;
  uint32_t prim_type;
  int32_t base_vertex;
  uint32_t start_index;
  uint32_t prim_count;
  uint32_t vertex_count;
  uint32_t index_count;
  uint32_t vertex_stride;
  uint32_t flags;
  float big_pane_u0;
  uint32_t reserved;
} ShiftUi4CmdDrawFfMesh;

typedef struct ShiftUi4CmdDrawText {
  ShiftUi4CmdHeader hdr;
  float world[16];
  float view[16];
  float proj[16];
  ShiftUi4RenderState rs;
  ShiftUi4TextEffects effects;
  uint32_t font_style_id;
  int32_t box_w;
  int32_t box_h;
  float explicit_w;
  float explicit_h;
  uint32_t box_mode;
  uint32_t horz_align;
  uint32_t vert_align;
  float size_px;
  float tracking;
  float leading;
  float scroll_h;
  float scroll_v;
  uint32_t color_argb;
  int32_t xy_offset[2];
  uint32_t font_name_bytes;
  uint32_t utf16_chars;
} ShiftUi4CmdDrawText;

typedef struct ShiftUi4CmdDrawOverlay {
  ShiftUi4CmdHeader hdr;
  uint32_t prim_type;
  uint32_t vertex_count;
  uint32_t vertex_stride;
  uint32_t tex_path_bytes;
  float transform[16];
  float transform_wit[12];
  float uv_scale[2];
  float uv_offset[2];
  float diffuse_color[4];
  float diffuse_color_weight;
  float texture_weight;
  float override_tex_alpha;
  float override_tex_alpha_weight;
  float ambient_color[4];
  float global_alpha;
  uint32_t reserved[3];
  ShiftUi4TextureRef tex;
  ShiftUi4RenderState rs;
} ShiftUi4CmdDrawOverlay;

typedef struct ShiftUi4CmdCustomMap {
  ShiftUi4CmdHeader hdr;
  float viewport[4];
  uint32_t map_id;
  uint32_t profile_id;
  float alpha;
  uint32_t reserved;
  ShiftUi4RenderState rs;
} ShiftUi4CmdCustomMap;

typedef struct ShiftUi4CmdCustomMovie {
  ShiftUi4CmdHeader hdr;
  uint64_t movie_id;
  float rect[4];
  float alpha;
  uint32_t reserved;
  ShiftUi4RenderState rs;
} ShiftUi4CmdCustomMovie;

typedef struct ShiftUi4CmdCustomPresent {
  ShiftUi4CmdHeader hdr;
  uint64_t view_id;
  float rect[4];
  float alpha;
  uint32_t reserved;
  ShiftUi4RenderState rs;
} ShiftUi4CmdCustomPresent;

typedef struct ShiftUi4CustomMapExt {
  uint64_t rtt_stable_id;
  uint8_t use_material_vp;
  uint8_t reserved[3];
  float viewport[6];
  float view[16];
  float proj[16];
  float view_proj[16];
  float focus_xyz[3];
  float heading_rad;
} ShiftUi4CustomMapExt;

typedef struct ShiftUi4CustomMovieExt {
  uint64_t tex_stable_id;
  char vfs_path[128];
  float grade[7];
  uint8_t loop;
  uint8_t autoplay;
  uint8_t playing;
  uint8_t reserved;
} ShiftUi4CustomMovieExt;

typedef struct ShiftUi4CustomMovieSyncExt {
  uint32_t guest_frame_index;
  float guest_pts_sec;
} ShiftUi4CustomMovieSyncExt;

typedef struct ShiftUi4CustomPresentExt {
  uint64_t target_rtt_id;
  uint64_t mask_tex_id;
  uint32_t lighting_preset_id;
  uint32_t target_w;
  uint32_t target_h;
  uint8_t rotate_90;
  uint8_t is_rtt;
  uint8_t reserved[2];
  float camera_mat[16];
  float fov;
  float near_z;
  float far_z;
  float viewport[6];
} ShiftUi4CustomPresentExt;

typedef struct ShiftUi4CmdUploadRgbaTex {
  ShiftUi4CmdHeader hdr;
  uint64_t stable_id;
  uint16_t width;
  uint16_t height;
  uint8_t is_srgb;
  uint8_t pad[3];
} ShiftUi4CmdUploadRgbaTex;

typedef struct ShiftUi4CmdClearDepth {
  ShiftUi4CmdHeader hdr;
  float depth_value;
  uint8_t clear_stencil;
  uint8_t stencil_value;
  uint8_t pad[2];
} ShiftUi4CmdClearDepth;

typedef struct ShiftUi4MapVertex {
  float pos[3];
  float uv[2];
  uint32_t rgba_u32;
} ShiftUi4MapVertex;

typedef struct ShiftUi4CmdMapPassBegin {
  ShiftUi4CmdHeader hdr;
  uint64_t rtt_stable_id;
  uint32_t width;
  uint32_t height;
  uint32_t clear_argb;
  uint8_t use_rtt;
  uint8_t pad[3];
  float viewport[6];
  float view_proj[16];
} ShiftUi4CmdMapPassBegin;

typedef struct ShiftUi4CmdMapDraw {
  ShiftUi4CmdHeader hdr;
  uint8_t shader_mode;
  uint8_t blend_mode;
  uint8_t pad[2];
  float chunk_alpha;
  uint32_t vertex_count;
  uint32_t index_count;
  uint32_t tex_path_bytes;
  ShiftUi4TextureRef tex;
} ShiftUi4CmdMapDraw;

typedef struct ShiftUi4CmdMapPassEnd {
  ShiftUi4CmdHeader hdr;
  uint64_t rtt_stable_id;
} ShiftUi4CmdMapPassEnd;

typedef struct ShiftUi4FixedFuncCommandStream {
  uint32_t abi_version;
  uint32_t frame_index;
  uint32_t canvas_width;
  uint32_t canvas_height;
  uint8_t projection_mode;
  uint8_t reserved[3];
  uint32_t command_count;
  const uint8_t* command_bytes;
  uint32_t command_bytes_size;
} ShiftUi4FixedFuncCommandStream;
#ifdef __cplusplus
}
#endif
#endif

#ifdef __cplusplus
namespace lavender_shift::native_renderer::ui4_bridge {

// Exact BT.709-2 luminance weights verified from FH2 TU2 fixed-function PS microcode
// (byte-identical to FH1 TU4: 0x3E59999A, 0x3F372474, 0x3D93A92A).
inline constexpr float kUi4LumaR = 0.2125f;
inline constexpr float kUi4LumaG = 0.7154f;
inline constexpr float kUi4LumaB = 0.0721f;

// Maps D3DTSS_COLOROP enum values to the exact 4-float combiner constant
// (FH2 TU2 .data table 0x833EB630 / 0x833EB6F0, bit-identical to FH1 TU4).
inline bool ResolveColorTextureStageOp(uint32_t d3d_color_op, float out_stage[4]) noexcept {
  switch (d3d_color_op) {
    case 4u:  // D3DTOP_MODULATE
      out_stage[0] = 1.0f; out_stage[1] = 1.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      return true;
    case 5u:  // D3DTOP_MODULATE2X
      out_stage[0] = 1.0f; out_stage[1] = 2.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      return true;
    case 6u:  // D3DTOP_MODULATE4X
      out_stage[0] = 1.0f; out_stage[1] = 4.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      return true;
    case 7u:  // D3DTOP_ADD
      out_stage[0] = 0.0f; out_stage[1] = 1.0f; out_stage[2] = 1.0f; out_stage[3] = 0.0f;
      return true;
    case 8u:  // D3DTOP_ADDSIGNED
      out_stage[0] = 0.0f; out_stage[1] = 1.0f; out_stage[2] = 1.0f; out_stage[3] = -0.5f;
      return true;
    case 9u:  // D3DTOP_ADDSIGNED2X
      out_stage[0] = 0.0f; out_stage[1] = 2.0f; out_stage[2] = 1.0f; out_stage[3] = -0.5f;
      return true;
    case 10u: // D3DTOP_SUBTRACT
      out_stage[0] = 0.0f; out_stage[1] = 1.0f; out_stage[2] = -1.0f; out_stage[3] = 0.0f;
      return true;
    default:  // DISABLE / pass-through
      out_stage[0] = 0.0f; out_stage[1] = 1.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      return false;
  }
}

// Maps D3DTSS_ALPHAOP + D3DTSS_ALPHAARG2 to the exact 4-float alpha combiner constant
// (FH2 TU2 .data table 0x833EB6B0 / 0x833EB770).
inline bool ResolveAlphaTextureStageOp(uint32_t d3d_alpha_op, uint32_t arg2,
                                       float out_stage[4]) noexcept {
  bool enabled = true;
  switch (d3d_alpha_op) {
    case 4u:  // D3DTOP_MODULATE
      out_stage[0] = 1.0f; out_stage[1] = 1.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      break;
    case 5u:  // D3DTOP_MODULATE2X
      out_stage[0] = 1.0f; out_stage[1] = 2.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      break;
    case 6u:  // D3DTOP_MODULATE4X
      out_stage[0] = 1.0f; out_stage[1] = 4.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      break;
    default:  // DISABLE
      out_stage[0] = 0.0f; out_stage[1] = 0.0f; out_stage[2] = 0.0f; out_stage[3] = 0.0f;
      enabled = false;
      break;
  }
  if (arg2 == 3u) {
    out_stage[1] = 0.0f;
    out_stage[2] = 1.0f;
  }
  return enabled;
}

// Exact IEC 61966-2-1 sRGB -> linear decode matching FH2 TU2 CPU packing (0x8245C9A8).
inline float SrgbToLinearChannel(float c) noexcept {
  if (c <= 0.04045f) {
    return c * (1.0f / 12.92f);
  }
  return std::pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
}

inline void SrgbToLinearRgba(const float in[4], float out[4], bool bypass_linear) noexcept {
  if (bypass_linear) {
    for (int i = 0; i < 4; ++i) out[i] = in[i];
    return;
  }
  out[0] = SrgbToLinearChannel(in[0]);
  out[1] = SrgbToLinearChannel(in[1]);
  out[2] = SrgbToLinearChannel(in[2]);
  out[3] = in[3];
}

// Builds exact D3D9 half-pixel orthographic projection matrix (row-major).
inline void BuildD3D9HalfPixelOrtho(float l, float r, float b, float t, float zn, float zf,
                                    float out[16]) noexcept {
  for (int i = 0; i < 16; ++i) out[i] = 0.0f;
  const float w = r - l;
  const float h = t - b;
  const float d = zf - zn;
  if (w == 0.0f || h == 0.0f || d == 0.0f) return;
  out[0] = 2.0f / w;
  out[5] = 2.0f / h;
  out[10] = 1.0f / d;
  out[12] = (-1.0f - (l + r)) / w;
  out[13] = (1.0f - (t + b)) / h;
  out[14] = -zn / d;
  out[15] = 1.0f;
}

}  // namespace lavender_shift::native_renderer::ui4_bridge
#endif
