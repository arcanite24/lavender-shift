// Wave 3.1 & 3.2 runtime stability guards, simulation step backpressure gate,
// and SQLite Restrictions_Data_Car index/view rewrite (ported cleanly from
// Pinyon Shift's src/pinyon_shift_runtime_hooks.cpp with verified FH2 TU2
// addresses and offsets).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <rex/cs_scheduler.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/session_probe.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xevent.h>
#include <rex/system/xmemory.h>
#include <rex/thread.h>

#include "diagnostics.h"
#include "diagnostics/cpu_profiler.h"
#include "fh2_render_test.h"
#include "guest_memory.h"
#include "guest_native/render_profile.h"
#include "platform/host_platform.h"

REXCVAR_DEFINE_BOOL(lavender_sql_profile, false, "Lavender Shift",
                    "Diagnostics: log which game database queries take the title's time "
                    "(\"SQL:\" lines for queries taking 20-1000 ms)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_game_db_indexes, true, "Lavender Shift",
                    "Index the upgrade tables that Restrictions_Data_Car joins and recreate "
                    "the view with plain joins (same rows), avoiding full-table rescans")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_step_backpressure, true, "Lavender Shift",
                    "Start a simulation step only when the title's render thread has taken "
                    "all but the latest one, so every frame shown advances the game by one "
                    "step instead of 0 or 2")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(lavender_step_backpressure_max_hold_ms, 50.0, "Lavender Shift",
                      "With lavender_step_backpressure, the longest a step waits for the "
                      "render thread before it runs anyway (ms)")
    .range(5.0, 250.0)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_step_pacing_log, false, "Lavender Shift",
                    "Log each second how many simulation steps ran between the title's "
                    "frames and how far their game time strays from wall time")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {

using namespace lavender_shift::guest;

// Recompiled game code and vtables live in the FH2 TU2 title image.
constexpr uint32_t kGuestImageBegin = 0x82000000u;
constexpr uint32_t kGuestImageEnd = 0x84000000u;

// Verified FH2 TU2 upgrade-view initialization helpers (sub_825A15B0).
constexpr uint32_t kCarUpgradeViewsGuardGlobal = 0x8342A814u;
constexpr uint32_t kCarUpgradeGetCurrentCar = 0x82596018u;
constexpr uint32_t kCarUpgradeRebuildViews = 0x825C1080u;

// Verified FH2 TU2 simulation step-event vblank globals (sub_8248BC70).
constexpr uint32_t kStepEventHandle = 0x83424460u;
constexpr uint32_t kStepVblankCount = 0x8342446Cu;

// Verified FH2 TU2 SQLite record smart-ptr release helper (sub_82F484E0).
constexpr uint32_t kSqlRecordRelease = 0x82F484E0u;

inline std::chrono::steady_clock::time_point CsSemanticNow() {
  if (rex::cs_scheduler::InActor()) {
    return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(rex::cs_scheduler::Now()));
  }
  return std::chrono::steady_clock::now();
}

std::string Hex32(uint32_t value) { return fmt::format("{:08X}", value); }

uint32_t CallGuest(uint32_t address, std::initializer_list<uint32_t> arg_list) {
  auto* kernel = rex::system::kernel_state();
  if (!kernel) return 0u;
  auto* dispatcher = kernel->function_dispatcher();
  if (!dispatcher || !dispatcher->GetFunction(address)) return 0u;
  uint64_t args[8]{};
  size_t count = 0;
  for (uint32_t a : arg_list) {
    if (count < 8u) args[count++] = a;
  }
  return uint32_t(dispatcher->ExecuteTrap(rex::runtime::ThreadState::Get(), address, args, count));
}

// ---- Geometry fallback buffer --------------------------------------------

std::atomic<uint32_t> g_geometry_zero_index_buffer{0};
std::mutex g_geometry_zero_index_buffer_mutex;

uint32_t GeometryZeroIndexBuffer() {
  uint32_t buffer = g_geometry_zero_index_buffer.load(std::memory_order_acquire);
  if (buffer != 0u) return buffer;

  std::lock_guard lock(g_geometry_zero_index_buffer_mutex);
  buffer = g_geometry_zero_index_buffer.load(std::memory_order_relaxed);
  if (buffer != 0u) return buffer;

  constexpr uint32_t kMaximumIndexCount = 256u;
  auto* memory = rex::system::kernel_state()->memory();
  buffer = memory->SystemHeapAlloc(kMaximumIndexCount, 16u);
  for (uint32_t index = 0; index < kMaximumIndexCount; ++index) {
    StoreU8(buffer + index, 0u);
  }
  g_geometry_zero_index_buffer.store(buffer, std::memory_order_release);
  return buffer;
}

void RecordStaleAssign(const char* call, const char* address, uint32_t slot, uint32_t object,
                       uint32_t vtable) {
  static std::atomic<uint32_t> recorded{0};
  if (recorded.fetch_add(1u, std::memory_order_relaxed) >= 16u) return;
  lavender_shift::diagnostics::RecordEvent(
      "object.assign.stale_" + std::string(call),
      {{"address", address},
       {"destination", Hex32(slot)},
       {"object", Hex32(object)},
       {"vtable", Hex32(vtable)}});
}

// ---- SQLite Restrictions_Data_Car indexing & SQL profiling ---------------

std::string ReadDlcSql(uint32_t text, uint8_t* base) {
  std::string sql;
  if (text && text <= UINT32_MAX - 65536u) {
    for (uint32_t i = 0; i < 65536u; ++i) {
      if ((i == 0u || ((text + i) & 4095u) == 0u) && !Readable(text + i, 1u)) break;
      const uint8_t byte = base[text + i];
      if (!byte) break;
      sql.push_back(static_cast<char>(byte));
    }
  }
  return sql;
}

