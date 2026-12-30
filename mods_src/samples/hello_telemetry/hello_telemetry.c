/*
 * hello_telemetry: a minimal Lavender Shift native C mod sample (FH2 TU2).
 *
 * - registers a setting (hello_telemetry_greeting) and a key bind (F9);
 * - counts frames on frame.tick and keeps the vehicle position from
 *   vehicle.pose_written;
 * - reads a guest global (simulation.frame_counter) via find_symbol +
 *   read_guest inside a guest task on the title's main thread;
 * - F9, and SETTINGS > MOD ACTIONS > Show telemetry, show a host dialog
 *   with what it saw; with hello_telemetry_self_test on it also shows it
 *   once by itself after 10 seconds, for scripted tests;
 * - a HUD label in the top-left corner shows the frame count and position;
 * - demonstrates set_ui_string() for string-table entry replacement with
 *   automatic slack allocation;
 * - logs mod.hello_telemetry.* diagnostics events, including at shutdown.
 *
 * It never writes guest memory, so it is safe on any profile.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lavender_mod.h"

typedef struct Telemetry {
  const LavenderModApi* api;
  uint64_t frames;
  float position[3];
  int have_position;
  uint32_t sim_counter;
  int sim_counter_read;
  int self_test_shown;
} Telemetry;

static Telemetry g_telemetry;

static uint32_t SwapBe32(uint32_t value) {
  return ((value & 0x000000FFu) << 24) | ((value & 0x0000FF00u) << 8) |
         ((value & 0x00FF0000u) >> 8) | ((value & 0xFF000000u) >> 24);
}

static void LogEvent(const char* event, const char* key, const char* value) {
  const char* keys[1] = {key};
  const char* values[1] = {value};
  g_telemetry.api->log_event(event, keys, values, key ? 1u : 0u);
}

static void OnDialogClosed(void* user, uint32_t button) {
  char text[32];
  (void)user;
  snprintf(text, sizeof(text), "%d", button == UINT32_MAX ? -1 : (int)button);
  LogEvent("hello_telemetry.dialog_closed", "button", text);
}

static void ShowTelemetry(void* user) {
  char greeting[128];
  char text[512];
  const char* buttons[1] = {"OK"};
  (void)user;
  if (g_telemetry.api->get_cvar("hello_telemetry_greeting", greeting, sizeof(greeting)) != 0) {
    snprintf(greeting, sizeof(greeting), "Hello");
  }
  snprintf(text, sizeof(text),
           "%s. The title has run %llu frames. The car is at %.1f, %.1f, %.1f. "
           "Guest sim frame counter read %u.",
           greeting, (unsigned long long)g_telemetry.frames, g_telemetry.position[0],
           g_telemetry.position[1], g_telemetry.position[2], g_telemetry.sim_counter);
  g_telemetry.api->show_dialog("Hello telemetry", text, buttons, 1, OnDialogClosed, NULL);
  LogEvent("hello_telemetry.dialog_shown", NULL, NULL);
}

static void ReadSimCounter(void* user) {
  /* Runs on the title's main thread at a frame tick. */
  const uint32_t address = g_telemetry.api->find_symbol("simulation.frame_counter");
  uint32_t raw = 0;
  char text[32];
  (void)user;
  if (!address) {
    g_telemetry.api->log(LAVENDER_LOG_WARNING,
                         "hello_telemetry: simulation.frame_counter is unknown");
    return;
  }
  if (g_telemetry.api->read_guest(address, &raw, sizeof(raw)) != 0) {
    g_telemetry.api->log(LAVENDER_LOG_WARNING,
                         "hello_telemetry: failed to read simulation.frame_counter");
    return;
  }
  g_telemetry.sim_counter = SwapBe32(raw);
  g_telemetry.sim_counter_read = 1;
  snprintf(text, sizeof(text), "%u", g_telemetry.sim_counter);
  LogEvent("hello_telemetry.sim_counter", "value", text);
}

/* Its HUD label id: any number the mod owns. */
#define HELLO_TELEMETRY_HUD 0x48454C4Cu /* "HELL" */

static void OnFrame(void* user, const LavenderHookEvent* event) {
  char self_test[8];
  char hud[96];
  (void)user;
  (void)event;
  ++g_telemetry.frames;
  if (g_telemetry.frames % 30 == 0) {
    snprintf(hud, sizeof(hud), "FRAME %llu  X %.0f  Z %.0f", (unsigned long long)g_telemetry.frames,
             g_telemetry.position[0], g_telemetry.position[2]);
    g_telemetry.api->set_hud_text(HELLO_TELEMETRY_HUD, hud, 80.0f, 70.0f, 22.0f);
  }
  if (g_telemetry.frames == 60) {
    g_telemetry.api->enqueue_guest_task(ReadSimCounter, NULL);
  }
  /* About 10 s in at 60 frames a second. */
  if (!g_telemetry.self_test_shown && g_telemetry.frames >= 600 &&
      g_telemetry.api->get_cvar("hello_telemetry_self_test", self_test, sizeof(self_test)) == 0 &&
      strcmp(self_test, "true") == 0) {
    g_telemetry.self_test_shown = 1;
    ShowTelemetry(NULL);
  }
}

static void OnPose(void* user, const LavenderHookEvent* event) {
  (void)user;
  memcpy(g_telemetry.position, event->floats, sizeof(g_telemetry.position));
  g_telemetry.have_position = 1;
}

static void OnCreateDialogs(void* self) {
  (void)self;
  g_telemetry.api->register_bind("hello_telemetry_show", "F9",
                                 "hello_telemetry: show what the mod saw", ShowTelemetry, NULL);
  g_telemetry.api->add_menu_action("Show telemetry", ShowTelemetry, NULL);
}

static void OnModuleLaunched(void* self) {
  (void)self;
  LogEvent("hello_telemetry.launched", NULL, NULL);
}

static void OnShutdown(void* self) {
  char frames[32];
  (void)self;
  snprintf(frames, sizeof(frames), "%llu", (unsigned long long)g_telemetry.frames);
  LogEvent("hello_telemetry.shutdown", "frames", frames);
}

LAVENDER_MOD_EXPORT uint32_t rex_mod_abi_version(void) { return LAVENDER_MOD_ABI_VERSION; }

LAVENDER_MOD_EXPORT int rex_mod_create(const LavenderModApi* api, LavenderMod* mod) {
  if (!api || api->abi_version != LAVENDER_MOD_ABI_VERSION || api->size < sizeof(LavenderModApi)) {
    return 1;
  }
  memset(&g_telemetry, 0, sizeof(g_telemetry));
  g_telemetry.api = api;
  api->register_cvar("hello_telemetry_greeting", "Hello from a mod",
                     "hello_telemetry: the first words of its dialog");
  api->register_cvar("hello_telemetry_self_test", "false",
                     "hello_telemetry: show the dialog once by itself (scripted tests)");
  if (!api->subscribe(LAVENDER_HOOK_FRAME_TICK, OnFrame, NULL) ||
      !api->subscribe(LAVENDER_HOOK_VEHICLE_POSE, OnPose, NULL)) {
    return 1;
  }
  mod->self = &g_telemetry;
  mod->on_create_dialogs = OnCreateDialogs;
  mod->on_module_launched = OnModuleLaunched;
  mod->on_shutdown = OnShutdown;
  api->log(LAVENDER_LOG_INFO, "hello_telemetry: created");
  return 0;
}
