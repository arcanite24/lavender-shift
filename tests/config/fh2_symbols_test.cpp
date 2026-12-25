#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>

namespace {

std::string Trim(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
    --e;
  }
  return s.substr(b, e - b);
}

struct SymbolsDoc {
  std::string executable;
  std::unordered_map<std::string, uint64_t> symbols;
  std::unordered_map<std::string, uint64_t> offsets;
};

SymbolsDoc ParseToml(const std::filesystem::path& path) {
  std::ifstream ifs(path);
  assert(ifs.is_open() && "Failed to open config/fh2-symbols.toml");
  SymbolsDoc doc;
  std::string section;
  std::string line;
  while (std::getline(ifs, line)) {
    const auto hash = line.find('#');
    if (hash != std::string::npos) line = line.substr(0, hash);
    line = Trim(line);
    if (line.empty()) continue;
    if (line.front() == '[' && line.back() == ']') {
      section = Trim(line.substr(1, line.size() - 2));
      continue;
    }
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string key = Trim(line.substr(0, eq));
    std::string val = Trim(line.substr(eq + 1));
    if (key.size() >= 2 && key.front() == '"' && key.back() == '"') {
      key = key.substr(1, key.size() - 2);
    }
    if (section.empty() && key == "executable") {
      if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
        val = val.substr(1, val.size() - 2);
      }
      doc.executable = val;
      continue;
    }
    if (val.empty() || val.front() == '[') continue;
    char* end = nullptr;
    const uint64_t num = std::strtoull(val.c_str(), &end, 0);
    if (end && end != val.c_str()) {
      if (section == "symbols") doc.symbols[key] = num;
      else if (section == "offsets") doc.offsets[key] = num;
    }
  }
  return doc;
}

void ExpectEq(const std::unordered_map<std::string, uint64_t>& m, const char* key,
              uint64_t expected) {
  const auto it = m.find(key);
  if (it == m.end() || it->second != expected) {
    std::cerr << "fh2_symbols_tests FAIL: key='" << key << "' expected=0x" << std::hex << expected
              << " actual=" << (it == m.end() ? "MISSING" : std::to_string(it->second)) << "\n";
    std::abort();
  }
}