bool DlcSqlTraceEnabled() {
  static const bool enabled =
      lavender_shift::fh2_render_test::Enabled() &&
      lavender_shift::platform::EnvironmentVariable("LAVENDER_SHIFT_DLC_SQL_TRACE").value_or("") ==
          "1";
  return enabled;
}

bool DlcSqlRelevant(const std::string& sql) {
  return sql.find("View_Upgrade") != std::string::npos ||
         sql.find("List_TireCompound WHERE TireCompoundID=9") != std::string::npos;
}

void ProfileSqlPrepare(uint32_t text) {
  using Clock = std::chrono::steady_clock;
  thread_local std::string previous;
  thread_local Clock::time_point previous_at;
  const auto now = CsSemanticNow();
  if (!previous.empty()) {
    const double ms = std::chrono::duration<double, std::milli>(now - previous_at).count();
    if (ms >= 20.0 && ms < 1000.0) {
      REXLOG_WARN("SQL: {:.1f} ms on thread {:X} after: {}", ms, rex::thread::current_thread_id(),
                  previous.substr(0, 300));
    }
  }
  previous = ReadDlcSql(text, rex::system::kernel_state()->memory()->virtual_membase());
  previous_at = CsSemanticNow();
}

// Verified char-for-char identical 818-byte CREATE VIEW Restrictions_Data_Car
// string at FH2 TU2 0x82004DC0 (executed by sub_824920A0).
constexpr std::string_view kRestrictionsView =
    "CREATE VIEW Restrictions_Data_Car AS SELECT *, BaseCost AS CarValue, CASE WHEN "
    "Springs.IsStock = 1 AND Tyres.IsStock = 1 AND Transmission.IsStock = 1 THEN 1 ELSE 0 END "
    "AS IsRally, CASE WHEN Springs.Level = 4 AND Tyres.Level = 5 AND Transmission.Level = 4 "
    "THEN 1 ELSE 0 END AS CouldRally FROM Data_Car LEFT JOIN (SELECT IsStock, Level, Ordinal "
    "FROM List_UpgradeSpringDamper WHERE Level = 4) AS Springs ON Springs.Ordinal = ModelId "
    "LEFT JOIN (SELECT IsStock, Level, Ordinal FROM List_UpgradeTireCompound WHERE Level = 5) "
    "AS Tyres ON Tyres.Ordinal = ModelId LEFT JOIN (SELECT t.IsStock, t.Level, d.Ordinal FROM "
    "List_UpgradeDrivetrain d JOIN List_UpgradeDrivetrainTransmission t ON "
    "t.DrivetrainID=d.DrivetrainID WHERE t.Level = 4) AS Transmission ON Transmission.Ordinal = "
    "ModelId WHERE IsDrivable = 1 OR IsDrivableCar(Id)";

constexpr std::string_view kRestrictionsViewJoins =
    "CREATE VIEW Restrictions_Data_Car AS SELECT Data_Car.*, Springs.IsStock, Springs.Level, "
    "Springs.Ordinal, Tyres.IsStock, Tyres.Level, Tyres.Ordinal, Transmission.IsStock, "
    "Transmission.Level, d.Ordinal, Data_Car.BaseCost AS CarValue, CASE WHEN Springs.IsStock = 1 "
    "AND Tyres.IsStock = 1 AND Transmission.IsStock = 1 THEN 1 ELSE 0 END AS IsRally, CASE WHEN "
    "Springs.Level = 4 AND Tyres.Level = 5 AND Transmission.Level = 4 THEN 1 ELSE 0 END AS "
    "CouldRally FROM Data_Car LEFT JOIN List_UpgradeSpringDamper AS Springs ON Springs.Ordinal = "
    "Data_Car.ModelId AND Springs.Level = 4 LEFT JOIN List_UpgradeTireCompound AS Tyres ON "
    "Tyres.Ordinal = Data_Car.ModelId AND Tyres.Level = 5 LEFT JOIN List_UpgradeDrivetrain AS d "
    "ON d.Ordinal = Data_Car.ModelId AND EXISTS (SELECT 1 FROM "
    "List_UpgradeDrivetrainTransmission WHERE DrivetrainID = d.DrivetrainID AND Level = 4) "
    "LEFT JOIN List_UpgradeDrivetrainTransmission AS Transmission ON Transmission.DrivetrainID = "
    "d.DrivetrainID AND Transmission.Level = 4 WHERE Data_Car.IsDrivable = 1 OR "
    "IsDrivableCar(Data_Car.Id)";

std::optional<uint32_t> RunGameSql(uint32_t database, std::string_view sql) {
  lavender_shift::diagnostics::ScopedCpuStageTimer cpu_prof_sql(
      lavender_shift::diagnostics::CpuStage::kSqlQuery);
  auto method = [](uint32_t object, uint32_t offset) -> uint32_t {
    if (!Readable(object, 4u)) return 0u;
    const uint32_t methods = LoadU32(object);
    return Readable(methods + offset, 4u) ? LoadU32(methods + offset) : 0u;
  };
  const uint32_t query = method(database, 32u);  // vt[+32] = sub_82DA02D8 (C-string query)
  if (!query) return std::nullopt;
  auto* memory = rex::system::kernel_state()->memory();
  const uint32_t scratch = memory->SystemHeapAlloc(uint32_t(sql.size() + 17u), 16u);
  if (!scratch) return std::nullopt;
  auto* host = memory->virtual_membase() + scratch;
  std::memset(host, 0, 16u);
  std::memcpy(host + 16u, sql.data(), sql.size());
  host[16u + sql.size()] = 0;
  CallGuest(query, {scratch, database, scratch + 16u});
  std::optional<uint32_t> value;
  const uint32_t record = LoadU32(scratch);
  const uint32_t size_fn = method(record, 184u);  // vt[+184] = sub_82D961B8 (row count)
  const uint32_t get_fn = method(record, 80u);    // vt[+80]  = sub_82D97508 (get int)
  if (size_fn && get_fn && CallGuest(size_fn, {record}) > 0u) {
    value = CallGuest(get_fn, {record, 0u, 0u, 0u});
  }
  CallGuest(kSqlRecordRelease, {scratch});
  memory->SystemHeapFree(scratch);
  return value;
}

void SpeedUpRestrictionsView(uint32_t database, bool exact_text) {
  const auto start = CsSemanticNow();
  for (const std::string_view statement : {
           "CREATE INDEX IF NOT EXISTS LavenderShift_SpringDamper_Ordinal "
           "ON List_UpgradeSpringDamper(Ordinal)",
           "CREATE INDEX IF NOT EXISTS LavenderShift_TireCompound_Ordinal "
           "ON List_UpgradeTireCompound(Ordinal)",
           "CREATE INDEX IF NOT EXISTS LavenderShift_Drivetrain_Ordinal "
           "ON List_UpgradeDrivetrain(Ordinal)",
           "CREATE INDEX IF NOT EXISTS LavenderShift_DrivetrainTransmission_DrivetrainID "
           "ON List_UpgradeDrivetrainTransmission(DrivetrainID)"}) {
    RunGameSql(database, statement);
  }
  auto count = [database](const std::string& sql) { return RunGameSql(database, sql).value_or(0u); };
  auto views = [&count](std::string_view name) {
    return count(fmt::format(
        "SELECT COUNT(*) FROM sqlite_master WHERE type = 'view' AND name = '{}'", name));
  };
  const uint32_t indexes =
      count("SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' AND "
            "name LIKE 'LavenderShift_%'");
  const char* view = exact_text ? "kept (indexes missing)" : "kept (not expected view text)";
  if (exact_text && indexes == 4u) {
    constexpr std::string_view kName = "Restrictions_Data_Car";
    std::string check(kRestrictionsViewJoins);
    check.replace(check.find(kName), kName.size(), "LavenderShift_RestrictionsCheck");
    RunGameSql(database, "DROP VIEW IF EXISTS LavenderShift_RestrictionsCheck");
    RunGameSql(database, check);
    const bool accepted = views("LavenderShift_RestrictionsCheck") == 1u;
    RunGameSql(database, "DROP VIEW IF EXISTS LavenderShift_RestrictionsCheck");
    if (!accepted) {
      view = "kept (replacement rejected)";
    } else {
      RunGameSql(database, "DROP VIEW Restrictions_Data_Car");
      RunGameSql(database, kRestrictionsViewJoins);
      if (views(kName) == 1u) {
        view = "replaced";
      } else {
        RunGameSql(database, kRestrictionsView);
        view = views(kName) == 1u ? "restored (replacement failed)" : "MISSING";
      }
    }
  }
  const double ms = std::chrono::duration<double, std::milli>(CsSemanticNow() - start).count();
  REXLOG_INFO("Game database: {} of 4 Restrictions_Data_Car indexes, view {} ({:.1f} ms)", indexes,
              view, ms);
  lavender_shift::diagnostics::RecordEvent("db.restrictions_view",
                                           {{"database", Hex32(database)},
                                            {"indexes", fmt::format("{}", indexes)},
                                            {"view", view},
                                            {"ms", fmt::format("{:.1f}", ms)}});
}

struct PendingRestrictionsView {
  bool pending = false;
  uint32_t database = 0;
  bool exact_text = false;
};

std::mutex g_restrictions_view_mutex;
PendingRestrictionsView g_pending_restrictions_view;
std::atomic<bool> g_has_pending_restrictions_view{false};
thread_local bool g_changing_restrictions_view = false;

void DrainPendingRestrictionsView() {
  if (!g_has_pending_restrictions_view.load(std::memory_order_acquire)) return;
  if (g_changing_restrictions_view) return;
  PendingRestrictionsView task{};
  {
    std::lock_guard lock(g_restrictions_view_mutex);
    if (!g_pending_restrictions_view.pending) {
      g_has_pending_restrictions_view.store(false, std::memory_order_release);
      return;
    }
    task = g_pending_restrictions_view;
    g_pending_restrictions_view = {};
    g_has_pending_restrictions_view.store(false, std::memory_order_release);
  }
  g_changing_restrictions_view = true;
  SpeedUpRestrictionsView(task.database, task.exact_text);
  g_changing_restrictions_view = false;
}

void AfterRestrictionsView(uint32_t database, uint32_t text) {
  if (g_changing_restrictions_view) return;
  static constexpr std::string_view kPrefix = "CREATE VIEW Restrictions_Data_Car ";
  if (!Readable(text, uint32_t(kPrefix.size()))) return;
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  if (std::memcmp(base + text, kPrefix.data(), kPrefix.size()) != 0) return;
  const bool exact_text = ReadDlcSql(text, base) == kRestrictionsView;
  // The view statement is only prepared here; index & rewrite once it has run
  // (drained on the next simulation step via NoteSimulationStep).
  {
    std::lock_guard lock(g_restrictions_view_mutex);
    g_pending_restrictions_view = {true, database, exact_text};
    g_has_pending_restrictions_view.store(true, std::memory_order_release);
  }
}

// ---- Simulation step backpressure gate & pacing --------------------------

std::atomic<uint64_t> g_simulation_steps{0};
std::atomic<int64_t> g_simulation_step_ns{0};
std::atomic<uint64_t> g_title_swaps{0};
std::atomic<bool> g_step_raise_held{false};
std::mutex g_step_gate_mutex;
int64_t g_step_gate_base = 0;