void TestFh2Tu2SymbolsAndNegativeControls() {
  const std::filesystem::path root(LAVENDER_SOURCE_DIR);
  const SymbolsDoc doc = ParseToml(root / "config" / "fh2-symbols.toml");
  assert(doc.executable == "default.xex");

  // Verified TU2 addresses from RE audit.
  ExpectEq(doc.symbols, "simulation.coherent_pose_step", 0x823FDD80u);
  ExpectEq(doc.symbols, "simulation.frame_counter", 0x83424464u);
  ExpectEq(doc.symbols, "race_line.singleton", 0x8342BF68u);
  ExpectEq(doc.symbols, "race_stats.singleton", 0x83446B2Cu);
  ExpectEq(doc.symbols, "render.pass9_submit", 0x82449A58u);
  ExpectEq(doc.symbols, "render.draw_context_upload", 0x82423C78u);
  ExpectEq(doc.symbols, "world.pvs_manager", 0x83598610u);
  ExpectEq(doc.symbols, "physics.root", 0x83445714u);
  ExpectEq(doc.symbols, "audio.manager_vtable", 0x8200F7C4u);
  ExpectEq(doc.symbols, "audio.manager_deferred_vtable", 0x8200E728u);
  ExpectEq(doc.symbols, "audio.engine_vtable", 0x82149284u);
  ExpectEq(doc.symbols, "audio.dynamics_vtable", 0x82149674u);
  ExpectEq(doc.symbols, "audio.dynamics_switch_snapshot", 0x82D34400u);
  ExpectEq(doc.symbols, "audio.dynamics_reset", 0x82D3BBB8u);
  ExpectEq(doc.symbols, "audio.collision_vtable", 0x8214B774u);
  ExpectEq(doc.symbols, "audio.radio_system_vtable", 0x8214BA94u);
  ExpectEq(doc.symbols, "audio.radio_system_init", 0x82D64EF8u);
  ExpectEq(doc.symbols, "activity.destination_vtable", 0x8200742Cu);
  ExpectEq(doc.symbols, "activity.destination_area_vtable", 0x82008014u);
  ExpectEq(doc.symbols, "car.baked_livery_update", 0x82F26018u);
  ExpectEq(doc.symbols, "car.alt_livery_set", 0x8245B330u);
  ExpectEq(doc.symbols, "car.update_auto_headlights", 0x824FA850u);
  ExpectEq(doc.symbols, "car.headlights_stagger_prob", 0x83350B8Cu);
  ExpectEq(doc.symbols, "car_model.get_part_count", 0x82F1E7B0u);
  ExpectEq(doc.symbols, "car_model.get_part", 0x824484C0u);
  ExpectEq(doc.symbols, "car_model.apply_upgrades", 0x82F3BAE8u);
  ExpectEq(doc.symbols, "car_model.enable_part", 0x82F211F8u);
  ExpectEq(doc.symbols, "car_part.draw_gate", 0x82F2A350u);
  ExpectEq(doc.symbols, "car.dynamics_ctor", 0x82EC4468u);
  ExpectEq(doc.symbols, "car.rigid_body_ctor", 0x82E9BF10u);
  ExpectEq(doc.symbols, "car.rigid_body_kinematics_ctor", 0x82ED3E18u);
  ExpectEq(doc.symbols, "tex_res.is_loaded", 0x8244CD18u);
  ExpectEq(doc.symbols, "scene.manager", 0x83422218u);
  ExpectEq(doc.symbols, "skidmarks.singleton", 0x8342D760u);
  ExpectEq(doc.symbols, "skidmarks.init", 0x82626570u);
  ExpectEq(doc.symbols, "skidmarks.add_quad", 0x82625F28u);
  ExpectEq(doc.symbols, "particle_mgr.vtable_derived", 0x82001C8Cu);
  ExpectEq(doc.symbols, "particle_mgr.vtable_base", 0x82252334u);
  ExpectEq(doc.symbols, "particle_mgr.update_entry", 0x82E97368u);
  ExpectEq(doc.symbols, "particle_mgr.ctor_ready", 0x82F76C50u);
  ExpectEq(doc.symbols, "particle_mgr.dtor", 0x82F768E8u);
  ExpectEq(doc.symbols, "particle_mgr.init_track", 0x82E96030u);
  ExpectEq(doc.symbols, "particle_mgr.clone_emitter", 0x82E95778u);
  ExpectEq(doc.symbols, "particle_mgr.update", 0x82E971B8u);
  ExpectEq(doc.symbols, "particle_emitter.ctor", 0x82E8C0F0u);
  ExpectEq(doc.symbols, "particle_emitter.load_xml", 0x82E939A8u);
  ExpectEq(doc.symbols, "particle_emitter.tick", 0x823F72B8u);
  ExpectEq(doc.symbols, "particle_emitter.spawn", 0x82E8ED98u);
  ExpectEq(doc.symbols, "particle_emitter.cull_sort", 0x82E8FD70u);
  ExpectEq(doc.symbols, "particle_renderer.render", 0x82E922C8u);
  ExpectEq(doc.symbols, "particle_renderer.set_blend", 0x82E88C80u);
  ExpectEq(doc.symbols, "particle_renderer.load_xml", 0x82E91C48u);
  ExpectEq(doc.symbols, "particle_renderer.load_material", 0x82E8D4D8u);
  ExpectEq(doc.symbols, "components.activity_mgr_idx", 0x834467ACu);
  ExpectEq(doc.symbols, "components.hud_interface_idx", 0x834467B4u);
  ExpectEq(doc.symbols, "hud_status.destination_vtable", 0x82007538u);
  ExpectEq(doc.symbols, "string_table.manager_global", 0x835DB86Cu);
  ExpectEq(doc.symbols, "string_table.loc_string_vtable", 0x8223EED8u);
  ExpectEq(doc.symbols, "string_table.user_string_vtable", 0x82001474u);
  ExpectEq(doc.symbols, "string_table.num_unit_string_vtable", 0x8223F044u);
  ExpectEq(doc.offsets, "string_table_mgr.tables", 96u);
  ExpectEq(doc.offsets, "string_table.entry_stride", 6u);
  ExpectEq(doc.symbols, "race_feat.singleton", 0x834467D8u);
  ExpectEq(doc.symbols, "game_state.singleton", 0x8344DA70u);
  ExpectEq(doc.symbols, "road_trip.in_progress", 0x8344FE2Du);
  ExpectEq(doc.symbols, "hud_status.activation_prompt_vtable", 0x820225C0u);
  ExpectEq(doc.symbols, "hud_status.combined_notify_vtable", 0x82022640u);
  ExpectEq(doc.symbols, "hud_status.driving_feat_vtable", 0x820A0E0Cu);
  ExpectEq(doc.symbols, "hud_status.driving_feat_ctor", 0x82A4F1F8u);
  ExpectEq(doc.symbols, "hud_status.driving_feat_complete", 0x82A4C848u);
  ExpectEq(doc.symbols, "hud_status.driving_feat_fail", 0x82A4C868u);
  ExpectEq(doc.symbols, "hud_status.driving_feat_set_name", 0x82A53750u);
  ExpectEq(doc.symbols, "hud_status.driving_feat_anark_tick", 0x8279FAC0u);
  ExpectEq(doc.symbols, "hud_status.driving_feat_chain_vtable", 0x820A0E2Cu);
  ExpectEq(doc.symbols, "hud_status.driving_feat_chain_ctor", 0x82A4F320u);
  ExpectEq(doc.symbols, "fame_manager.vtable", 0x820A20ECu);

  // Verified TU2 offsets from RE audit.
  ExpectEq(doc.offsets, "car_part.detached", 28u);
  ExpectEq(doc.offsets, "car_part.detach_pending", 29u);
  ExpectEq(doc.offsets, "car_part.glass_broken", 30u);
  ExpectEq(doc.offsets, "car_part.damage", 256u);
  ExpectEq(doc.offsets, "car_body.cg_off", 0x150u);
  ExpectEq(doc.offsets, "car_body.world_pos", 0x4EE0u);
  ExpectEq(doc.offsets, "car_dyn.wheel_stride", 1040u);
  ExpectEq(doc.offsets, "car_dyn.wheel_visual_fwd", 320u);
  ExpectEq(doc.offsets, "car_model.has_livery_lod1", 928u);
  ExpectEq(doc.offsets, "car_model.has_livery_lod0", 929u);
  ExpectEq(doc.offsets, "car_model.livery_lod1", 932u);
  ExpectEq(doc.offsets, "car_model.livery_lod0", 936u);
  ExpectEq(doc.offsets, "car_model.car_id", 32884u);
  ExpectEq(doc.offsets, "car_model.driver_hands_mode", 32888u);
  ExpectEq(doc.offsets, "car_model.geom_slot0", 68u);
  ExpectEq(doc.offsets, "car_model.geom_slot1", 72u);
  ExpectEq(doc.offsets, "car_model.geom_slot2", 76u);
  ExpectEq(doc.offsets, "car_geom_model.parts_ptr", 124u);
  ExpectEq(doc.offsets, "car_geom_model.parts_count", 128u);
  ExpectEq(doc.offsets, "car_geom_part.name", 4u);
  ExpectEq(doc.offsets, "car_geom_part.enabled", 280u);
  ExpectEq(doc.offsets, "tex_res.state0", 40u);
  ExpectEq(doc.offsets, "tex_res.state1", 41u);
  ExpectEq(doc.offsets, "tex_res.ctexture", 168u);
  ExpectEq(doc.offsets, "ctexture.d3dtex", 4u);
  ExpectEq(doc.offsets, "car.dirt_fallback", 15432u);
  ExpectEq(doc.offsets, "car.driver_ptr", 11724u);
  ExpectEq(doc.offsets, "car.model_short_handle", 12476u);
  ExpectEq(doc.offsets, "race_stats.standings_begin", 1832u);
  ExpectEq(doc.offsets, "race_stat_record.driver_name", 40u);
  ExpectEq(doc.offsets, "race_stat_record.model_short", 44u);
  ExpectEq(doc.offsets, "race_stat_record.place", 140u);
  ExpectEq(doc.offsets, "race_stat_record.total_cars", 141u);
  ExpectEq(doc.offsets, "render.draw_context", 59792u);
  ExpectEq(doc.offsets, "draw_context.emissive_switch_c213", 1360u);
  ExpectEq(doc.offsets, "track_scene.pvs_manager", 55384u);
  ExpectEq(doc.offsets, "track_scene.pgeo_tiles_begin", 2956u);
  ExpectEq(doc.offsets, "track_scene.pgeo_tiles_end", 2960u);
  ExpectEq(doc.offsets, "track_scene.dyn_anim_head", 2996u);
  ExpectEq(doc.offsets, "skidmarks.vb_ptr", 10264u);
  ExpectEq(doc.offsets, "skidmarks.ib_ptr", 10284u);
  ExpectEq(doc.offsets, "skidmarks.used_quads", 74328u);
  ExpectEq(doc.offsets, "skidmarks.ib_read", 86556u);
  ExpectEq(doc.offsets, "skidmarks.ib_write", 86560u);
  ExpectEq(doc.offsets, "particle_mgr.embedded", 16u);
  ExpectEq(doc.offsets, "particle_mgr.emitter_map_head", 8036u);
  ExpectEq(doc.offsets, "particle_emitter.visible_count", 104u);
  ExpectEq(doc.offsets, "particle_emitter.name", 180u);
  ExpectEq(doc.offsets, "particle_emitter.world_mat", 544u);
  ExpectEq(doc.offsets, "particle.stride", 64u);
  ExpectEq(doc.offsets, "particle.size_xy", 32u);
  ExpectEq(doc.offsets, "particle.age_u", 36u);
  ExpectEq(doc.offsets, "particle.lifetime_sec", 40u);
  ExpectEq(doc.offsets, "particle.rotation_rad", 54u);
  ExpectEq(doc.offsets, "particle.flags", 60u);
  ExpectEq(doc.offsets, "track_scene.route_tag_filter", 3088u);
  ExpectEq(doc.offsets, "track_scene.route_tag_oid_slots", 9461u);
  ExpectEq(doc.offsets, "physics.coll_obj_man", 72u);
  ExpectEq(doc.offsets, "audio.radio_cur_station", 164u);
  ExpectEq(doc.offsets, "audio.radio_off_station", 168u);
  ExpectEq(doc.offsets, "audio.radio_first_3d_pa", 176u);
  ExpectEq(doc.offsets, "audio.radio_off_index", 3u);
  ExpectEq(doc.offsets, "audio.radio_3d_pa_first", 4u);
  ExpectEq(doc.offsets, "audio.group_stride", 88u);
  ExpectEq(doc.offsets, "audio.dynamics_matrix", 8u);
  ExpectEq(doc.offsets, "audio.dynamics_table", 1548u);
  ExpectEq(doc.offsets, "audio.dynamics_snapshot_stride", 0x214u);
  ExpectEq(doc.offsets, "audio.dynamics_current_by_group", 24968u);
  ExpectEq(doc.offsets, "loading_screen.deadline", 2088u);
  ExpectEq(doc.offsets, "world.fame_manager", 224u);
  ExpectEq(doc.offsets, "car.wrong_way_timer", 15524u);
  ExpectEq(doc.offsets, "car.correct_way_timer", 15528u);
  ExpectEq(doc.offsets, "car.auto_headlights_enabled", 15604u);
  ExpectEq(doc.offsets, "car.headlights_suppressed", 15605u);
  ExpectEq(doc.offsets, "car.headlights_on", 15606u);
  ExpectEq(doc.offsets, "activity_mgr.begin", 36u);
  ExpectEq(doc.offsets, "activity_mgr.end", 40u);
  ExpectEq(doc.offsets, "race_feat.chain_mult", 1364u);
  ExpectEq(doc.offsets, "race_feat.chain_pts", 1372u);
  ExpectEq(doc.offsets, "hud_driving_feat.finalized", 12u);
  ExpectEq(doc.offsets, "hud_driving_feat.name_handle", 16u);
  ExpectEq(doc.offsets, "hud_driving_feat.pts", 24u);
  ExpectEq(doc.offsets, "hud_driving_feat.category", 32u);
  ExpectEq(doc.offsets, "hud_driving_feat.age_s", 40u);
  ExpectEq(doc.offsets, "hud_driving_feat.state", 44u);
  ExpectEq(doc.offsets, "hud_driving_feat.completed", 48u);

  // Negative controls: reject FH1-leftover offsets.
  assert(doc.offsets.at("car_part.detached") != 30u);
  assert(doc.offsets.at("car.dirt_fallback") != 15272u);
  assert(doc.offsets.at("audio.radio_off_index") != 7u);
  assert(doc.offsets.at("audio.radio_3d_pa_first") != 8u);
  assert(doc.offsets.at("audio.group_stride") != 80u);
  assert(doc.offsets.at("race_stat_record.place") != 136u);
  assert(doc.offsets.at("track_scene.pvs_manager") != 55304u);
  assert(doc.offsets.at("track_scene.pgeo_tiles_begin") != 2876u);
  assert(doc.offsets.at("track_scene.dyn_anim_head") != 2916u);
  assert(doc.offsets.at("skidmarks.vb_ptr") != 11192u);
  assert(doc.offsets.at("skidmarks.used_quads") != 75256u);
  assert(doc.symbols.at("particle_mgr.vtable_derived") != 0x82001E8Cu);
  assert(doc.offsets.at("car.wrong_way_timer") != 0x3C04u);
  assert(doc.symbols.at("components.activity_mgr_idx") != 0x834467B4u);
  assert(doc.offsets.at("activity_mgr.begin") != 4u);

  // Verify config/analysis/default.toml wires LavenderCoherentSimStep and particle hooks.
  std::ifstream analysis(root / "config" / "analysis" / "default.toml");
  assert(analysis.is_open());
  std::stringstream buf;
  buf << analysis.rdbuf();
  const std::string content = buf.str();
  assert(content.find("0x823FDD80") != std::string::npos);
  assert(content.find("LavenderCoherentSimStep") != std::string::npos);
  assert(content.find("0x82E97368") != std::string::npos);
  assert(content.find("LavenderObserveParticleMgr") != std::string::npos);
  assert(content.find("0x82F76C50") != std::string::npos);
  assert(content.find("0x82F768E8") != std::string::npos);
}

}  // namespace

int main() {
  TestFh2Tu2SymbolsAndNegativeControls();
  return 0;
}