int64_t StepLead() {
  return int64_t(g_simulation_steps.load(std::memory_order_acquire)) -
         int64_t(g_title_swaps.load(std::memory_order_acquire)) - g_step_gate_base;
}

void RaiseStepEvent() {
  auto* kernel = rex::system::kernel_state();
  if (!kernel) return;
  StoreU32(kStepVblankCount, 0u);
  if (auto event = kernel->object_table()->LookupObject<rex::system::XEvent>(
          LoadU32(kStepEventHandle))) {
    event->Set(0, false);
  }
}

uint32_t ReadTu2RenderQueueDepth() {
  auto& prof = lavender_shift::guest_native::GetRenderProfileCounters();
  if (prof.tu2_render_queue_mode.load(std::memory_order_relaxed) != 2u) return UINT32_MAX;
  const uint32_t q = prof.tu2_render_queue_addr.load(std::memory_order_relaxed);
  if (q < 0x10000u || q >= 0xDFFFE000u || ((q & 3u) != 0u)) return UINT32_MAX;
  if (!Readable(q + 60u, 4u) || !Readable(q + 128u, 4u)) return UINT32_MAX;
  // TU2 sub_82404DD0(r24): *(r24 + 60) != 0 ? 1 : *(r24 + 128).
  if (LoadU32(q + 60u) != 0u) return 1u;
  return LoadU32(q + 128u);
}

}  // namespace

namespace lavender_shift::guest_native {

void OnRenderQueueEmpty() {
  if (!REXCVAR_GET(lavender_step_backpressure)) return;
  if (!g_step_raise_held.load(std::memory_order_acquire)) return;
  bool raise = false;
  {
    std::lock_guard lock(g_step_gate_mutex);
    if (g_step_raise_held.load(std::memory_order_relaxed)) {
      const int64_t lead = StepLead();
      if (lead >= 2) {
        g_step_gate_base += lead - 1;
        GetRenderProfileCounters().gate_realigns.fetch_add(1u, std::memory_order_relaxed);
      }
      g_step_raise_held.store(false, std::memory_order_release);
      raise = true;
    }
  }
  if (raise) RaiseStepEvent();
}

void NoteSimulationStep(double seconds) {
  g_simulation_steps.fetch_add(1u, std::memory_order_release);
  if (std::isfinite(seconds) && seconds >= 0.0 && seconds <= 0.25) {
    g_simulation_step_ns.fetch_add(int64_t(std::llround(seconds * 1e9)),
                                   std::memory_order_release);
  }
  DrainPendingRestrictionsView();
}

void NoteTitleSwap() {
  g_title_swaps.fetch_add(1u, std::memory_order_release);
  auto& prof = GetRenderProfileCounters();
  bool raise = false;
  if (g_step_raise_held.load(std::memory_order_acquire)) {
    const uint32_t qd = ReadTu2RenderQueueDepth();
    {
      std::lock_guard lock(g_step_gate_mutex);
      if (g_step_raise_held.load(std::memory_order_relaxed)) {
        int64_t lead = StepLead();
        if (lead >= 2 && qd == 0u) {
          g_step_gate_base += lead - 1;
          lead = 1;
          prof.gate_realigns.fetch_add(1u, std::memory_order_relaxed);
        }
        if (lead < 2) {
          g_step_raise_held.store(false, std::memory_order_release);
          raise = true;
        }
      }
    }
  }
  if (rex::session_probe::Enabled()) {
    std::lock_guard lock(g_step_gate_mutex);
    raise = bool(rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                            UINT64_C(0x8248BCE900000001), raise, true));
    g_step_raise_held.store(
        bool(rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                        UINT64_C(0x8248BCE900000002), g_step_raise_held.load(),
                                        true)));
    g_step_gate_base =
        int64_t(rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                           UINT64_C(0x8248BCE900000003),
                                           uint64_t(g_step_gate_base), true));
  }
  if (raise) RaiseStepEvent();

  {
    using PClock = std::chrono::steady_clock;
    static PClock::time_point s_prev_swap{};
    static uint32_t s_win_frames = 0u;
    static double s_wall_sum_ms = 0.0;
    static double s_max_gap_ms = 0.0;
    const PClock::time_point pnow = PClock::now();
    if (s_prev_swap != PClock::time_point{}) {
      const double gap_ms = std::chrono::duration<double, std::milli>(pnow - s_prev_swap).count();
      if (gap_ms < 250.0) {
        s_wall_sum_ms += gap_ms;
        if (gap_ms > s_max_gap_ms) s_max_gap_ms = gap_ms;
        ++s_win_frames;
        if (s_win_frames >= 600u) {
          const double inv_f = 1.0 / double(s_win_frames);
          const double wall_ms = s_wall_sum_ms * inv_f;
          const uint64_t cull_c = prof.cull_calls.exchange(0u, std::memory_order_relaxed);
          const uint64_t mod_c = prof.model_calls.exchange(0u, std::memory_order_relaxed);
          const uint64_t mod_p9 = prof.model_p9_calls.exchange(0u, std::memory_order_relaxed);
          const uint64_t mod_v48 = prof.model_v48_ns.exchange(0u, std::memory_order_relaxed);
          const uint64_t mod_tot = prof.model_tot_ns.exchange(0u, std::memory_order_relaxed);
          const uint64_t p9b_c = prof.pass9b18_calls.exchange(0u, std::memory_order_relaxed);
          const uint64_t p9b_p9 = prof.pass9b18_p9_ns.exchange(0u, std::memory_order_relaxed);
          const uint64_t p9b_oth = prof.pass9b18_other_ns.exchange(0u, std::memory_order_relaxed);
          const uint64_t slp_c = prof.sleep_calls.exchange(0u, std::memory_order_relaxed);
          const uint64_t slp_ns = prof.sleep_ns.exchange(0u, std::memory_order_relaxed);
          const uint64_t slp_r22 = prof.sleep_r22_misses.exchange(0u, std::memory_order_relaxed);
          const uint64_t slp_b38 = prof.sleep_b38_misses.exchange(0u, std::memory_order_relaxed);
          const uint64_t slp_wk = prof.sleep_wakes.exchange(0u, std::memory_order_relaxed);
          const uint64_t qd_sum = prof.queue_depth_sum.exchange(0u, std::memory_order_relaxed);
          const uint64_t qd_n = prof.queue_depth_samples.exchange(0u, std::memory_order_relaxed);
          const uint64_t g_r = prof.gate_raises.exchange(0u, std::memory_order_relaxed);
          const uint64_t g_h = prof.gate_holds.exchange(0u, std::memory_order_relaxed);
          const uint64_t g_sr = prof.gate_swap_raises.exchange(0u, std::memory_order_relaxed);
          const uint64_t g_to = prof.gate_timeouts.exchange(0u, std::memory_order_relaxed);
          const uint64_t g_ra = prof.gate_realigns.exchange(0u, std::memory_order_relaxed);
          const uint64_t e078_ns = prof.e078_ns.exchange(0u, std::memory_order_relaxed);
          const uint64_t ui_full = prof.ui_full_calls.exchange(0u, std::memory_order_relaxed);
          const uint64_t ui_skip = prof.ui_skip_calls.exchange(0u, std::memory_order_relaxed);
          const double slp_ms = double(slp_ns) * inv_f * 1e-6;
          int64_t cur_lead = 0;
          {
            std::lock_guard lock(g_step_gate_mutex);
            cur_lead = StepLead();
          }
          REXLOG_INFO(
              "RenderThreadProfile (600f): wall={:.3f}ms [work={:.3f} max={:.2f}] | p9b18={:.3f}ms "
              "(p9={:.3f} oth={:.3f} n={:.1f}) | mcull={:.3f}ms (v48={:.3f} n={:.0f} p9={:.0f}) | "
              "cull_n={:.0f} | sleep={:.3f}ms ({:.2f}/f r22={:.2f} b38={:.2f} wake={:.2f} q={:.2f}) | "
              "gate=[lead={} r={} h={} sr={} to={} ra={}] | sim_e078={:.3f}ms | ui={:.2f}/{:.2f}f",
              wall_ms, wall_ms - slp_ms, s_max_gap_ms, double(p9b_p9 + p9b_oth) * inv_f * 1e-6,
              double(p9b_p9) * inv_f * 1e-6, double(p9b_oth) * inv_f * 1e-6, double(p9b_c) * inv_f,
              double(mod_tot) * inv_f * 1e-6, double(mod_v48) * inv_f * 1e-6, double(mod_c) * inv_f,
              double(mod_p9) * inv_f, double(cull_c) * inv_f, slp_ms, double(slp_c) * inv_f,
              double(slp_r22) * inv_f, double(slp_b38) * inv_f, double(slp_wk) * inv_f,
              qd_n ? double(qd_sum) / double(qd_n) : 0.0, cur_lead, g_r, g_h, g_sr, g_to, g_ra,
              double(e078_ns) * inv_f * 1e-6, double(ui_full) * inv_f, double(ui_skip) * inv_f);
          s_win_frames = 0u;
          s_wall_sum_ms = 0.0;
          s_max_gap_ms = 0.0;
        }
      }
    }
    s_prev_swap = pnow;
  }

  if (!REXCVAR_GET(lavender_step_pacing_log)) return;
  using Clock = std::chrono::steady_clock;
  static Clock::time_point last{};
  static Clock::time_point report{};
  static uint64_t last_steps = 0;
  static int64_t last_step_ns = 0;
  static std::array<uint32_t, 4> steps_per_swap{};
  static uint32_t swaps = 0;
  static uint32_t strays = 0;
  static double stray_ms = 0.0;
  const Clock::time_point now = CsSemanticNow();
  const uint64_t steps = g_simulation_steps.load(std::memory_order_acquire);
  const int64_t step_ns = g_simulation_step_ns.load(std::memory_order_acquire);
  if (last != Clock::time_point{} && steps >= last_steps) {
    const uint64_t n = steps - last_steps;
    const double game_ms = double(step_ns - last_step_ns) / 1e6;
    const double wall_ms = std::chrono::duration<double, std::milli>(now - last).count();
    if (wall_ms < 100.0 && (n > 0u || swaps > 0u)) {
      ++steps_per_swap[std::min<uint64_t>(n, 3u)];
      ++swaps;
      stray_ms += std::abs(game_ms - wall_ms);
      strays += std::abs(game_ms - wall_ms) > 4.0;
    }
  }
  last = now;
  last_steps = steps;
  last_step_ns = step_ns;
  if (now - report >= std::chrono::seconds(1)) {
    if (swaps) {
      lavender_shift::diagnostics::RecordEvent(
          "simulation.step_pacing",
          {{"swaps", fmt::format("{}", swaps)},
           {"steps0", fmt::format("{}", steps_per_swap[0])},
           {"steps1", fmt::format("{}", steps_per_swap[1])},
           {"steps2", fmt::format("{}", steps_per_swap[2])},
           {"steps3", fmt::format("{}", steps_per_swap[3])},
           {"strays", fmt::format("{}", strays)},
           {"stray_ms", fmt::format("{:.2f}", stray_ms / swaps)},
           {"gate", REXCVAR_GET(lavender_step_backpressure) ? "on" : "off"}});
    }
    report = now;
    steps_per_swap = {};
    swaps = strays = 0;
    stray_ms = 0.0;
  }
}

}  // namespace lavender_shift::guest_native

// ---- Wave 3.1 Stability Guards (midasm_hook entry points) ----------------

// sub_82DA97F0 +0x40 (0x82DA9830 -> 0x82DA9844): guard stale child vtable
// before Release virtual call at [vtable+12].
bool LavenderGuardChildDispatch(PPCRegister& r11) {
  const uint32_t child = r11.u32;
  const uint32_t vtable = (child >= 0x10000u) ? LoadU32(child) : 0u;
  const bool image_vtable = vtable >= kGuestImageBegin && vtable < kGuestImageEnd;
  const uint32_t method = image_vtable ? LoadU32(vtable + 12u) : 0u;
  if (method >= kGuestImageBegin && method < kGuestImageEnd) return false;
  static std::atomic<uint32_t> skipped{0};
  if (skipped.fetch_add(1u, std::memory_order_relaxed) < 16u) {
    lavender_shift::diagnostics::RecordEvent(
        "object.child_dispatch.stale_child",
        {{"address", "82DA9830"},
         {"child", Hex32(child)},
         {"vtable", Hex32(vtable)},
         {"method", Hex32(method)}});
  }
  return true;
}

// sub_83089298 +0x208 (0x830894A0 -> 0x830894D4): skip dereferencing null
// output handle or null owner at [r31+68].
bool LavenderGuardNullOutputHandle(PPCRegister& r31) {
  const uint32_t handle = r31.u32;
  if (handle >= 0x10000u && LoadU32(handle + 68u) >= 0x10000u) return false;
  static std::atomic<uint32_t> skipped{0};
  if (skipped.fetch_add(1u, std::memory_order_relaxed) < 16u) {
    lavender_shift::diagnostics::RecordEvent(
        "object.output_handle.missing",
        {{"address", "830894A0"}, {"handle", Hex32(handle)}});
  }
  return true;
}

// sub_82FD5FC8 +0x48 (0x82FD6010 -> 0x82FD601C): skip queue vector append
// when [r31+80] {begin, end, capacity} is corrupted.
bool LavenderGuardQueueAppend(PPCRegister& r31) {
  const uint32_t vector = r31.u32 + 80u;
  const uint32_t begin = LoadU32(vector);
  const uint32_t end = LoadU32(vector + 4u);
  const uint32_t capacity = LoadU32(vector + 8u);
  const bool empty = !begin && !end && !capacity;
  const bool ordered = begin >= 0x10000u && begin <= end && end <= capacity &&
                       !((end - begin) & 3u);
  if (empty || ordered) return false;
  static std::atomic<uint32_t> skipped{0};
  if (skipped.fetch_add(1u, std::memory_order_relaxed) < 16u) {
    lavender_shift::diagnostics::RecordEvent(
        "object.queue_append.bad_vector",
        {{"address", "82FD6010"},
         {"queue", Hex32(r31.u32)},
         {"begin", Hex32(begin)},
         {"end", Hex32(end)},
         {"capacity", Hex32(capacity)}});
  }
  return true;
}

// sub_82EE1F00 +0x2C (0x82EE1F2C -> 0x82EE1F38): guard intrusive-ptr AddRef
// on dangling object with non-image vtable.
bool LavenderGuardAssignAddRef(PPCRegister& r11, PPCRegister& r30, PPCRegister& r31) {
  const uint32_t vtable = r11.u32;
  if (vtable >= kGuestImageBegin && vtable < kGuestImageEnd) return false;
  RecordStaleAssign("addref", "82EE1F2C", r30.u32, r31.u32, vtable);
  r31.u64 = 0;
  return true;
}

// sub_82EE1F00 +0x4C (0x82EE1F4C -> 0x82EE1F58): guard intrusive-ptr Release
// on dangling old object with non-image vtable.
bool LavenderGuardAssignRelease(PPCRegister& r3, PPCRegister& r11, PPCRegister& r30) {
  const uint32_t vtable = r11.u32;
  if (vtable >= kGuestImageBegin && vtable < kGuestImageEnd) return false;
  RecordStaleAssign("release", "82EE1F4C", r30.u32, r3.u32, vtable);
  return true;
}

// sub_82B19E18 +0x2C (0x82B19E44 -> 0x82B19E50): sibling intrusive-ptr
// AddRef guard on dangling source object.
bool LavenderTraceRetainVtable(PPCRegister& r4, PPCRegister& r11, PPCRegister& r30,
                               PPCRegister& r31) {
  const uint32_t vtable = r11.u32;
  if (vtable >= kGuestImageBegin && vtable < kGuestImageEnd) return false;
  static std::atomic<uint32_t> skipped{0};
  if (skipped.fetch_add(1u, std::memory_order_relaxed) < 16u) {
    lavender_shift::diagnostics::RecordEvent(
        "object.retain.stale_source",
        {{"address", "82B19E44"},
         {"destination", Hex32(r30.u32)},
         {"source_slot", Hex32(r4.u32)},
         {"object", Hex32(r31.u32)},
         {"vtable", Hex32(vtable)}});
  }
  r31.u64 = 0;
  return true;
}

// sub_82D76990 +0x38 (0x82D769C8): fail cleanly before null vtable deref when
// a saved tyre physics record is unavailable.
void LavenderRequireTyrePhysicsRecord(PPCRegister& r30) {
  if (!Readable(r30.u32, 4u) || LoadU32(r30.u32)) return;
  lavender_shift::diagnostics::RecordEvent(
      "dlc.saved_content_unavailable",
      {{"record", "tyre_physics"}, {"action", "restore_content"}});
  if (!lavender_shift::fh2_render_test::Enabled()) {
    lavender_shift::platform::ShowFatalError(
        "Saved upgrade unavailable",
        "A saved car's tyre upgrade is unavailable. Re-enable its DLC or re-import the "
        "missing content, then retry. Your saved car and purchased parts have been preserved.");
  }
  lavender_shift::platform::ExitImmediately(1307);
}

// sub_82EC8898 +0x10 (0x82EC88A8): clamp oversized geometry output count > 19
// for 544-byte caller result slots.
void LavenderValidateGeometryOutput(PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {
  constexpr uint32_t kMaximumIndexCount = 19u;
  const uint32_t count = LoadU8(r5.u32 + 4u);
  if (count <= kMaximumIndexCount) return;

  StoreU8(r5.u32 + 4u, 0u);
  lavender_shift::diagnostics::RecordEvent(
      "geometry.entry.oversized_count_repair",
      {{"address", "82EC88A8"},
       {"consumer", "82EC88A8"},
       {"owner", Hex32(r4.u32)},
       {"entry", Hex32(r5.u32)},
       {"count", Hex32(count)},
       {"maximum", Hex32(kMaximumIndexCount)},
       {"output", Hex32(r6.u32)}});
}

// sub_82EC8898 +0x38 (0x82EC88D0): redirect unreadable 3-byte triplet lookup
// pointer at [r5+0] and r11 to a zero-index buffer.
void LavenderValidateGeometryLookup(PPCRegister& r4, PPCRegister& r5, PPCRegister& r6,
                                    PPCRegister& r11) {
  constexpr uint32_t kTripletSize = 3u;
  if (Readable(r11.u32, kTripletSize)) return;

  const uint32_t original_pointer = r11.u32;
  const uint32_t original_count = LoadU8(r5.u32 + 4u);
  const uint32_t fallback = GeometryZeroIndexBuffer();
  StoreU32(r5.u32, fallback);
  r11.u64 = fallback;

  lavender_shift::diagnostics::RecordEvent(
      "geometry.lookup.unreadable_triplet_repair",
      {{"address", "82EC88D0"},
       {"consumer", "82EC88D0"},
       {"owner", Hex32(r4.u32)},
       {"entry", Hex32(r5.u32)},
       {"output", Hex32(r6.u32)},
       {"count", Hex32(original_count)},
       {"pointer", Hex32(original_pointer)},
       {"fallback", Hex32(fallback)}});
}

// sub_82EC96B8 +0x54 (0x82EC970C): validate primary byte-index list count
// (max 8 for 8x544B stack slots) and readability at [r29+4].
void LavenderValidateGeometryIndexList(PPCRegister& r8, PPCRegister& r29, PPCRegister& r31) {
  const uint32_t count = r8.u32 & 0xFFu;
  if (count == 0u) return;

  const uint32_t list = LoadU32(r29.u32 + 4u);
  constexpr uint32_t kMaximumResultCount = 8u;
  if (count > kMaximumResultCount) {
    StoreU8(r29.u32 + 9u, 0u);
    r8.u64 = 0;
    lavender_shift::diagnostics::RecordEvent(
        "geometry.index.oversized_list_repair",
        {{"address", "82EC970C"},
         {"consumer", "82EC9724"},
         {"owner", Hex32(r31.u32)},
         {"entry", Hex32(r29.u32)},
         {"count_address", Hex32(r29.u32 + 9u)},
         {"count", Hex32(count)},
         {"maximum", Hex32(kMaximumResultCount)},
         {"list", Hex32(list)},
         {"repair", "entry_count_zeroed"}});
    return;
  }

  if (Readable(list, count)) return;

  StoreU8(r29.u32 + 9u, 0u);
  r8.u64 = 0;
  lavender_shift::diagnostics::RecordEvent(
      "geometry.index.unreadable_list_repair",
      {{"address", "82EC970C"},
       {"consumer", "82EC9724"},
       {"owner", Hex32(r31.u32)},
       {"entry", Hex32(r29.u32)},
       {"count_address", Hex32(r29.u32 + 9u)},
       {"count", Hex32(count)},
       {"list", Hex32(list)},
       {"repair", "entry_count_zeroed"}});
}

// sub_82EC96B8 +0xF4 (0x82EC97AC): validate secondary byte-index list at
// [r29+0] with count at [r29+8].
void LavenderValidateGeometrySecondaryIndexList(PPCRegister& r6, PPCRegister& r29,
                                                PPCRegister& r31) {
  const uint32_t count = r6.u32 & 0xFFu;
  if (count == 0u) return;

  const uint32_t list = LoadU32(r29.u32);
  if (Readable(list, count)) return;

  StoreU8(r29.u32 + 8u, 0u);
  r6.u64 = 0;
  lavender_shift::diagnostics::RecordEvent(
      "geometry.index.unreadable_secondary_list_repair",
      {{"address", "82EC97AC"},
       {"consumer", "82EC97C4"},
       {"owner", Hex32(r31.u32)},
       {"entry", Hex32(r29.u32)},
       {"count_address", Hex32(r29.u32 + 8u)},
       {"count", Hex32(count)},
       {"list", Hex32(list)},
       {"repair", "entry_count_zeroed"}});
}

// sub_825A15B0 +0x58 (0x825A1608): rebuild cached car upgrade views when the
// fresh-load branch populated r31+60.
void LavenderInitializeCarUpgradeViews(PPCRegister& r31) {
  if (!Readable(r31.u32, 64u) || !LoadU32(r31.u32 + 60u) ||
      !LoadU32(kCarUpgradeViewsGuardGlobal)) {
    return;
  }
  const uint32_t current = CallGuest(kCarUpgradeGetCurrentCar, {r31.u32});
  if (!current) return;
  CallGuest(kCarUpgradeRebuildViews, {r31.u32, current});
  lavender_shift::diagnostics::RecordEvent(
      "save.upgrade_views.initialized",
      {{"profile", Hex32(r31.u32)}, {"garage_id", fmt::format("{}", current)}});
}

// ---- Wave 3.2 Simulation Step Backpressure Gate (0x8248BCE8) -------------

void LavenderGateSimulationStep(PPCRegister& r11) {
  const bool trace = rex::session_probe::Enabled();
  if (trace) {
    rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                               UINT64_C(0x8248BCE800000000), r11.u64);
  }

  using Clock = std::chrono::steady_clock;
  static Clock::time_point held_since{};
  static uint64_t raises = 0;
  static uint64_t holds = 0;
  static uint64_t swap_raises = 0;
  static uint64_t timeouts = 0;
  static double held_ms = 0.0;
  static Clock::time_point report{};
  const Clock::time_point now = CsSemanticNow();
  if (held_since != Clock::time_point{} && !g_step_raise_held.load(std::memory_order_acquire)) {
    held_ms += std::chrono::duration<double, std::milli>(now - held_since).count();
    held_since = {};
    ++swap_raises;
    lavender_shift::guest_native::GetRenderProfileCounters().gate_swap_raises.fetch_add(
        1u, std::memory_order_relaxed);
  }
  if ((r11.u32 & 0xFFu) != 0u) {
    auto& prof = lavender_shift::guest_native::GetRenderProfileCounters();
    std::lock_guard lock(g_step_gate_mutex);
    if (trace && rex::session_probe::Replaying()) {
      r11.u64 = rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                           UINT64_C(0x8248BCE800000001), 0, true);
      g_step_raise_held.store(bool(rex::session_probe::Scalar(
          rex::session_probe::Kind::kHostHook, UINT64_C(0x8248BCE800000002), 0, true)));
      g_step_gate_base = int64_t(rex::session_probe::Scalar(
          rex::session_probe::Kind::kHostHook, UINT64_C(0x8248BCE800000003), 0, true));
      return;
    }
    bool hold = false;
    if (REXCVAR_GET(lavender_step_backpressure)) {
      int64_t lead = StepLead();
      if (lead < 0) {
        g_step_gate_base += lead;
        lead = 0;
      }
      if (lead >= 2) {
        if (held_since == Clock::time_point{}) {
          held_since = now;
          ++holds;
          prof.gate_holds.fetch_add(1u, std::memory_order_relaxed);
        }
        const double max_hold = REXCVAR_GET(lavender_step_backpressure_max_hold_ms);
        if (std::chrono::duration<double, std::milli>(now - held_since).count() < max_hold) {
          hold = true;
        } else {
          g_step_gate_base += lead;
          ++timeouts;
          prof.gate_timeouts.fetch_add(1u, std::memory_order_relaxed);
        }
      }
    }
    g_step_raise_held.store(hold, std::memory_order_release);
    if (hold) {
      r11.u64 = 0;
    } else {
      if (held_since != Clock::time_point{}) {
        held_ms += std::chrono::duration<double, std::milli>(now - held_since).count();
        held_since = {};
      }
      ++raises;
      prof.gate_raises.fetch_add(1u, std::memory_order_relaxed);
    }
    if (trace) {
      rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                 UINT64_C(0x8248BCE800000001), r11.u64);
      rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                 UINT64_C(0x8248BCE800000002), hold);
      rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
                                 UINT64_C(0x8248BCE800000003), uint64_t(g_step_gate_base));
    }
  }
  if (now - report >= std::chrono::seconds(10)) {
    if (report != Clock::time_point{} && REXCVAR_GET(lavender_step_backpressure)) {
      lavender_shift::diagnostics::RecordEvent(
          "simulation.step_gate",
          {{"raises", fmt::format("{}", raises)},
           {"holds", fmt::format("{}", holds)},
           {"swap_raises", fmt::format("{}", swap_raises)},
           {"timeouts", fmt::format("{}", timeouts)},
           {"held_ms", fmt::format("{:.1f}", held_ms)}});
    }
    report = now;
    raises = holds = swap_raises = timeouts = 0;
    held_ms = 0.0;
  }
}

// ---- Wave 3.2 SQLite Prepare Hook (0x82D9FB0C) ---------------------------

void LavenderTraceDlcSqlPrepare(PPCRegister& r3, PPCRegister& r15, PPCRegister& r30) {
  static std::atomic<uint32_t> count{0};
  if (lavender_shift::diagnostics::IsCpuProfilerEnabled()) {
    lavender_shift::diagnostics::RecordCpuSqlQueryCall();
    thread_local int64_t prev_prepare_ns = 0;
    const int64_t now_ns = lavender_shift::diagnostics::CpuProfilerSteadyNowNs();
    if (prev_prepare_ns > 0) {
      const int64_t delta_ns = now_ns - prev_prepare_ns;
      if (delta_ns > 0 && delta_ns < 500'000'000ll) {
        lavender_shift::diagnostics::AddCpuStageNs(
            lavender_shift::diagnostics::CpuStage::kSqlQuery, delta_ns);
      }
    }
    prev_prepare_ns = now_ns;
  }
  if (REXCVAR_GET(lavender_game_db_indexes)) AfterRestrictionsView(r15.u32, r30.u32);
  if (REXCVAR_GET(lavender_sql_profile)) ProfileSqlPrepare(r30.u32);
  if (!DlcSqlTraceEnabled()) return;
  const auto sql = ReadDlcSql(r30.u32, rex::system::kernel_state()->memory()->virtual_membase());
  if (DlcSqlRelevant(sql) && count.fetch_add(1u, std::memory_order_relaxed) < 512u) {
    lavender_shift::diagnostics::RecordEvent(
        "dlc.sql_prepare",
        {{"database", Hex32(r15.u32)},
         {"result", fmt::format("{}", r3.s32)},
         {"sql", sql}});
  }
}
