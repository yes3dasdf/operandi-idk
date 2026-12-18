// tetopath — AppKit seam. Cocoa calls live only in this file; the C++ core stays
// portable (docs/architecture/01-standalone-shell.md §2).
//
// The tetogui-fork migration freeze is lifted (2026-11-01): normal tetopath
// app development continues here, while the standalone Teto app lives at
// <analysis-workspace>/project/idk/teto.
//
// Phase 5b: the render lifecycle lives in `tetopath::RenderSupervisor`
// (docs/design/10-supervisor.md). This file keeps only the window, the view,
// the settings pane, the live fingerprint timer, the keyboard alternate
// surface, and the marshalling of supervisor callbacks to the main queue.

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <dispatch/dispatch.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "tetopath/actionbar.h"
#include "tetopath/camera.h"
#include "tetopath/demo.h"
#include "tetopath/library.h"
#include "tetopath/lighting.h"
#include "tetopath/live.h"
#include "tetopath/materialx.h"
#include "tetopath/modeling.h"
#include "tetopath/nodegraph.h"
#include "tetopath/settings.h"
#include "tetopath/supervisor.h"
#include "tetopath/viewport.h"

@class NodeCanvasView;
@class RenderView;
@class SettingsPanel;
@class CameraPanel;
@class LibraryPanel;
@class LibraryGridView;
@class LightingPanel;
@class BottomBarView;

// The lighting-lab panel is an optional host surface. Declaring the two calls
// the render plumbing makes keeps this seam independent of whether a given
// build includes the panel (the lighting core itself is always present).
@protocol LightingPanelHost <NSObject>
- (void)rebuild;
- (void)refreshStatus;
@end

namespace {
NSString* ns(const std::string& s);
void show_alert(NSWindow* window, NSString* title, NSString* info);
// Defined with the lighting panel below; declared here because the viewport
// markers share the same role colors and type badges.
NSColor* role_color(const std::string& role);
NSString* light_badge(const std::string& type);

// Clickable viewport tools. Select is the default; the other three make a
// plain left drag navigate without needing a modifier. Modifier bindings always
// win over the active tool, so the documented Option-based map never changes.
enum NavigationTool {
  kNavToolSelect = 0,
  kNavToolOrbit = 1,
  kNavToolPan = 2,
  kNavToolZoom = 3,
};

struct AppState {
  tetopath::Scene scene;
  std::mutex mu;
  std::vector<unsigned char> rgb;  // display-space bytes
  int w = 0, h = 0;

  std::unique_ptr<tetopath::RenderSupervisor> supervisor;
  tetopath::LiveWatch watch;
  // Every start gets a fresh token; queued callbacks from an older generation
  // are dropped even if the supervisor has already joined its worker.
  std::atomic<uint64_t> display_token{0};
  bool live = true;  // main thread only
  // Render resolution is a supervisor-config control, not a document channel.
  // With the override off the scene's KernelSettings.resolution wins; an
  // imported scene that never declared one falls back to 320x240 and the
  // shell warns instead of pretending the source carried a size.
  bool resolution_override = false;
  std::string resolution = "320x240";
  // OV3.5 production caustic photon map (docs/design/36). Off by default; the
  // four knobs are host render options, never scene channels.
  int caustics = 0;
  int caustic_photons = 1048576;
  double caustic_radius_scale = 0.004;
  int caustic_max_bounces = 8;
  double caustic_vote_strength = 0.0;
  double caustic_vote_cap = 0.25;
  // Last imported/exported scene. Only used for save-panel defaults; the
  // document itself stays the single source of truth (docs/design/09).
  std::string document_path;
  // Imported material catalog. It is app state, not document state: entries
  // only become scene items when the Library tab adds one (docs/design/26).
  tetopath::MaterialLibrary library;
  std::string library_path;
  // Thumbnail cache for the current catalog (docs/design/26 §4.1). The job is
  // app state: one background pass renders each missing material ball.
  std::string library_thumb_dir;
  std::atomic<bool> library_thumbs_running{false};

  // Lighting lab state (docs/design/27-lighting-lab.md). Selection and the
  // workspace toggles are host state; every light edit still lands in the
  // document through LightingForm, so the live fingerprint restarts the render.
  tetopath::LightingHistory lighting_history;
  std::vector<tetopath::LightRig> light_rigs;
  std::vector<std::string> light_rig_files;  // parallel to light_rigs
  std::vector<uint64_t> selected_lights;
  bool lighting_frozen = false;
  bool lighting_bypass = false;    // before/after: render with lighting off
  // Continuous slider edits coalesce into one undo step: the first write is
  // live, the history snapshot lands after the last change goes idle.
  bool lighting_pending_commit = false;
  double lighting_edit_deadline = 0.0;
  // Preset comparison: A is the lighting before the preset, B after it.
  tetopath::Scene preset_compare_a;
  tetopath::Scene preset_compare_b;
  bool has_preset_compare = false;
  bool compare_showing_b = false;
  // Debug overlays (persisted in NSUserDefaults).
  bool dbg_light_positions = true;
  bool dbg_light_directions = true;
  bool dbg_light_cones = true;
  bool dbg_light_ranges = false;
  bool dbg_shadow_coverage = false;
  bool dbg_overexposure = false;
  bool dbg_unlit = false;
  bool dbg_linked_out = false;

  // 3D viewport navigation (docs/design/27-viewport-navigation.md). The view
  // camera is transient: it rides to the renderer through SupervisorConfig's
  // CameraOverride and only edits the document through an explicit Apply.
  tetopath::ViewportSession viewport;
  std::string navigation_path;  // Application Support/tetopath/navigation.json
  bool nav_dirty = false;       // camera moved, a preview render is pending
  bool nav_final = false;       // release/command needs a full-quality restart
  bool nav_previewing = false;  // the last restart was a navigation preview
  bool nav_prefs_open = false;
  int nav_tool = kNavToolSelect;  // clickable orbit/pan/zoom tool
  double nav_last_tick = 0.0;
  double nav_last_preview = 0.0;
  double nav_settle_deadline = 0.0;  // debounce before the full-quality refine

  // Modeling tools (docs/design/31-modeling-tools.md). Preferences are host
  // state; transforms write document channels and are snapshotted once per
  // confirmed gesture. The surface-focus tool is a separate click state so it
  // can never turn into a selection or a transform drag.
  tetopath::ModelingSettings modeling;
  std::string modeling_path;  // Application Support/tetopath/modeling.json
  tetopath::ModelingHistory modeling_history;
  tetopath::TransformSession transform;
  tetopath::TransformMode transform_mode = tetopath::TransformMode::kNone;
  bool surface_focus_tool = false;
  int last_edit_family = 0;  // 0 none, 1 lighting, 2 modeling (undo routing)
  // Subtle surface-focus feedback; the view draws it until this deadline.
  double focus_feedback_until = 0.0;
  std::string focus_feedback;
  bool focus_feedback_error = false;
};
AppState* g_state = nullptr;
SettingsPanel* g_panel = nil;   // the kernel-settings tab; rebuilt from the catalog
NodeCanvasView* g_canvas = nil;  // the graph canvas, for live reloads
CameraPanel* g_camera_panel = nil;  // the render-camera tab
LibraryPanel* g_library_panel = nil;  // imported material catalog tab
LibraryGridView* g_library_popover_grid = nil;  // material browser popover
NSPopover* g_library_popover = nil;   // transient thumbnail palette
id<LightingPanelHost> g_lighting_panel = nil;  // optional lighting lab tab
BottomBarView* g_bar = nil;         // the bottom text strip
RenderView* g_view = nil;           // the image, for focus/Beauty
NSTabView* g_settings_tabs = nil;   // right pane: Kernel / Camera tabs
NSSplitView* g_workspace_split = nil;  // viewport+graph | inspector
NSSplitView* g_editor_split = nil;     // viewport / node graph
NSView* g_inspector_pane = nil;
NSView* g_node_pane = nil;
CGFloat g_saved_inspector_width = 300.0;
CGFloat g_saved_editor_height = 300.0;
BOOL g_restoring_layout = NO;
const CGFloat kDefaultInspectorWidth = 300.0;
const CGFloat kDefaultEditorHeight = 300.0;
const CGFloat kMinInspectorWidth = 270.0;
const CGFloat kMinEditorHeight = 150.0;
const CGFloat kMinViewportHeight = 220.0;
const CGFloat kMinWorkspaceWidth = 540.0;

void adjust_exposure(AppState* state, double factor) {
  tetopath::Item* ks = state->scene.find_first("KernelSettings");
  if (!ks) return;
  tetopath::Channel& c = ks->channel("exposure");
  double v = (c.type == tetopath::Channel::kFloat || c.type == tetopath::Channel::kPercent)
                 ? c.f
                 : 1.0;
  v = std::max(0.05, std::min(20.0, v * factor));
  c.type = tetopath::Channel::kFloat;
  c.f = v;
}

void adjust_adaptive_strength(AppState* state, double factor) {
  tetopath::Item* ks = state->scene.find_first("KernelSettings");
  if (!ks) return;
  tetopath::Channel& c = ks->channel("adaptiveStrength");
  double v = (c.type == tetopath::Channel::kFloat || c.type == tetopath::Channel::kPercent)
                 ? c.f
                 : 0.33;
  v = std::max(0.02, std::min(1.0, v * factor));
  c.type = tetopath::Channel::kPercent;
  c.f = v;
}

void cycle_display(AppState* state) {
  tetopath::Item* ks = state->scene.find_first("KernelSettings");
  if (!ks) return;
  std::string cur = state->scene.eval_string(*ks, "display", "sRGB");
  for (char& ch : cur) ch = char(std::tolower(static_cast<unsigned char>(ch)));
  // PC5: the cycle follows the fixed display order; sRGB709/Filmic/AgX are
  // host-only, so the app uses the CPU post path for them automatically.
  const char* next =
      cur == "srgb"     ? "ACES"
      : cur == "aces"   ? "Linear"
      : cur == "linear" ? "sRGB709"
      : cur == "srgb709" ? "Filmic"
      : cur == "filmic"  ? "AgX"
                         : "sRGB";
  tetopath::Channel& c = ks->channel("display");
  c.type = tetopath::Channel::kString;
  c.s = next;
}

NSString* decorate_title(NSString* base, const std::string& label) {
  if (label.empty()) return base;
  return [NSString stringWithFormat:@"%@ · %s", base, label.c_str()];
}

NSString* status_title(const tetopath::SupervisorStatus& st) {
  NSString* base = @"tetopath";
  const char* backend = st.backend.empty() ? "render" : st.backend.c_str();
  switch (st.state) {
    case tetopath::SupervisorState::kRendering:
      if (st.pass > 0)
        base = [NSString stringWithFormat:@"tetopath — %s %d/%d spp", backend, st.pass,
                                          st.passes];
      else
        base = @"tetopath — starting…";
      break;
    case tetopath::SupervisorState::kPaused:
      base = [NSString stringWithFormat:@"tetopath — %s paused %d/%d spp", backend,
                                        st.pass, st.passes];
      break;
    case tetopath::SupervisorState::kDone: {
      const int lo = st.stats.min_samples, hi = st.stats.max_samples,
                cap = st.stats.spp;
      base = lo < hi
                 ? [NSString stringWithFormat:@"tetopath — %s done %d..%d/%d spp",
                                              backend, lo, hi, cap]
                 : [NSString stringWithFormat:@"tetopath — %s done %d spp", backend, cap];
      // LM1: the title carries the classifier's rejection reason so a full
      // restart on a shading/placement/light edit is visible without opening
      // the status log.
      if (!st.stats.full_update_reason.empty()) {
        base = [NSString stringWithFormat:@"%@ · %s", base,
                                          st.stats.full_update_reason.c_str()];
      }
      break;
    }
    case tetopath::SupervisorState::kFailed:
      base = [NSString stringWithFormat:@"tetopath — failed: %s", st.error.c_str()];
      break;
    case tetopath::SupervisorState::kIdle:
      base = @"tetopath — idle";
      break;
  }
  return decorate_title(base, st.label);
}

void start_render(AppState* state, std::string reason, bool preview = false);
std::string effective_resolution(const AppState& state);
std::string directory_with_slash(const std::string& path);

bool lighting_selected(uint64_t id) {
  if (!g_state) return false;
  for (uint64_t selected : g_state->selected_lights)
    if (selected == id) return true;
  return false;
}

void lighting_select(uint64_t id, bool add) {
  if (!g_state) return;
  std::vector<uint64_t>& selection = g_state->selected_lights;
  if (!add) {
    selection.clear();
    if (id) selection.push_back(id);
    return;
  }
  auto it = std::find(selection.begin(), selection.end(), id);
  if (it == selection.end())
    selection.push_back(id);
  else
    selection.erase(it);
}

void lighting_prune_selection(AppState* state) {
  if (!state) return;
  std::vector<uint64_t> kept;
  for (uint64_t id : state->selected_lights) {
    if (tetopath::find_lighting_item(state->scene, id)) kept.push_back(id);
  }
  state->selected_lights.swap(kept);
}

// A document edit that must become one lighting undo step. The live timer
// would eventually restart, but lighting is a direct-manipulation surface:
// start immediately when live is enabled, exactly like the viewport's
// navigation restarts.
void lighting_commit(AppState* state, const char* reason, bool structural) {
  if (!state) return;
  state->lighting_history.record(state->scene);
  state->last_edit_family = 1;
  state->lighting_pending_commit = false;
  lighting_prune_selection(state);
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (g_lighting_panel) {
    if (structural) [g_lighting_panel rebuild];
    else [g_lighting_panel refreshStatus];
  }
  if (state->live) start_render(state, reason ? reason : "lighting");
}

// A direct-manipulation write. Continuous controls defer the history snapshot
// until the drag settles so one slider gesture is one undo step; the render
// still restarts immediately through the supervisor.
void lighting_apply(AppState* state, const char* reason, bool commit_now,
                    bool structural) {
  if (!state) return;
  if (state->lighting_frozen) {
    NSBeep();
    if (g_lighting_panel) [g_lighting_panel rebuild];
    return;
  }
  if (commit_now) {
    state->lighting_history.record(state->scene);
    state->last_edit_family = 1;
    state->lighting_pending_commit = false;
  } else {
    state->lighting_pending_commit = true;
    state->lighting_edit_deadline =
        [NSDate timeIntervalSinceReferenceDate] + 0.35;
  }
  lighting_prune_selection(state);
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (g_lighting_panel) {
    if (structural) [g_lighting_panel rebuild];
    else [g_lighting_panel refreshStatus];
  }
  if (state->live) start_render(state, reason ? reason : "lighting");
}

void lighting_set_frozen(AppState* state, bool frozen) {
  if (!state) return;
  // Freeze is workspace state, not a document edit: flipping it off must work
  // while frozen and must not spend a lighting undo step.
  state->lighting_frozen = frozen;
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
}

void lighting_undo(AppState* state) {
  if (!state) return;
  if (!state->lighting_history.undo(&state->scene)) {
    NSBeep();
    return;
  }
  lighting_prune_selection(state);
  state->has_preset_compare = false;
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (state->live) start_render(state, "lighting undo");
}

void lighting_redo(AppState* state) {
  if (!state) return;
  if (!state->lighting_history.redo(&state->scene)) {
    NSBeep();
    return;
  }
  lighting_prune_selection(state);
  state->has_preset_compare = false;
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (state->live) start_render(state, "lighting redo");
}

// Before/after renders through a copy with every light and the sky disabled.
// The document is not modified; the next start returns to the real lighting.
tetopath::Scene lighting_bypass_scene(const tetopath::Scene& scene) {
  tetopath::Scene copy = tetopath::clone_scene(scene);
  for (tetopath::Item& item : copy.items) {
    if (tetopath::is_light_type(item.type)) {
      tetopath::Channel& enabled = item.channel("enabled");
      enabled.type = tetopath::Channel::kBool;
      enabled.b = false;
    } else if (item.type == "SkyLight") {
      tetopath::Channel& intensity = item.channel("intensity");
      intensity.type = tetopath::Channel::kFloat;
      intensity.f = 0.0;
    }
  }
  return copy;
}

void toggle_lighting_bypass(AppState* state) {
  if (!state) return;
  state->lighting_bypass = !state->lighting_bypass;
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (state->live) start_render(state, "lighting before/after");
}

bool lighting_apply_preset(AppState* state, const std::string& id,
                           std::string* err) {
  if (!state) return false;
  // Keep the current lights as compare A; the preset result becomes B.
  state->preset_compare_a = tetopath::capture_lighting_state(state->scene);
  if (!tetopath::apply_light_preset(&state->scene, id, err)) return false;
  state->preset_compare_b = tetopath::capture_lighting_state(state->scene);
  state->has_preset_compare = true;
  state->compare_showing_b = true;
  state->selected_lights.clear();
  lighting_commit(state, "lighting preset", true);
  return true;
}

void lighting_toggle_compare(AppState* state) {
  if (!state || !state->has_preset_compare) return;
  const tetopath::Scene& target = state->compare_showing_b ? state->preset_compare_a
                                                           : state->preset_compare_b;
  std::string err;
  if (!tetopath::restore_lighting_state(&state->scene, target, &err)) {
    if (!err.empty()) show_alert(nil, @"Lighting compare", ns(err));
    return;
  }
  state->compare_showing_b = !state->compare_showing_b;
  lighting_prune_selection(state);
  state->lighting_history.record(state->scene);
  state->last_edit_family = 1;
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (state->live) start_render(state, "lighting compare");
}

void load_lighting_debug_prefs(AppState* state) {
  if (!state) return;
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  auto read = [&](const char* key, bool* value) {
    NSString* k = [NSString stringWithUTF8String:key];
    if ([defaults objectForKey:k]) *value = [defaults boolForKey:k];
  };
  read("tetopath.debug.lightPositions", &state->dbg_light_positions);
  read("tetopath.debug.lightDirections", &state->dbg_light_directions);
  read("tetopath.debug.lightCones", &state->dbg_light_cones);
  read("tetopath.debug.lightRanges", &state->dbg_light_ranges);
  read("tetopath.debug.shadowCoverage", &state->dbg_shadow_coverage);
  read("tetopath.debug.overexposure", &state->dbg_overexposure);
  read("tetopath.debug.unlit", &state->dbg_unlit);
  read("tetopath.debug.linkedOut", &state->dbg_linked_out);
}

void save_lighting_debug_prefs(AppState* state) {
  if (!state) return;
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  auto write = [&](const char* key, bool value) {
    [defaults setBool:value forKey:[NSString stringWithUTF8String:key]];
  };
  write("tetopath.debug.lightPositions", state->dbg_light_positions);
  write("tetopath.debug.lightDirections", state->dbg_light_directions);
  write("tetopath.debug.lightCones", state->dbg_light_cones);
  write("tetopath.debug.lightRanges", state->dbg_light_ranges);
  write("tetopath.debug.shadowCoverage", state->dbg_shadow_coverage);
  write("tetopath.debug.overexposure", state->dbg_overexposure);
  write("tetopath.debug.unlit", state->dbg_unlit);
  write("tetopath.debug.linkedOut", state->dbg_linked_out);
}

// ── Lighting rig library ──────────────────────────────────────────────────
// Rigs are app state stored as one self-describing JSON file each under
// Application Support. The document stays the source of truth; saving a rig
// only serializes its lighting subset.
std::string lighting_rig_directory() {
  static const std::string cached = [] {
    NSArray<NSString*>* dirs =
        NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory,
                                            NSUserDomainMask, YES);
    NSString* base = dirs.count ? dirs.firstObject : NSTemporaryDirectory();
    NSString* dir = [base stringByAppendingPathComponent:@"tetopath/rigs"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    return std::string(dir.UTF8String ?: "");
  }();
  return cached;
}

std::string safe_file_stem(const std::string& name) {
  std::string out;
  for (char ch : name) {
    const bool keep = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                      (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    out.push_back(keep ? ch : '-');
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out.empty() ? "rig" : out;
}

void load_lighting_rig_library(AppState* state) {
  if (!state) return;
  state->light_rigs.clear();
  state->light_rig_files.clear();
  NSString* dir = ns(lighting_rig_directory());
  NSArray<NSString*>* files =
      [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil];
  files = [files sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
  for (NSString* file in files) {
    if (![[file pathExtension] isEqualToString:@"json"]) continue;
    NSString* path = [dir stringByAppendingPathComponent:file];
    tetopath::LightRig rig;
    std::string error;
    if (!tetopath::load_light_rig(path.UTF8String ?: "", &rig, &error))
      continue;
    state->light_rigs.push_back(std::move(rig));
    state->light_rig_files.push_back(path.UTF8String ?: "");
  }
}

std::string unique_rig_name(const AppState& state, const std::string& base) {
  const std::string stem = base.empty() ? "Lighting Rig" : base;
  auto taken = [&](const std::string& candidate) {
    for (const tetopath::LightRig& rig : state.light_rigs)
      if (rig.name == candidate) return true;
    return false;
  };
  if (!taken(stem)) return stem;
  for (int i = 2; i < 10000; ++i) {
    const std::string candidate = stem + " " + std::to_string(i);
    if (!taken(candidate)) return candidate;
  }
  return stem;
}

bool save_lighting_rig_to_library(AppState* state, const std::string& name,
                                  std::string* saved_path,
                                  std::string* err) {
  if (!state) return false;
  tetopath::LightRig rig;
  if (!tetopath::capture_light_rig(state->scene,
                                   unique_rig_name(*state, name), &rig, err))
    return false;
  std::string stem = safe_file_stem(rig.name);
  std::string path = lighting_rig_directory() + "/" + stem + ".json";
  for (int i = 2; i < 10000; ++i) {
    std::ifstream probe(path);
    if (!probe.good()) break;
    path = lighting_rig_directory() + "/" + stem + "-" + std::to_string(i) +
           ".json";
  }
  if (!tetopath::save_light_rig(rig, path, err)) return false;
  state->light_rigs.push_back(rig);
  state->light_rig_files.push_back(path);
  if (saved_path) *saved_path = path;
  return true;
}

bool export_lighting_rig(const tetopath::LightRig& rig, const std::string& path,
                         std::string* err) {
  return tetopath::save_light_rig(rig, path, err);
}

bool delete_lighting_rig(AppState* state, size_t index, std::string* err) {
  if (!state || index >= state->light_rigs.size()) return false;
  if (index < state->light_rig_files.size()) {
    NSString* path = ns(state->light_rig_files[index]);
    if (path.length) {
      NSError* error = nil;
      if (![[NSFileManager defaultManager] removeItemAtPath:path error:&error] &&
          [[NSFileManager defaultManager] fileExistsAtPath:path]) {
        if (err) *err = error.localizedDescription.UTF8String ?: "could not delete rig";
        return false;
      }
    }
    state->light_rig_files.erase(state->light_rig_files.begin() +
                                 static_cast<long>(index));
  }
  state->light_rigs.erase(state->light_rigs.begin() +
                          static_cast<long>(index));
  return true;
}

// The render view updates the navigation viewport from the last published
// image size; geometry is refreshed from the same EnginePlan the renderer uses.
void sync_navigation(AppState* state, bool force) {
  if (!state) return;
  int w = 0, h = 0;
  if (state->w > 0 && state->h > 0) {
    w = state->w;
    h = state->h;
  } else if (!tetopath::parse_resolution(effective_resolution(*state), &w, &h)) {
    w = 640;
    h = 480;
  }
  if (w <= 0 || h <= 0) {
    w = 640;
    h = 480;
  }
  state->viewport.set_viewport(w, h, double(w) / double(h));
  state->viewport.refresh(state->scene,
                          directory_with_slash(state->document_path), force);
}

void mark_navigation(AppState* state, bool final) {
  if (!state) return;
  state->nav_dirty = true;
  if (final) {
    state->nav_final = true;
    state->nav_settle_deadline = 0.0;
  }
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
}

// Wheel/key-repeat input is a stream of tiny camera changes. Preview now, but
// wait for a short idle gap before spending the full sample budget.
void mark_navigation_debounced(AppState* state) {
  if (!state) return;
  state->nav_dirty = true;
  state->nav_final = true;
  state->nav_settle_deadline = [NSDate timeIntervalSinceReferenceDate] + 0.18;
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
}

// ── modeling history ──────────────────────────────────────────────────────
// A confirmed transform (or a component re-pivot that edits the document) is
// one undo step. The modeling stack is separate from the lighting stack; the
// shell routes Edit ▸ Undo/Redo to the family that made the last edit.
// (Definitions live after the panel interfaces, where their methods are known.)

void toggle_pause(AppState* state) {
  const tetopath::SupervisorStatus st = state->supervisor->status();
  if (st.state == tetopath::SupervisorState::kPaused)
    state->supervisor->resume();
  else if (st.state == tetopath::SupervisorState::kRendering)
    state->supervisor->pause();
  else
    start_render(state, "manual");
}

// Resolution used for the next supervised generation. Empty scene resolution
// is the "source format did not declare one" case; 320x240 keeps the live view
// usable while the shell shows the warning.
std::string effective_resolution(const AppState& state) {
  if (state.resolution_override) {
    int w = 0, h = 0;
    if (tetopath::parse_resolution(state.resolution, &w, &h))
      return std::to_string(w) + "x" + std::to_string(h);
  }
  const std::string scene = tetopath::scene_resolution(state.scene);
  return scene.empty() ? "320x240" : scene;
}

bool scene_declares_resolution(const AppState& state) {
  return !tetopath::scene_resolution(state.scene).empty();
}

}  // namespace

namespace {
NSString* ns(const std::string& s) {
  return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}
// Shared dark palette. Surfaces step up in small increments instead of using
// one flat gray; the accent is reserved for state and focus, never for a
// decorative border or a large fill.
namespace Theme {
NSColor* window() { return [NSColor colorWithCalibratedWhite:0.070 alpha:1.0]; }
NSColor* surface() { return [NSColor colorWithCalibratedWhite:0.092 alpha:1.0]; }
NSColor* surfaceRaised() { return [NSColor colorWithCalibratedWhite:0.118 alpha:1.0]; }
NSColor* surfaceHover() { return [NSColor colorWithCalibratedWhite:0.150 alpha:1.0]; }
NSColor* surfaceInset() { return [NSColor colorWithCalibratedWhite:0.060 alpha:1.0]; }
NSColor* surfaceSunken() { return [NSColor colorWithCalibratedWhite:0.048 alpha:1.0]; }
NSColor* border() { return [NSColor colorWithCalibratedWhite:1.0 alpha:0.075]; }
NSColor* borderStrong() { return [NSColor colorWithCalibratedWhite:1.0 alpha:0.135]; }
NSColor* text() { return [NSColor colorWithCalibratedWhite:0.86 alpha:1.0]; }
NSColor* textSecondary() { return [NSColor colorWithCalibratedWhite:0.61 alpha:1.0]; }
NSColor* textTertiary() { return [NSColor colorWithCalibratedWhite:0.45 alpha:1.0]; }
NSColor* accent() {
  return [NSColor colorWithCalibratedRed:0.38 green:0.70 blue:0.81 alpha:1.0];
}
NSColor* accentSoft() {
  return [NSColor colorWithCalibratedRed:0.30 green:0.58 blue:0.68 alpha:1.0];
}
NSColor* success() {
  return [NSColor colorWithCalibratedRed:0.40 green:0.72 blue:0.50 alpha:1.0];
}
NSColor* warning() {
  return [NSColor colorWithCalibratedRed:0.83 green:0.64 blue:0.32 alpha:1.0];
}
NSColor* danger() {
  return [NSColor colorWithCalibratedRed:0.82 green:0.42 blue:0.38 alpha:1.0];
}
NSColor* selection() {
  return [NSColor colorWithCalibratedRed:0.30 green:0.56 blue:0.66 alpha:0.28];
}
NSFont* body() { return [NSFont systemFontOfSize:11.0]; }
NSFont* bodyMedium() {
  return [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium];
}
NSFont* bodySemibold() {
  return [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold];
}
NSFont* caption() { return [NSFont systemFontOfSize:10.0]; }
NSFont* captionMedium() {
  return [NSFont systemFontOfSize:10.0 weight:NSFontWeightMedium];
}
NSFont* section() {
  return [NSFont systemFontOfSize:9.5 weight:NSFontWeightSemibold];
}
NSFont* title() {
  return [NSFont systemFontOfSize:13.0 weight:NSFontWeightSemibold];
}
NSFont* mono() {
  return [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular];
}
}  // namespace Theme

NSColor* panel_text() { return Theme::text(); }
NSColor* panel_dim() { return Theme::textSecondary(); }

// Numeric fields accept a plain decimal; shared by commit and arrow nudging.
bool parse_field_number(NSString* text, double* out) {
  const char* raw = text.UTF8String;
  if (!raw) return false;
  char* end = nullptr;
  const double value = std::strtod(raw, &end);
  while (end && *end && std::isspace(static_cast<unsigned char>(*end))) ++end;
  if (!end || end == raw || *end != '\0') return false;
  *out = value;
  return true;
}

// Up/down is one catalog step. Shift widens it to 10x; Option narrows it to
// 0.1x for the last bit of framing/lens work. Integer knobs keep whole steps.
double fine_tune_scale() {
  NSEventModifierFlags flags = [NSApp currentEvent].modifierFlags;
  flags &= NSEventModifierFlagDeviceIndependentFlagsMask;
  if (flags & NSEventModifierFlagShift) return 10.0;
  if (flags & NSEventModifierFlagOption) return 0.1;
  return 1.0;
}

bool is_arrow_nudge(SEL selector) {
  return selector == @selector(moveUp:) || selector == @selector(moveDown:);
}

NSColor* rgb(double r, double g, double b) {
  return [NSColor colorWithCalibratedRed:r green:g blue:b alpha:1.0];
}

// Node-card palette by family (docs/design/02-node-editor.md §4).
NSColor* family_fill(const std::string& family) {
  if (family == "texture") return rgb(0.13, 0.29, 0.31);
  if (family == "material") return rgb(0.34, 0.26, 0.13);
  if (family == "shape") return rgb(0.15, 0.28, 0.20);
  if (family == "source") return rgb(0.20, 0.21, 0.24);
  return rgb(0.22, 0.24, 0.30);
}

NSColor* family_header(const std::string& family) {
  if (family == "texture") return rgb(0.10, 0.22, 0.24);
  if (family == "material") return rgb(0.27, 0.20, 0.10);
  if (family == "shape") return rgb(0.11, 0.21, 0.15);
  if (family == "source") return rgb(0.14, 0.15, 0.17);
  return rgb(0.17, 0.19, 0.24);
}

NSColor* pin_color(tetopath::PortKind kind) {
  switch (kind) {
    case tetopath::PortKind::kMaterial: return rgb(0.95, 0.72, 0.30);
    case tetopath::PortKind::kScalar: return rgb(0.93, 0.85, 0.45);
    case tetopath::PortKind::kTransform: return rgb(0.75, 0.55, 0.95);
    case tetopath::PortKind::kProjection: return rgb(0.45, 0.65, 0.95);
    case tetopath::PortKind::kDisplacement: return rgb(0.95, 0.55, 0.35);
    case tetopath::PortKind::kRoundEdges: return rgb(0.55, 0.85, 0.50);
    case tetopath::PortKind::kSource:
    case tetopath::PortKind::kInert: return rgb(0.58, 0.60, 0.66);
    case tetopath::PortKind::kTexture: break;
  }
  return rgb(0.35, 0.86, 0.86);
}

bool inert_pin(tetopath::PortKind kind) {
  return kind == tetopath::PortKind::kSource || kind == tetopath::PortKind::kInert;
}

NSString* const kGraphHint =
    @"Click an output pin, then an input pin · Option-click an input to unlink · Esc cancels";

// ── File → Import/Export plumbing ─────────────────────────────────────────
// The importers stay Python (`tools/import_lxo.py`, `tools/import_orbx.py`);
// the app does not grow a second translation implementation. The scripts are
// copied into Resources by build.sh and run in a child process so a malformed
// source cannot take the renderer down (docs/design/15 §6).

NSArray<UTType*>* library_content_types() {
  NSMutableArray<UTType*>* types = [NSMutableArray array];
  for (NSString* ext in @[ @"mtlx", @"orbx", @"json" ]) {
    UTType* type = [UTType typeWithFilenameExtension:ext];
    if (type) [types addObject:type];
  }
  return types;
}

NSArray<UTType*>* import_content_types() {
  NSMutableArray<UTType*>* types = [NSMutableArray array];
  for (NSString* ext in @[ @"lxo", @"orbx", @"mrx" ]) {
    UTType* type = [UTType typeWithFilenameExtension:ext];
    if (type) [types addObject:type];
  }
  return types;
}

// Files the scene-drop path accepts. These are exactly the extensions
// `importURL:` already owns (docs/design/32 §4); mesh-only files are refused
// instead of inventing a scene wrapper on drop.
NSArray<NSString*>* scene_drop_extensions() {
  return @[ @"mrx", @"lxo", @"orbx" ];
}

BOOL is_scene_drop_extension(NSString* extension) {
  return extension.length > 0 &&
         [scene_drop_extensions() containsObject:extension.lowercaseString];
}

NSString* script_path(NSString* stem) {
  NSString* bundled = [[NSBundle mainBundle] pathForResource:stem ofType:@"py"];
  if (bundled) return bundled;
  // Running from a plain build directory (no Resources copy yet): resolve the
  // repository's tools/ next to the .app bundle.
  NSString* repo = [[[NSBundle mainBundle].bundlePath stringByDeletingLastPathComponent]
      stringByDeletingLastPathComponent];
  NSString* fallback =
      [repo stringByAppendingPathComponent:[NSString stringWithFormat:@"tools/%@.py", stem]];
  return [[NSFileManager defaultManager] fileExistsAtPath:fallback] ? fallback : nil;
}

// Imports land under Application Support so a read-only source directory never
// blocks the menu (doc 15 open question resolved for the GUI path).
NSString* import_staging_path(NSString* source) {
  NSArray<NSString*>* dirs =
      NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
  NSString* base = dirs.count ? dirs.firstObject : NSTemporaryDirectory();
  NSString* dir = [base stringByAppendingPathComponent:@"tetopath/imports"];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  NSString* stem = [source.lastPathComponent stringByDeletingPathExtension];
  return [dir stringByAppendingPathComponent:[stem stringByAppendingPathExtension:@"mrx"]];
}

// A translated library lands beside the scene staging imports so a read-only
// .orbx directory never blocks the menu. The script writes the same JSON the
// CLI consumes; the app only loads it.
NSString* library_staging_path(NSString* source) {
  NSArray<NSString*>* dirs =
      NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
  NSString* base = dirs.count ? dirs.firstObject : NSTemporaryDirectory();
  NSString* dir = [base stringByAppendingPathComponent:@"tetopath/libraries"];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  NSString* stem = [source.lastPathComponent stringByDeletingPathExtension];
  return [dir stringByAppendingPathComponent:
                  [[stem stringByAppendingString:@".library"] stringByAppendingPathExtension:@"json"]];
}

std::string read_file_text(NSString* path) {
  NSData* data = [NSData dataWithContentsOfFile:path];
  if (!data) return {};
  return std::string(static_cast<const char*>(data.bytes), data.length);
}

// Library thumbnails (docs/design/26 §4.1). The directory is keyed by the
// catalog file bytes, so re-importing a changed library regenerates its
// previews; the PNG itself is just the display frame of a normal render.
std::uint64_t fnv1a64(const std::string& bytes) {
  std::uint64_t hash = 1469598103934665603ull;
  for (unsigned char byte : bytes) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash;
}

std::string hex64(std::uint64_t value) {
  char buffer[17];
  std::snprintf(buffer, sizeof buffer, "%016llx",
                static_cast<unsigned long long>(value));
  return std::string(buffer);
}

std::string library_thumb_directory(const std::string& library_path) {
  NSArray<NSString*>* dirs =
      NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory,
                                          NSUserDomainMask, YES);
  NSString* base = dirs.count ? dirs.firstObject : NSTemporaryDirectory();
  const std::string bytes =
      library_path.empty() ? std::string() : read_file_text(ns(library_path));
  NSString* dir = [base stringByAppendingPathComponent:
      [NSString stringWithFormat:@"tetopath/library-thumbs/%s",
                                 hex64(fnv1a64(bytes)).c_str()]];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  return dir.UTF8String ?: "";
}

std::string library_thumb_path(const std::string& directory,
                               const std::string& entry_id) {
  if (directory.empty()) return {};
  const std::string stem =
      safe_file_stem(entry_id) + "-" + hex64(fnv1a64(entry_id)).substr(0, 8);
  return directory + "/" + stem + ".png";
}

// The display frame is already in display space, so it is written as-is.
bool write_png(const std::string& path, const std::vector<unsigned char>& rgb,
               int width, int height) {
  if (width <= 0 || height <= 0 ||
      rgb.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 3)
    return false;
  NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
      initWithBitmapDataPlanes:nullptr
                    pixelsWide:width
                    pixelsHigh:height
                 bitsPerSample:8
               samplesPerPixel:3
                      hasAlpha:NO
                      isPlanar:NO
                colorSpaceName:NSCalibratedRGBColorSpace
                  bitmapFormat:0
                   bytesPerRow:width * 3
                  bitsPerPixel:24];
  if (!rep) return false;
  std::memcpy(rep.bitmapData, rgb.data(),
              static_cast<size_t>(width) * static_cast<size_t>(height) * 3);
  NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG
                                  properties:@{}];
  return png && [png writeToFile:ns(path) atomically:YES];
}

// Navigation preferences are app state, not document state. They live beside
// the import staging area so every tetopath window sees the same bindings and
// speed feel (docs/design/27 §5).
std::string navigation_preferences_path() {
  NSArray<NSString*>* dirs =
      NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
  NSString* base = dirs.count ? dirs.firstObject : NSTemporaryDirectory();
  NSString* dir = [base stringByAppendingPathComponent:@"tetopath"];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  return [dir stringByAppendingPathComponent:@"navigation.json"].UTF8String ?: "";
}

void load_navigation_preferences(AppState* state) {
  if (!state) return;
  state->navigation_path = navigation_preferences_path();
  const std::string text = read_file_text(ns(state->navigation_path));
  if (text.empty()) return;  // first launch keeps the documented defaults
  tetopath::NavigationSettings settings;
  std::string error;
  if (tetopath::parse_navigation_settings(text, &settings, &error))
    state->viewport.set_settings(settings);
}

void save_navigation_preferences(AppState* state) {
  if (!state) return;
  if (state->navigation_path.empty())
    state->navigation_path = navigation_preferences_path();
  const std::string text =
      tetopath::serialize_navigation_settings(state->viewport.settings());
  [[ns(text) dataUsingEncoding:NSUTF8StringEncoding]
      writeToFile:ns(state->navigation_path)
          options:NSDataWritingAtomic
            error:nil];
}

// Modeling preferences live beside navigation.json: snapping increments,
// focus distances, marker/pivot persistence, and the W/E/R shortcuts.
std::string modeling_preferences_path() {
  NSArray<NSString*>* dirs =
      NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
  NSString* base = dirs.count ? dirs.firstObject : NSTemporaryDirectory();
  NSString* dir = [base stringByAppendingPathComponent:@"tetopath"];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  return [dir stringByAppendingPathComponent:@"modeling.json"].UTF8String ?: "";
}

void load_modeling_preferences(AppState* state) {
  if (!state) return;
  state->modeling_path = modeling_preferences_path();
  const std::string text = read_file_text(ns(state->modeling_path));
  tetopath::ModelingSettings settings;
  if (!text.empty()) {
    std::string error;
    if (!tetopath::parse_modeling_settings(text, &settings, &error))
      settings = tetopath::ModelingSettings::defaults();
  }
  state->modeling = settings;
  state->viewport.set_selection_mode(settings.selection_mode);
}

void save_modeling_preferences(AppState* state) {
  if (!state) return;
  if (state->modeling_path.empty())
    state->modeling_path = modeling_preferences_path();
  const std::string text =
      tetopath::serialize_modeling_settings(state->modeling);
  [[ns(text) dataUsingEncoding:NSUTF8StringEncoding]
      writeToFile:ns(state->modeling_path)
          options:NSDataWritingAtomic
            error:nil];
}

// MeshRef.meshFile is resolved relative to the document directory when the
// as-given path misses. The imported .mrx and its sidecar OBJ share a
// directory under Application Support.
std::string directory_with_slash(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos) return "";
  return path.substr(0, slash + 1);
}

bool run_python(NSString* script, NSArray<NSString*>* arguments, std::string* log,
                std::string* error) {
  NSTask* task = [[NSTask alloc] init];
  task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/env"];
  NSMutableArray<NSString*>* args = [NSMutableArray arrayWithObject:@"python3"];
  [args addObject:script];
  [args addObjectsFromArray:arguments];
  task.arguments = args;

  NSPipe* out_pipe = [NSPipe pipe];
  NSPipe* err_pipe = [NSPipe pipe];
  task.standardOutput = out_pipe;
  task.standardError = err_pipe;

  NSError* launch_error = nil;
  if (![task launchAndReturnError:&launch_error]) {
    *error = launch_error.localizedDescription.UTF8String ?: "could not launch python3";
    return false;
  }
  // The importers print one summary line (plus one line per unsupported node),
  // far below the pipe buffer, so reading to EOF before waiting cannot deadlock.
  NSData* out_data = [[out_pipe fileHandleForReading] readDataToEndOfFile];
  NSData* err_data = [[err_pipe fileHandleForReading] readDataToEndOfFile];
  [task waitUntilExit];

  *log = out_data.length
             ? std::string(static_cast<const char*>(out_data.bytes), out_data.length)
             : std::string();
  *error = err_data.length
               ? std::string(static_cast<const char*>(err_data.bytes), err_data.length)
               : std::string();
  if (task.terminationStatus != 0) {
    if (error->empty()) *error = "importer exited with status " +
                                 std::to_string(task.terminationStatus);
    return false;
  }
  return true;
}

void show_alert(NSWindow* window, NSString* title, NSString* info) {
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = title ?: @"tetopath";
  alert.informativeText = info ?: @"";
  [alert addButtonWithTitle:@"OK"];
  if (window)
    [alert beginSheetModalForWindow:window completionHandler:nil];
  else
    [alert runModal];
}

bool scene_has_shapes(const tetopath::Scene& scene) {
  for (const tetopath::Item& item : scene.items)
    if (item.type == "Sphere" || item.type == "Plane" ||
        item.type == "MeshRef" || item.type == "OslSdf")
      return true;
  return false;
}

// Graph edits and library additions enter the document; the standing live
// timer is what restarts the render. Say so instead of implying a restart when
// live is off (docs/design/02 §5).
NSString* live_note(const AppState& state, NSString* message) {
  if (!state.live)
    return [message stringByAppendingString:@" · live off (press l in the render view)"];
  return message;
}

// Compact summary from the `.import.json` report, falling back to the
// importer's stdout when the report is absent (the .orbx path has none).
NSString* import_summary(NSString* report_path, const std::string& log) {
  if (report_path) {
    NSData* data = [NSData dataWithContentsOfFile:report_path];
    if (data) {
      NSDictionary* report =
          [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
      NSDictionary* summary = [report isKindOfClass:[NSDictionary class]]
                                  ? report[@"summary"]
                                  : nil;
      if ([summary isKindOfClass:[NSDictionary class]]) {
        NSString* text = [NSString
            stringWithFormat:@"%d source items · %d translated · %d native items "
                             "(%d inert placeholders) · %d links · %d warnings",
                             [summary[@"itemsTotal"] intValue],
                             [summary[@"translatedItems"] intValue],
                             [summary[@"nativeItems"] intValue],
                             [summary[@"placeholderItems"] intValue],
                             [summary[@"nativeLinks"] intValue],
                             [summary[@"warnings"] intValue]];
        // The source-tree census and catalog statuses come from the same
        // report the Shader Tree view reads (design 46 sections 6-7). Show
        // them only when the backend produced them.
        NSDictionary* source_tree = [report isKindOfClass:[NSDictionary class]]
                                        ? report[@"sourceTree"] : nil;
        if ([source_tree isKindOfClass:[NSDictionary class]]) {
          NSDictionary* status = source_tree[@"byStatus"];
          NSMutableArray<NSString*>* parts = [NSMutableArray array];
          for (NSString* name in @[ @"native", @"folded", @"inert",
                                    @"unsupported", @"unverified" ]) {
            NSNumber* count = [status isKindOfClass:[NSDictionary class]]
                                  ? status[name] : nil;
            if ([count intValue] > 0)
              [parts addObject:[NSString stringWithFormat:@"%@ %d", name,
                                                         [count intValue]]];
          }
          text = [text stringByAppendingFormat:@"\nSource tree: %d nodes (%@)",
                                               [source_tree[@"nodes"] intValue],
                                               parts.count
                                                   ? [parts componentsJoinedByString:@" · "]
                                                   : @"no mapping"];
        }
        return [text stringByAppendingFormat:@"\n\nReport: %@", report_path];
      }
    }
  }
  NSString* text = [NSString stringWithUTF8String:log.c_str()] ?: @"";
  return [text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}
}  // namespace

// A flipped document so row order runs top-down inside the scroll view.
@interface FlippedView : NSView
@end

@implementation FlippedView
- (BOOL)isFlipped { return YES; }
@end

// A flat, themeable push button. Native textured buttons carry their own
// gradient and bezel, which reads as a second visual language beside the
// custom viewport and node surfaces. This control keeps the same hit and
// keyboard behavior but draws a single charcoal surface with explicit hover,
// pressed, selected, and disabled states.
@interface FlatButton : NSButton
@property(nonatomic, strong) NSColor* fillColor;
@property(nonatomic, strong) NSColor* hoverColor;
@property(nonatomic, strong) NSColor* pressedColor;
@property(nonatomic, strong) NSColor* textColor;
@property(nonatomic, strong) NSColor* borderColor;
@property(nonatomic, assign) CGFloat cornerRadius;
@property(nonatomic, assign) BOOL selected;
@property(nonatomic, assign) BOOL drawsBorder;
@end

@implementation FlatButton {
  BOOL hover_;
  NSTrackingArea* tracking_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  self.bordered = NO;
  self.buttonType = NSButtonTypeMomentaryChange;
  self.focusRingType = NSFocusRingTypeNone;
  self.font = Theme::bodyMedium();
  self.cornerRadius = 5.0;
  self.drawsBorder = NO;
  [self setAccessibilityRole:NSAccessibilityButtonRole];
  return self;
}

- (BOOL)isOpaque { return NO; }
- (BOOL)isFlipped { return NO; }

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (tracking_) [self removeTrackingArea:tracking_];
  tracking_ = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                   NSTrackingInVisibleRect
             owner:self
          userInfo:nil];
  [self addTrackingArea:tracking_];
}

- (void)mouseEntered:(NSEvent*)event {
  (void)event;
  hover_ = YES;
  [self setNeedsDisplay:YES];
}

- (void)mouseExited:(NSEvent*)event {
  (void)event;
  hover_ = NO;
  [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  NSRect box = NSInsetRect(self.bounds, 0.5, 0.5);
  NSBezierPath* path =
      [NSBezierPath bezierPathWithRoundedRect:box
                                       xRadius:self.cornerRadius
                                       yRadius:self.cornerRadius];
  const BOOL pressed = [(NSButtonCell*)self.cell isHighlighted];
  NSColor* fill = self.fillColor ?: Theme::surfaceRaised();
  if (!self.enabled) {
    fill = Theme::surface();
  } else if (pressed) {
    fill = self.pressedColor ?: Theme::surfaceSunken();
  } else if (hover_) {
    fill = self.hoverColor ?: Theme::surfaceHover();
  }
  [fill setFill];
  [path fill];

  if (self.selected) {
    [Theme::selection() setFill];
    [path fill];
    [Theme::accent() setStroke];
    path.lineWidth = 1.0;
    [path stroke];
  } else if (self.drawsBorder) {
    [(self.borderColor ?: Theme::borderStrong()) setStroke];
    path.lineWidth = 1.0;
    [path stroke];
  }

  NSColor* color =
      self.enabled ? (self.textColor ?: Theme::text()) : Theme::textTertiary();
  NSMutableParagraphStyle* style = [[NSMutableParagraphStyle alloc] init];
  style.alignment = NSTextAlignmentCenter;
  NSDictionary* attrs = @{
    NSFontAttributeName : self.font ?: Theme::bodyMedium(),
    NSForegroundColorAttributeName : color,
    NSParagraphStyleAttributeName : style
  };
  const NSSize size = [self.title sizeWithAttributes:attrs];
  [self.title drawAtPoint:NSMakePoint(NSMidX(self.bounds) - size.width * 0.5,
                                      NSMidY(self.bounds) - size.height * 0.5)
             withAttributes:attrs];
}
@end

// Phase 5c kernel-settings form. The catalog comes from the portable
// `tetopath::kernel_knob_defs()`; the pane only renders it and writes through
// `KernelForm`. It never starts a render: the live timer sees the document
// change and restarts through the supervisor (docs/design/01-ui.md).
@interface SettingsPanel : NSScrollView <NSTextFieldDelegate>
- (void)syncFromScene;
- (void)syncResolutionControls;
- (void)revealSection:(NSString*)name;
- (void)updateCausticStatus:(const tetopath::RenderStats&)stats;
@end

@implementation SettingsPanel {
  FlippedView* document_;
  NSMutableArray* primary_;  // NSControl per knob, in catalog order
  NSMutableArray* fields_;   // NSTextField for numeric rows, NSNull otherwise
  NSButton* reset_;
  NSButton* resolution_override_;
  NSButton* caustic_toggle_;
  NSComboBox* resolution_dropdown_;
  NSTextField* resolution_note_;
  NSTextField* caustic_photons_field_;
  NSTextField* caustic_radius_field_;
  NSTextField* caustic_bounces_field_;
  NSTextField* caustic_vote_strength_field_;
  NSTextField* caustic_vote_cap_field_;
  NSTextField* caustic_status_;
  NSMutableDictionary* section_y_;
  CGFloat cursor_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  self.drawsBackground = YES;
  self.backgroundColor = Theme::surface();
  self.hasVerticalScroller = YES;
  self.autohidesScrollers = YES;
  self.borderType = NSNoBorder;
  self.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  self.scrollerStyle = NSScrollerStyleOverlay;

  document_ = [[FlippedView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
  document_.autoresizingMask = NSViewWidthSizable;
  self.documentView = document_;

  primary_ = [NSMutableArray array];
  fields_ = [NSMutableArray array];
  section_y_ = [NSMutableDictionary dictionary];
  [self buildForm];
  [self syncFromScene];
  return self;
}

- (NSTextField*)addLabel:(NSString*)text
                   frame:(NSRect)frame
                    bold:(BOOL)bold
                    size:(CGFloat)size {
  NSTextField* label = [[NSTextField alloc] initWithFrame:frame];
  label.bezeled = NO;
  label.drawsBackground = NO;
  label.editable = NO;
  label.selectable = NO;
  label.stringValue = text;
  label.font = bold ? [NSFont systemFontOfSize:size weight:NSFontWeightSemibold]
                    : [NSFont systemFontOfSize:size];
  label.textColor = bold ? Theme::text() : panel_text();
  [document_ addSubview:label];
  return label;
}

- (void)addSectionHeader:(NSString*)text left:(CGFloat)left width:(CGFloat)width {
  NSTextField* label = [self addLabel:[text uppercaseString]
                                frame:NSMakeRect(left, cursor_, width, 16.0)
                                 bold:YES
                                 size:9.5];
  label.font = Theme::section();
  label.textColor = Theme::textTertiary();
  section_y_[[text uppercaseString]] = @(cursor_);
  NSBox* line = [[NSBox alloc] initWithFrame:NSMakeRect(left, cursor_ + 17.0, width, 1.0)];
  line.boxType = NSBoxSeparator;
  [document_ addSubview:line];
}

- (void)revealSection:(NSString*)name {
  NSNumber* y = section_y_[[name uppercaseString]];
  if (!y) return;
  NSRect target = NSMakeRect(0, std::max(0.0, y.doubleValue - 8.0),
                             document_.bounds.size.width, 44.0);
  [document_ scrollRectToVisible:target];
}

- (void)addRow:(const tetopath::KnobDef&)def index:(size_t)index left:(CGFloat)left width:(CGFloat)width {
  NSString* label = ns(def.label);
  NSString* help = ns(def.help);
  const NSInteger tag = static_cast<NSInteger>(index);

  if (def.kind == tetopath::KnobKind::kBool) {
    NSButton* check = [NSButton checkboxWithTitle:label target:self action:@selector(boolChanged:)];
    check.frame = NSMakeRect(left, cursor_, width, 20.0);
    check.font = [NSFont systemFontOfSize:11.0];
    check.tag = tag;
    check.toolTip = help;
    [document_ addSubview:check];
    [primary_ addObject:check];
    [fields_ addObject:[NSNull null]];
    return;
  }

  [self addLabel:label frame:NSMakeRect(left, cursor_ + 3.0, 90.0, 17.0) bold:NO size:11.0];

  if (def.kind == tetopath::KnobKind::kEnum) {
    if (def.read_only) {
      NSTextField* value = [self addLabel:@""
                                    frame:NSMakeRect(left + 96.0, cursor_ + 3.0, width - 96.0, 17.0)
                                     bold:NO
                                     size:11.0];
      value.textColor = [NSColor colorWithCalibratedWhite:0.95 alpha:1.0];
      value.toolTip = help;
      [primary_ addObject:value];
      [fields_ addObject:[NSNull null]];
      return;
    }
    NSPopUpButton* popup =
        [[NSPopUpButton alloc] initWithFrame:NSMakeRect(left + 96.0, cursor_, width - 96.0, 24.0)
                                   pullsDown:NO];
    popup.font = [NSFont systemFontOfSize:11.0];
    popup.target = self;
    popup.action = @selector(enumChanged:);
    popup.tag = tag;
    popup.toolTip = help;
    for (const std::string& option : def.options) [popup addItemWithTitle:ns(option)];
    [document_ addSubview:popup];
    [primary_ addObject:popup];
    [fields_ addObject:[NSNull null]];
    return;
  }

  // int / float / percent: editable value field plus a stepper or slider.
  NSTextField* field =
      [[NSTextField alloc] initWithFrame:NSMakeRect(left + 96.0, cursor_, 58.0, 22.0)];
  field.font = [NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightRegular];
  field.alignment = NSTextAlignmentRight;
  field.tag = tag;
  field.target = self;
  field.action = @selector(fieldCommitted:);
  field.delegate = self;
  field.toolTip = help;
  [document_ addSubview:field];

  NSControl* control = nil;
  if (def.kind == tetopath::KnobKind::kInt) {
    NSStepper* stepper =
        [[NSStepper alloc] initWithFrame:NSMakeRect(left + 160.0, cursor_, 19.0, 22.0)];
    stepper.minValue = def.min;
    stepper.maxValue = def.max;
    stepper.increment = std::max(1.0, def.step);
    stepper.valueWraps = NO;
    stepper.target = self;
    stepper.action = @selector(stepperChanged:);
    stepper.tag = tag;
    stepper.toolTip = help;
    [document_ addSubview:stepper];
    control = stepper;
  } else {
    NSSlider* slider =
        [[NSSlider alloc] initWithFrame:NSMakeRect(left + 158.0, cursor_ + 1.0,
                                                   std::max(40.0, width - 158.0), 20.0)];
    slider.minValue = def.min;
    slider.maxValue = def.max;
    slider.doubleValue = def.min;
    slider.continuous = NO;  // one document edit (and one restart) per drag
    slider.target = self;
    slider.action = @selector(sliderChanged:);
    slider.tag = tag;
    slider.toolTip = help;
    [document_ addSubview:slider];
    control = slider;
  }
  [primary_ addObject:control];
  [fields_ addObject:field];
}

- (void)buildForm {
  const CGFloat left = 12.0;
  const CGFloat width = std::max(120.0, self.bounds.size.width - 2.0 * left);
  cursor_ = 10.0;

  [self addLabel:@"Render" frame:NSMakeRect(left, cursor_, width, 20.0) bold:YES size:13.0];
  cursor_ += 26.0;

  // Resolution is a supervisor-config control. The scene's KernelSettings
  // value wins unless this box is checked; imported LXOB/ORBX scenes usually
  // have no resolution, so the note says so and the override supplies one.
  resolution_override_ =
      [NSButton checkboxWithTitle:@"Override scene resolution"
                           target:self
                           action:@selector(resolutionOverrideToggled:)];
  resolution_override_.font = [NSFont systemFontOfSize:11.0];
  resolution_override_.frame = NSMakeRect(left, cursor_, width, 18.0);
  [document_ addSubview:resolution_override_];
  cursor_ += 22.0;

  resolution_dropdown_ =
      [[NSComboBox alloc] initWithFrame:NSMakeRect(left, cursor_, width, 26.0)];
  resolution_dropdown_.font = [NSFont monospacedDigitSystemFontOfSize:11.0
                                                             weight:NSFontWeightRegular];
  resolution_dropdown_.editable = YES;
  resolution_dropdown_.completes = NO;
  resolution_dropdown_.numberOfVisibleItems = 6;
  resolution_dropdown_.target = self;
  resolution_dropdown_.action = @selector(resolutionChanged:);
  resolution_dropdown_.toolTip = @"Pick a preset or type WxH and press Return";
  for (NSString* preset in @[@"320x240", @"640x480", @"1280x720", @"1920x1080"])
    [resolution_dropdown_ addItemWithObjectValue:preset];
  [document_ addSubview:resolution_dropdown_];
  cursor_ += 30.0;

  resolution_note_ = [self addLabel:@""
                              frame:NSMakeRect(left, cursor_, width, 14.0)
                               bold:NO
                               size:10.0];
  resolution_note_.textColor = panel_dim();
  cursor_ += 20.0;

  [self addSectionHeader:@"Caustics" left:left width:width];
  cursor_ += 22.0;
  caustic_toggle_ =
      [NSButton checkboxWithTitle:@"Caustics (photon map)"
                           target:self
                           action:@selector(causticsToggled:)];
  caustic_toggle_.font = [NSFont systemFontOfSize:11.0];
  caustic_toggle_.frame = NSMakeRect(left, cursor_, width, 20.0);
  caustic_toggle_.toolTip =
      @"OV3.5 production caustic map: traces photons from the light table "
       "through glass/Fresnel/Abbe and gathers them at Lambert receivers. "
       "Off by default; opt-in and reported with its build cost.";
  [document_ addSubview:caustic_toggle_];
  cursor_ += 26.0;

  auto add_caustic_field = [&](NSString* label, NSString* tip) {
    NSTextField* name = [self addLabel:label
                                 frame:NSMakeRect(left, cursor_, 96.0, 16.0)
                                  bold:NO
                                  size:10.0];
    name.textColor = panel_dim();
    NSTextField* field =
        [[NSTextField alloc] initWithFrame:NSMakeRect(left + 100.0, cursor_ - 2.0,
                                                      width - 100.0, 20.0)];
    field.font = [NSFont monospacedDigitSystemFontOfSize:11.0
                                                 weight:NSFontWeightRegular];
    field.target = self;
    field.action = @selector(causticFieldChanged:);
    field.toolTip = tip;
    [document_ addSubview:field];
    cursor_ += 24.0;
    return field;
  };
  caustic_photons_field_ =
      add_caustic_field(@"Photons", @"Photons per map generation (1024..8388608).");
  caustic_radius_field_ = add_caustic_field(
      @"Radius scale",
      @"Gather radius as a fraction of the scene diagonal (1e-5..0.1).");
  caustic_bounces_field_ = add_caustic_field(
      @"Max bounces", @"Photon path cap, independent of camera depth (1..32).");
  caustic_vote_strength_field_ = add_caustic_field(
      @"Vote strength",
      @"LT2: probability that a parallel (sun/directional/sky) photon beam is "
       "aimed at a voted caustic receiver (0..1; 0 = off).");
  caustic_vote_cap_field_ = add_caustic_field(
      @"Vote cap",
      @"LT2: maximum share of the photon budget that may be aimed at votes "
       "(0..1). The effect is min(strength, cap).");
  caustic_status_ = [self addLabel:@"caustics: off"
                             frame:NSMakeRect(left, cursor_, width, 14.0)
                              bold:NO
                              size:10.0];
  caustic_status_.textColor = panel_dim();
  cursor_ += 20.0;

  [self addSectionHeader:@"Kernel settings" left:left width:width];
  cursor_ += 22.0;

  NSString* section = nil;
  const std::vector<tetopath::KnobDef>& defs = tetopath::kernel_knob_defs();
  for (size_t i = 0; i < defs.size(); ++i) {
    const tetopath::KnobDef& def = defs[i];
    NSString* next = ns(def.section);
    if (!section || ![section isEqualToString:next]) {
      if (section) cursor_ += 4.0;
      section = next;
      [self addSectionHeader:section left:left width:width];
      cursor_ += 22.0;
    }
    [self addRow:def index:i left:left width:width];
    cursor_ += def.kind == tetopath::KnobKind::kBool ? 26.0 : 28.0;
  }

  reset_ = [NSButton buttonWithTitle:@"Reset defaults" target:self action:@selector(resetDefaults:)];
  reset_.bezelStyle = NSBezelStyleRounded;
  reset_.frame = NSMakeRect(left, cursor_ + 8.0, 132.0, 28.0);
  [document_ addSubview:reset_];
  cursor_ += 44.0;

  NSTextField* hint =
      [self addLabel:@"Edits enter the document; the live pass restarts the render.\n"
                      "Number fields: ↑/↓ step · ⇧ 10× · ⌥ fine"
               frame:NSMakeRect(left, cursor_, width, 30.0)
                bold:NO
                size:10.0];
  hint.textColor = panel_dim();
  hint.lineBreakMode = NSLineBreakByWordWrapping;
  hint.maximumNumberOfLines = 2;
  cursor_ += 34.0;

  document_.frame = NSMakeRect(0, 0, self.bounds.size.width, cursor_);
}

- (const tetopath::KnobDef*)defForControl:(NSControl*)control {
  const NSInteger index = control.tag;
  const std::vector<tetopath::KnobDef>& defs = tetopath::kernel_knob_defs();
  if (index < 0 || static_cast<size_t>(index) >= defs.size()) return nullptr;
  return &defs[static_cast<size_t>(index)];
}

- (void)applyEdit:(tetopath::KnobEdit)edit {
  if (edit != tetopath::KnobEdit::kOk) NSBeep();
  [self syncFromScene];
}

- (void)boolChanged:(NSButton*)sender {
  const tetopath::KnobDef* def = [self defForControl:sender];
  if (!def || !g_state) return;
  tetopath::KernelForm form(&g_state->scene);
  [self applyEdit:form.write_bool(def->channel, sender.state == NSControlStateValueOn)];
}

- (void)sliderChanged:(NSSlider*)sender {
  const tetopath::KnobDef* def = [self defForControl:sender];
  if (!def || !g_state) return;
  tetopath::KernelForm form(&g_state->scene);
  [self applyEdit:form.write_number(def->channel, sender.doubleValue)];
}

- (void)stepperChanged:(NSStepper*)sender {
  const tetopath::KnobDef* def = [self defForControl:sender];
  if (!def || !g_state) return;
  tetopath::KernelForm form(&g_state->scene);
  [self applyEdit:form.write_number(def->channel, sender.doubleValue)];
}

- (void)enumChanged:(NSPopUpButton*)sender {
  const tetopath::KnobDef* def = [self defForControl:sender];
  if (!def || !g_state) return;
  NSString* title = sender.titleOfSelectedItem;
  tetopath::KernelForm form(&g_state->scene);
  [self applyEdit:form.write_string(def->channel, title ? title.UTF8String : "")];
}

- (void)fieldCommitted:(NSTextField*)sender {
  const tetopath::KnobDef* def = [self defForControl:sender];
  if (!def || !g_state) return;
  double value = 0.0;
  if (!parse_field_number(sender.stringValue, &value)) {
    NSBeep();
    [self syncFromScene];
    return;
  }
  tetopath::KernelForm form(&g_state->scene);
  [self applyEdit:form.write_number(def->channel, value)];
}

// Arrow keys in a numeric field nudge the channel by the catalog step instead
// of moving the insertion point. Shift/option scale the step; every nudge is a
// normal document edit, so the live fingerprint handles the restart.
- (BOOL)control:(NSControl*)control
        textView:(NSTextView*)textView
doCommandBySelector:(SEL)selector {
  (void)textView;
  if (![control isKindOfClass:[NSTextField class]] || !is_arrow_nudge(selector))
    return NO;
  return [self nudgeField:(NSTextField*)control up:selector == @selector(moveUp:)];
}

- (BOOL)nudgeField:(NSTextField*)field up:(BOOL)up {
  const tetopath::KnobDef* def = [self defForControl:field];
  if (!def || !g_state || def->read_only) return NO;
  tetopath::KernelForm form(&g_state->scene);
  tetopath::Channel current;
  if (!form.read(*def, &current)) return NO;

  const bool integer = def->kind == tetopath::KnobKind::kInt;
  double value = integer ? static_cast<double>(current.i) : current.f;
  double typed = 0.0;
  if (parse_field_number(field.stringValue, &typed)) value = typed;
  if (integer) value = std::floor(value + 0.5);

  double delta = def->step > 0.0 ? def->step : 1.0;
  if (!integer) delta *= fine_tune_scale();
  value += up ? delta : -delta;
  if (integer) value = std::floor(value + 0.5);

  [self applyEdit:form.write_number(def->channel, value)];
  return YES;
}

- (void)controlTextDidEndEditing:(NSNotification*)note {
  if ([note.object isKindOfClass:[NSTextField class]])
    [self fieldCommitted:(NSTextField*)note.object];
}

- (void)resolutionOverrideToggled:(NSButton*)sender {
  if (!g_state) return;
  g_state->resolution_override = sender.state == NSControlStateValueOn;
  int w = 0, h = 0;
  if (g_state->resolution_override &&
      !tetopath::parse_resolution(g_state->resolution, &w, &h)) {
    const std::string scene = tetopath::scene_resolution(g_state->scene);
    g_state->resolution = scene.empty() ? "320x240" : scene;
  }
  start_render(g_state, std::string("resolution ") + effective_resolution(*g_state));
  [self syncResolutionControls];
}

- (void)causticsToggled:(NSButton*)sender {
  if (!g_state) return;
  g_state->caustics = sender.state == NSControlStateValueOn ? 1 : 0;
  caustic_status_.stringValue =
      g_state->caustics ? @"caustics: on (waiting for the first map…)"
                        : @"caustics: off";
  if (g_state->live)
    start_render(g_state, g_state->caustics ? "caustics" : "path tracing");
}

- (void)causticFieldChanged:(NSTextField*)sender {
  if (!g_state) return;
  NSString* text = sender.stringValue ?: @"";
  const std::string s = text.UTF8String ?: "";
  auto parse_int = [](const std::string& t, long long* out) {
    if (t.empty()) return false;
    char* end = nullptr;
    const long long v = std::strtoll(t.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    *out = v;
    return true;
  };
  auto parse_double = [](const std::string& t, double* out) {
    if (t.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(v)) return false;
    *out = v;
    return true;
  };
  long long iv = 0;
  double dv = 0.0;
  bool ok = true;
  if (sender == caustic_photons_field_) {
    ok = parse_int(s, &iv) && iv >= 1024 && iv <= 8388608;
    if (ok) g_state->caustic_photons = int(iv);
  } else if (sender == caustic_radius_field_) {
    ok = parse_double(s, &dv) && dv >= 1e-5 && dv <= 0.1;
    if (ok) g_state->caustic_radius_scale = dv;
  } else if (sender == caustic_bounces_field_) {
    ok = parse_int(s, &iv) && iv >= 1 && iv <= 32;
    if (ok) g_state->caustic_max_bounces = int(iv);
  } else if (sender == caustic_vote_strength_field_) {
    ok = parse_double(s, &dv) && dv >= 0.0 && dv <= 1.0;
    if (ok) g_state->caustic_vote_strength = dv;
  } else if (sender == caustic_vote_cap_field_) {
    ok = parse_double(s, &dv) && dv >= 0.0 && dv <= 1.0;
    if (ok) g_state->caustic_vote_cap = dv;
  }
  if (!ok) {
    NSBeep();
    [self syncFromScene];
    return;
  }
  if (g_state->live && g_state->caustics)
    start_render(g_state, "caustics");
}

- (void)resolutionChanged:(NSComboBox*)sender {
  if (!g_state) return;
  const std::string text = sender.stringValue.UTF8String ?: "";
  int w = 0, h = 0;
  if (!tetopath::parse_resolution(text, &w, &h)) {
    NSBeep();
    [self syncResolutionControls];
    resolution_note_.stringValue = @"Resolution must be WxH (1..16384 per axis)";
    resolution_note_.textColor =
        [NSColor colorWithCalibratedRed:0.95 green:0.55 blue:0.35 alpha:1.0];
    return;
  }
  g_state->resolution = std::to_string(w) + "x" + std::to_string(h);
  g_state->resolution_override = true;
  start_render(g_state, std::string("resolution ") + g_state->resolution);
  [self syncResolutionControls];
}

- (void)syncResolutionControls {
  if (!g_state) return;
  if (resolution_override_)
    resolution_override_.state =
        g_state->resolution_override ? NSControlStateValueOn : NSControlStateValueOff;
  if (resolution_dropdown_) {
    resolution_dropdown_.enabled = g_state->resolution_override;
    NSString* value = ns(effective_resolution(*g_state));
    if (!resolution_dropdown_.currentEditor &&
        ![resolution_dropdown_.stringValue isEqualToString:value])
      resolution_dropdown_.stringValue = value;
  }
  if (resolution_note_) {
    const std::string scene = tetopath::scene_resolution(g_state->scene);
    if (scene.empty()) {
      resolution_note_.stringValue =
          @"Scene: no resolution declared — enable override";
      resolution_note_.textColor =
          [NSColor colorWithCalibratedRed:0.95 green:0.65 blue:0.35 alpha:1.0];
    } else {
      resolution_note_.stringValue =
          [NSString stringWithFormat:@"Scene: %s — enable override to change", scene.c_str()];
      resolution_note_.textColor = panel_dim();
    }
  }
}

- (void)resetDefaults:(id)sender {
  (void)sender;
  if (!g_state) return;
  tetopath::KernelForm form(&g_state->scene);
  form.reset_all();
  [self syncFromScene];
}

- (void)syncFromScene {
  const std::vector<tetopath::KnobDef>& defs = tetopath::kernel_knob_defs();
  tetopath::KernelForm form(g_state ? &g_state->scene : nullptr);
  const bool bound = form.bound();
  reset_.enabled = bound;

  for (size_t i = 0; i < defs.size() && i < primary_.count; ++i) {
    const tetopath::KnobDef& def = defs[i];
    NSControl* primary = [primary_ objectAtIndex:i];
    id field_obj = [fields_ objectAtIndex:i];
    NSTextField* field =
        [field_obj isKindOfClass:[NSTextField class]] ? (NSTextField*)field_obj : nil;
    const bool linked = bound && form.linked(def.channel);
    const bool enabled = bound && !def.read_only && !linked;

    primary.enabled = def.read_only ? bound : enabled;
    if (field) field.enabled = enabled;
    NSString* tip = linked ? @"Linked from the node graph — edit the source node."
                           : ns(def.help);
    primary.toolTip = tip;
    if (field) field.toolTip = tip;

    if (!bound) {
      if (field) field.stringValue = @"—";
      continue;
    }

    tetopath::Channel value;
    if (!form.read(def, &value)) continue;
    switch (def.kind) {
      case tetopath::KnobKind::kBool:
        ((NSButton*)primary).state = value.b ? NSControlStateValueOn : NSControlStateValueOff;
        break;
      case tetopath::KnobKind::kInt:
        ((NSStepper*)primary).doubleValue = static_cast<double>(value.i);
        if (field) field.stringValue = [NSString stringWithFormat:@"%lld", value.i];
        break;
      case tetopath::KnobKind::kFloat:
      case tetopath::KnobKind::kPercent:
        ((NSSlider*)primary).doubleValue = value.f;
        if (field) field.stringValue = [NSString stringWithFormat:@"%g", value.f];
        break;
      case tetopath::KnobKind::kEnum: {
        const int option = tetopath::knob_option_index(def, value.s);
        if ([primary isKindOfClass:[NSPopUpButton class]]) {
          NSPopUpButton* popup = (NSPopUpButton*)primary;
          if (option >= 0 && option < popup.numberOfItems) [popup selectItemAtIndex:option];
        } else {
          primary.stringValue = ns(value.s);
        }
        break;
      }
    }
  }
  if (caustic_toggle_)
    caustic_toggle_.state =
        (g_state && g_state->caustics != 0) ? NSControlStateValueOn
                                            : NSControlStateValueOff;
  const int photons = g_state ? g_state->caustic_photons : 1048576;
  const double radius = g_state ? g_state->caustic_radius_scale : 0.004;
  const int bounces = g_state ? g_state->caustic_max_bounces : 8;
  const double vote_strength = g_state ? g_state->caustic_vote_strength : 0.0;
  const double vote_cap = g_state ? g_state->caustic_vote_cap : 0.25;
  if (caustic_photons_field_)
    caustic_photons_field_.stringValue =
        [NSString stringWithFormat:@"%d", photons];
  if (caustic_radius_field_)
    caustic_radius_field_.stringValue =
        [NSString stringWithFormat:@"%.5g", radius];
  if (caustic_bounces_field_)
    caustic_bounces_field_.stringValue =
        [NSString stringWithFormat:@"%d", bounces];
  if (caustic_vote_strength_field_)
    caustic_vote_strength_field_.stringValue =
        [NSString stringWithFormat:@"%.3g", vote_strength];
  if (caustic_vote_cap_field_)
    caustic_vote_cap_field_.stringValue =
        [NSString stringWithFormat:@"%.3g", vote_cap];
  if (caustic_status_ && !(g_state && g_state->caustics))
    caustic_status_.stringValue = @"caustics: off";
  [self syncResolutionControls];
}

- (void)updateCausticStatus:(const tetopath::RenderStats&)stats {
  if (!caustic_status_) return;
  if (stats.caustics == "off") {
    caustic_status_.stringValue = @"caustics: off";
    caustic_status_.textColor = panel_dim();
    return;
  }
  caustic_status_.stringValue = [NSString
      stringWithFormat:@"caustics: %s · %lld env · %lld deposited · %lld buckets · %lld votes · %.2f ms",
                       stats.caustics.c_str(),
                       stats.caustic_environment_photons,
                       stats.caustic_deposited,
                       stats.caustic_grid_buckets,
                       stats.caustic_votes_total, stats.caustic_build_ms];
  caustic_status_.textColor =
      stats.caustics == "on"
          ? panel_dim()
          : [NSColor colorWithCalibratedRed:0.95 green:0.72 blue:0.35 alpha:1.0];
}
@end

// Render-camera form (docs/design/25-render-camera.md §3.6). This is the
// Camera tab beside Kernel in the right pane: projection, framing, lens, and
// aperture knobs. Every edit is a document channel write; the live timer
// restarts the render.
@interface CameraPanel : NSView <NSTextFieldDelegate>
- (void)syncFromScene;
@end

@implementation CameraPanel {
  FlippedView* document_;
  NSScrollView* scroll_;
  NSMutableArray* rows_;        // NSArray<NSControl*> per catalog row
  NSMutableArray* field_rows_;  // NSArray<NSTextField*> per catalog row
  NSMutableArray* camera_names_;
  NSPopUpButton* camera_popup_;
  NSTextField* derived_;
  NSButton* reset_;
  CGFloat cursor_;
}

- (NSTextField*)panelLabel:(NSString*)text
                     frame:(NSRect)frame
                      bold:(BOOL)bold
                      size:(CGFloat)size {
  NSTextField* label = [[NSTextField alloc] initWithFrame:frame];
  label.bezeled = NO;
  label.drawsBackground = NO;
  label.editable = NO;
  label.selectable = NO;
  label.stringValue = text;
  label.font = bold ? [NSFont systemFontOfSize:size weight:NSFontWeightSemibold]
                    : [NSFont systemFontOfSize:size];
  label.textColor = bold ? Theme::text() : panel_text();
  [document_ addSubview:label];
  return label;
}

- (void)sectionHeader:(NSString*)text left:(CGFloat)left width:(CGFloat)width {
  NSTextField* label = [self panelLabel:[text uppercaseString]
                                  frame:NSMakeRect(left, cursor_, width, 15.0)
                                   bold:YES
                                   size:9.5];
  label.font = Theme::section();
  label.textColor = Theme::textTertiary();
  NSBox* line = [[NSBox alloc] initWithFrame:NSMakeRect(left, cursor_ + 16.0, width, 1.0)];
  line.boxType = NSBoxSeparator;
  [document_ addSubview:line];
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  self.wantsLayer = YES;
  self.layer.backgroundColor = Theme::surface().CGColor;

  scroll_ = [[NSScrollView alloc] initWithFrame:self.bounds];
  scroll_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  scroll_.drawsBackground = YES;
  scroll_.backgroundColor = Theme::surface();
  scroll_.hasVerticalScroller = YES;
  scroll_.autohidesScrollers = YES;
  scroll_.borderType = NSNoBorder;
  scroll_.scrollerStyle = NSScrollerStyleOverlay;
  scroll_.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  [self addSubview:scroll_];

  document_ = [[FlippedView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
  document_.autoresizingMask = NSViewWidthSizable;
  scroll_.documentView = document_;

  rows_ = [NSMutableArray array];
  field_rows_ = [NSMutableArray array];
  camera_names_ = [NSMutableArray array];
  [self buildForm];
  [self syncFromScene];
  return self;
}

- (void)buildForm {
  const CGFloat left = 12.0;
  const CGFloat width = std::max(220.0, self.bounds.size.width - 2.0 * left);
  cursor_ = 10.0;

  [self panelLabel:@"Camera"
             frame:NSMakeRect(left, cursor_ + 3.0, width, 17.0)
              bold:NO
              size:11.0];
  camera_popup_ = [[NSPopUpButton alloc]
      initWithFrame:NSMakeRect(left, cursor_ + 18.0, width, 24.0)
          pullsDown:NO];
  camera_popup_.font = [NSFont systemFontOfSize:11.0];
  camera_popup_.target = self;
  camera_popup_.action = @selector(cameraSelectorChanged:);
  camera_popup_.toolTip =
      @"Render camera. `First camera` preserves document order; pick a named item to make the choice explicit.";
  [document_ addSubview:camera_popup_];
  cursor_ += 48.0;

  derived_ = [self panelLabel:@""
                        frame:NSMakeRect(left, cursor_, width, 32.0)
                         bold:NO
                         size:10.0];
  derived_.textColor = panel_dim();
  derived_.lineBreakMode = NSLineBreakByWordWrapping;
  derived_.maximumNumberOfLines = 2;
  cursor_ += 36.0;

  NSString* section = nil;
  const std::vector<tetopath::CameraKnobDef>& defs = tetopath::camera_knob_defs();
  for (size_t i = 0; i < defs.size(); ++i) {
    const tetopath::CameraKnobDef& def = defs[i];
    NSString* next = ns(def.section);
    if (!section || ![section isEqualToString:next]) {
      if (section) cursor_ += 4.0;
      section = next;
      [self sectionHeader:section left:left width:width];
      cursor_ += 21.0;
    }
    [self addCameraRow:def index:i left:left width:width];
    cursor_ += def.kind == tetopath::CameraKnobKind::kVec3 ? 28.0 : 28.0;
  }

  reset_ = [NSButton buttonWithTitle:@"Reset camera"
                              target:self
                              action:@selector(resetCamera:)];
  reset_.bezelStyle = NSBezelStyleRounded;
  reset_.frame = NSMakeRect(left, cursor_ + 8.0, 116.0, 26.0);
  [document_ addSubview:reset_];
  cursor_ += 42.0;

  NSTextField* hint =
      [self panelLabel:@"Edits write Camera channels; the live pass restarts the render.\n"
                       "Number fields: ↑/↓ step · ⇧ 10× · ⌥ fine"
                  frame:NSMakeRect(left, cursor_, width, 30.0)
                   bold:NO
                   size:10.0];
  hint.textColor = panel_dim();
  hint.lineBreakMode = NSLineBreakByWordWrapping;
  hint.maximumNumberOfLines = 2;
  cursor_ += 34.0;

  document_.frame = NSMakeRect(0, 0, self.bounds.size.width, cursor_);
}

- (void)addCameraRow:(const tetopath::CameraKnobDef&)def
               index:(size_t)index
                left:(CGFloat)left
               width:(CGFloat)width {
  NSString* label = ns(def.label);
  NSString* help = ns(def.help);
  const NSInteger base_tag = static_cast<NSInteger>(index) * 4;
  NSMutableArray* controls = [NSMutableArray array];
  NSMutableArray* fields = [NSMutableArray array];

  [self panelLabel:label
             frame:NSMakeRect(left, cursor_ + 3.0, 92.0, 17.0)
              bold:NO
              size:11.0];

  if (def.kind == tetopath::CameraKnobKind::kVec3) {
    const CGFloat field_w = std::max(34.0, (width - 96.0 - 8.0) / 3.0);
    for (int c = 0; c < 3; ++c) {
      NSTextField* field = [[NSTextField alloc]
          initWithFrame:NSMakeRect(left + 96.0 + c * (field_w + 4.0),
                                   cursor_, field_w, 22.0)];
      field.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                    weight:NSFontWeightRegular];
      field.alignment = NSTextAlignmentRight;
      field.placeholderString = c == 0 ? @"X" : (c == 1 ? @"Y" : @"Z");
      field.tag = base_tag + c;
      field.target = self;
      field.action = @selector(fieldCommitted:);
      field.delegate = self;
      field.toolTip = help;
      [document_ addSubview:field];
      [controls addObject:field];
      [fields addObject:field];
    }
    [rows_ addObject:controls];
    [field_rows_ addObject:fields];
    return;
  }

  if (def.kind == tetopath::CameraKnobKind::kEnum) {
    NSPopUpButton* popup = [[NSPopUpButton alloc]
        initWithFrame:NSMakeRect(left + 96.0, cursor_, width - 96.0, 24.0)
            pullsDown:NO];
    popup.font = [NSFont systemFontOfSize:11.0];
    popup.target = self;
    popup.action = @selector(enumChanged:);
    popup.tag = base_tag;
    popup.toolTip = help;
    for (const std::string& option : def.options)
      [popup addItemWithTitle:ns(option)];
    [document_ addSubview:popup];
    [controls addObject:popup];
    [rows_ addObject:controls];
    [field_rows_ addObject:fields];
    return;
  }

  if (def.kind == tetopath::CameraKnobKind::kBool) {
    NSButton* check = [NSButton checkboxWithTitle:@""
                                           target:self
                                           action:@selector(boolChanged:)];
    check.frame = NSMakeRect(left + 96.0, cursor_, width - 96.0, 20.0);
    check.tag = base_tag;
    check.toolTip = help;
    [document_ addSubview:check];
    [controls addObject:check];
    [rows_ addObject:controls];
    [field_rows_ addObject:fields];
    return;
  }

  NSTextField* field =
      [[NSTextField alloc] initWithFrame:NSMakeRect(left + 96.0, cursor_, 58.0, 22.0)];
  field.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                weight:NSFontWeightRegular];
  field.alignment = NSTextAlignmentRight;
  field.tag = base_tag;
  field.target = self;
  field.action = @selector(fieldCommitted:);
  field.delegate = self;
  field.toolTip = help;
  [document_ addSubview:field];
  [controls addObject:field];
  [fields addObject:field];

  if (def.kind == tetopath::CameraKnobKind::kInt) {
    NSStepper* stepper =
        [[NSStepper alloc] initWithFrame:NSMakeRect(left + 160.0, cursor_, 19.0, 22.0)];
    stepper.minValue = def.min;
    stepper.maxValue = def.max;
    stepper.increment = std::max(1.0, def.step);
    stepper.valueWraps = NO;
    stepper.target = self;
    stepper.action = @selector(stepperChanged:);
    stepper.tag = base_tag;
    stepper.toolTip = help;
    [document_ addSubview:stepper];
    [controls addObject:stepper];
  } else {
    NSSlider* slider =
        [[NSSlider alloc] initWithFrame:NSMakeRect(left + 158.0, cursor_ + 1.0,
                                                   std::max(36.0, width - 158.0), 20.0)];
    slider.minValue = def.min;
    slider.maxValue = def.max;
    slider.doubleValue = def.min;
    slider.continuous = NO;
    slider.target = self;
    slider.action = @selector(sliderChanged:);
    slider.tag = base_tag;
    slider.toolTip = help;
    [document_ addSubview:slider];
    [controls addObject:slider];
  }

  [rows_ addObject:controls];
  [field_rows_ addObject:fields];
}

- (const tetopath::CameraKnobDef*)defForTag:(NSInteger)tag {
  const NSInteger index = tag / 4;
  const std::vector<tetopath::CameraKnobDef>& defs = tetopath::camera_knob_defs();
  if (index < 0 || static_cast<size_t>(index) >= defs.size()) return nullptr;
  return &defs[static_cast<size_t>(index)];
}

- (void)applyEdit:(tetopath::KnobEdit)edit {
  if (edit != tetopath::KnobEdit::kOk) NSBeep();
  [self syncFromScene];
}

- (void)cameraSelectorChanged:(NSPopUpButton*)sender {
  if (!g_state) return;
  const NSInteger index = sender.indexOfSelectedItem;
  std::string name;
  if (index > 0 && index - 1 < (NSInteger)camera_names_.count)
    name = [(NSString*)camera_names_[static_cast<NSUInteger>(index - 1)] UTF8String];
  tetopath::CameraForm form(&g_state->scene);
  [self applyEdit:form.select(name)];
}

- (void)enumChanged:(NSPopUpButton*)sender {
  const tetopath::CameraKnobDef* def = [self defForTag:sender.tag];
  if (!def || !g_state) return;
  NSString* title = sender.titleOfSelectedItem;
  tetopath::CameraForm form(&g_state->scene);
  [self applyEdit:form.write_string(def->channel, title ? title.UTF8String : "")];
}

- (void)boolChanged:(NSButton*)sender {
  const tetopath::CameraKnobDef* def = [self defForTag:sender.tag];
  if (!def || !g_state) return;
  tetopath::CameraForm form(&g_state->scene);
  [self applyEdit:form.write_bool(def->channel,
                                  sender.state == NSControlStateValueOn)];
}

- (void)sliderChanged:(NSSlider*)sender {
  const tetopath::CameraKnobDef* def = [self defForTag:sender.tag];
  if (!def || !g_state) return;
  tetopath::CameraForm form(&g_state->scene);
  [self applyEdit:form.write_number(def->channel, sender.doubleValue)];
}

- (void)stepperChanged:(NSStepper*)sender {
  const tetopath::CameraKnobDef* def = [self defForTag:sender.tag];
  if (!def || !g_state) return;
  tetopath::CameraForm form(&g_state->scene);
  [self applyEdit:form.write_number(def->channel, sender.doubleValue)];
}

- (void)fieldCommitted:(NSTextField*)sender {
  const tetopath::CameraKnobDef* def = [self defForTag:sender.tag];
  if (!def || !g_state) return;
  double value = 0.0;
  if (!parse_field_number(sender.stringValue, &value)) {
    NSBeep();
    [self syncFromScene];
    return;
  }
  const int component = int(sender.tag % 4);
  tetopath::CameraForm form(&g_state->scene);
  if (def->kind == tetopath::CameraKnobKind::kVec3) {
    tetopath::Channel current;
    if (!form.read(*def, &current)) return;
    tetopath::Vec3 v = current.v;
    if (component == 0) v.x = value;
    else if (component == 1) v.y = value;
    else v.z = value;
    [self applyEdit:form.write_vec3(def->channel, v)];
  } else {
    [self applyEdit:form.write_number(def->channel, value)];
  }
}

// Arrow keys in a numeric field nudge by the catalog step; each component of a
// vec3 row is tuned independently. Shift/option scale the step. This is a
// normal document edit, so the live fingerprint restarts the render.
- (BOOL)control:(NSControl*)control
        textView:(NSTextView*)textView
doCommandBySelector:(SEL)selector {
  (void)textView;
  if (![control isKindOfClass:[NSTextField class]] || !is_arrow_nudge(selector))
    return NO;
  return [self nudgeField:(NSTextField*)control up:selector == @selector(moveUp:)];
}

- (BOOL)nudgeField:(NSTextField*)field up:(BOOL)up {
  const tetopath::CameraKnobDef* def = [self defForTag:field.tag];
  if (!def || !g_state || def->read_only) return NO;
  tetopath::CameraForm form(&g_state->scene);
  tetopath::Channel current;
  if (!form.read(*def, &current)) return NO;

  const bool integer = def->kind == tetopath::CameraKnobKind::kInt;
  const bool vector = def->kind == tetopath::CameraKnobKind::kVec3;
  const int component = int(field.tag % 4);
  double value = integer ? static_cast<double>(current.i) : current.f;
  if (vector) value = component == 0 ? current.v.x
                      : component == 1 ? current.v.y
                                       : current.v.z;
  double typed = 0.0;
  if (parse_field_number(field.stringValue, &typed)) value = typed;
  if (integer) value = std::floor(value + 0.5);

  double delta = def->step > 0.0 ? def->step : 1.0;
  if (!integer) delta *= fine_tune_scale();
  value += up ? delta : -delta;
  if (integer) value = std::floor(value + 0.5);

  if (vector) {
    tetopath::Vec3 v = current.v;
    if (component == 0) v.x = value;
    else if (component == 1) v.y = value;
    else v.z = value;
    [self applyEdit:form.write_vec3(def->channel, v)];
  } else {
    [self applyEdit:form.write_number(def->channel, value)];
  }
  return YES;
}

- (void)controlTextDidEndEditing:(NSNotification*)note {
  if ([note.object isKindOfClass:[NSTextField class]])
    [self fieldCommitted:(NSTextField*)note.object];
}

- (void)resetCamera:(id)sender {
  (void)sender;
  if (!g_state) return;
  tetopath::CameraForm form(&g_state->scene);
  form.reset_all();
  [self syncFromScene];
}

- (void)syncFromScene {
  tetopath::CameraForm form(g_state ? &g_state->scene : nullptr);
  const bool bound = form.bound();
  reset_.enabled = bound;

  [camera_popup_ removeAllItems];
  [camera_names_ removeAllObjects];
  [camera_popup_ addItemWithTitle:@"First camera (document order)"];
  for (const tetopath::Item* item : form.cameras())
    [camera_names_ addObject:ns(item->name)];
  for (NSString* name in camera_names_)
    [camera_popup_ addItemWithTitle:name];
  camera_popup_.enabled = form.kernel() != nullptr;
  const std::string selector = form.selector();
  NSInteger selected = 0;
  if (!selector.empty()) {
    for (NSUInteger i = 0; i < camera_names_.count; ++i) {
      if ([[camera_names_ objectAtIndex:i] isEqualToString:ns(selector)]) {
        selected = static_cast<NSInteger>(i + 1);
        break;
      }
    }
  }
  [camera_popup_ selectItemAtIndex:selected];

  const std::vector<tetopath::CameraKnobDef>& defs = tetopath::camera_knob_defs();
  for (size_t i = 0; i < defs.size() && i < rows_.count; ++i) {
    const tetopath::CameraKnobDef& def = defs[i];
    NSArray* controls = [rows_ objectAtIndex:i];
    NSArray* fields = [field_rows_ objectAtIndex:i];
    const bool linked = bound && form.linked(def.channel);
    const bool enabled = bound && !def.read_only && !linked;
    for (NSControl* control in controls) control.enabled = enabled;
    NSString* tip = linked ? @"Linked from the node graph — edit the source node."
                           : ns(def.help);
    for (NSControl* control in controls) control.toolTip = tip;

    if (!bound) {
      for (NSTextField* field in fields) field.stringValue = @"—";
      continue;
    }

    tetopath::Channel value;
    if (!form.read(def, &value)) continue;
    switch (def.kind) {
      case tetopath::CameraKnobKind::kBool:
        ((NSButton*)controls[0]).state =
            value.b ? NSControlStateValueOn : NSControlStateValueOff;
        break;
      case tetopath::CameraKnobKind::kInt:
        ((NSStepper*)controls[1]).doubleValue = static_cast<double>(value.i);
        ((NSTextField*)controls[0]).stringValue =
            [NSString stringWithFormat:@"%lld", value.i];
        break;
      case tetopath::CameraKnobKind::kFloat:
      case tetopath::CameraKnobKind::kPercent:
        ((NSSlider*)controls[1]).doubleValue = value.f;
        ((NSTextField*)controls[0]).stringValue =
            [NSString stringWithFormat:@"%g", value.f];
        break;
      case tetopath::CameraKnobKind::kEnum: {
        NSPopUpButton* popup = (NSPopUpButton*)controls[0];
        for (NSInteger k = 0; k < popup.numberOfItems; ++k) {
          NSString* title = [popup itemTitleAtIndex:k];
          if ([title caseInsensitiveCompare:ns(value.s)] == NSOrderedSame) {
            [popup selectItemAtIndex:k];
            break;
          }
        }
        break;
      }
      case tetopath::CameraKnobKind::kVec3: {
        const tetopath::Vec3 v = value.v;
        ((NSTextField*)fields[0]).stringValue =
            [NSString stringWithFormat:@"%g", v.x];
        ((NSTextField*)fields[1]).stringValue =
            [NSString stringWithFormat:@"%g", v.y];
        ((NSTextField*)fields[2]).stringValue =
            [NSString stringWithFormat:@"%g", v.z];
        break;
      }
    }
  }

  double aspect = 4.0 / 3.0;
  if (g_state && g_state->w > 0 && g_state->h > 0) {
    aspect = double(g_state->w) / double(g_state->h);
  } else if (g_state) {
    int w = 0, h = 0;
    if (tetopath::parse_resolution(effective_resolution(*g_state), &w, &h) &&
        h > 0)
      aspect = double(w) / double(h);
  }
  if (bound) {
    const double fov = form.vertical_fov(aspect);
    const double aperture = form.aperture_diameter_mm();
    NSString* ap = aperture > 0.0
                       ? [NSString stringWithFormat:@"aperture %.1f mm", aperture]
                       : @"pinhole";
    derived_.stringValue = [NSString stringWithFormat:
        @"Vertical FOV %.1f° · %@ · aspect %.2f:1", fov, ap, aspect];
  } else {
    derived_.stringValue = @"No Camera item. Add one to the scene to render.";
  }
}
@end

// Imported material library (docs/design/26-material-library.md). The panel is
// a catalog view over the app's loaded `MaterialLibrary`; adding an entry runs
// the same core instancer the CLI uses and leaves the document edit to the live
// fingerprint pass. Tiles are also drag sources: dropping one on a shape in the
// 3D view links Material.output to that shape (docs/design/32 §3).
static NSPasteboardType const kLibraryEntryPasteboardType =
    @"com.tetopath.library-entry";


// Material browser grid (docs/design/26 §4.1). One tile per catalog entry:
// the rendered material ball with the name underneath. Clicking applies the
// entry to the shapes selected in the 3D view; dragging still drops it on one
// shape. The grid is used by the transient Materials popover.
@interface LibraryTile : NSView <NSDraggingSource>
@property(nonatomic, copy) NSString* entryId;
@property(nonatomic, copy) void (^applyHandler)(NSString* entry_id);
@property(nonatomic, copy) void (^addHandler)(NSString* entry_id);
- (instancetype)initWithFrame:(NSRect)frame
                         name:(NSString*)name
                       inScene:(BOOL)inScene;
- (void)setThumbnailImage:(NSImage*)image;
@end

@implementation LibraryTile {
  NSImageView* image_;
  NSTextField* name_;
  NSPoint drag_down_;
  BOOL in_scene_;
  BOOL dragging_;
}

- (instancetype)initWithFrame:(NSRect)frame
                         name:(NSString*)name
                       inScene:(BOOL)inScene {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  in_scene_ = inScene;

  const CGFloat image_height = frame.size.height - 28.0;
  image_ = [[NSImageView alloc]
      initWithFrame:NSMakeRect(4.0, 26.0, frame.size.width - 8.0,
                               std::max(8.0, image_height))];
  image_.imageScaling = NSImageScaleProportionallyUpOrDown;
  image_.imageAlignment = NSImageAlignCenter;
  image_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  [self addSubview:image_];

  name_ = [[NSTextField alloc]
      initWithFrame:NSMakeRect(2.0, 2.0, frame.size.width - 4.0, 22.0)];
  name_.bezeled = NO;
  name_.drawsBackground = NO;
  name_.editable = NO;
  name_.selectable = NO;
  name_.stringValue = name;
  name_.alignment = NSTextAlignmentCenter;
  name_.font = [NSFont systemFontOfSize:10.0];
  name_.textColor = [NSColor colorWithCalibratedWhite:0.86 alpha:1.0];
  name_.lineBreakMode = NSLineBreakByTruncatingTail;
  name_.maximumNumberOfLines = 2;
  name_.autoresizingMask = NSViewWidthSizable;
  [self addSubview:name_];
  return self;
}

- (void)setThumbnailImage:(NSImage*)image {
  image_.image = image;
  [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  NSRect box = NSInsetRect(self.bounds, 1.0, 1.0);
  [[NSColor colorWithCalibratedWhite:0.19 alpha:1.0] setFill];
  [[NSBezierPath bezierPathWithRoundedRect:box xRadius:5.0 yRadius:5.0] fill];

  if (!image_.image) {
    // Neutral placeholder until the Metal thumbnail lands; it is deliberately
    // not a fake shading preview.
    NSRect ball = NSInsetRect(image_.frame, 8.0, 8.0);
    [[NSColor colorWithCalibratedWhite:0.30 alpha:0.7] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:ball] fill];
  }
  if (in_scene_) {
    [[NSColor colorWithCalibratedRed:0.35 green:0.72 blue:0.42 alpha:1.0] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:
        NSMakeRect(self.bounds.size.width - 14.0, 7.0, 6.0, 6.0)] fill];
  }
}

- (void)mouseDown:(NSEvent*)event {
  drag_down_ = [self convertPoint:event.locationInWindow fromView:nil];
  dragging_ = NO;
}

- (void)mouseDragged:(NSEvent*)event {
  if (self.entryId.length == 0) return;
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  if (!dragging_ && std::hypot(p.x - drag_down_.x, p.y - drag_down_.y) < 4.0)
    return;
  dragging_ = YES;

  NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
  [item setString:self.entryId forType:kLibraryEntryPasteboardType];
  NSDraggingItem* dragging = [[NSDraggingItem alloc] initWithPasteboardWriter:item];
  NSImage* contents = image_.image;
  if (!contents) {
    NSString* label = name_.stringValue ?: self.entryId;
    contents = [NSImage imageWithSize:NSMakeSize(120.0, 22.0)
                              flipped:NO
                       drawingHandler:^BOOL(NSRect rect) {
      [[NSColor colorWithCalibratedWhite:0.16 alpha:0.96] setFill];
      [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(rect, 1.0, 1.0)
                                       xRadius:4.0
                                       yRadius:4.0] fill];
      NSDictionary* attrs = @{
        NSFontAttributeName : [NSFont systemFontOfSize:11.0],
        NSForegroundColorAttributeName : [NSColor whiteColor]
      };
      [label drawInRect:NSInsetRect(rect, 8.0, 4.0) withAttributes:attrs];
      return YES;
    }];
  }
  [dragging setDraggingFrame:NSMakeRect(NSMidX(image_.frame) - 40.0,
                                        NSMidY(image_.frame) - 40.0, 80.0, 80.0)
                    contents:contents];
  [self beginDraggingSessionWithItems:@[ dragging ] event:event source:self];
}

- (void)mouseUp:(NSEvent*)event {
  if (dragging_) {
    dragging_ = NO;
    return;
  }
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  if (std::hypot(p.x - drag_down_.x, p.y - drag_down_.y) > 4.0) return;
  if (self.applyHandler) self.applyHandler(self.entryId);
}

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
  (void)session;
  (void)context;
  return NSDragOperationCopy;
}

- (BOOL)ignoreModifierKeysForDraggingSession:(NSDraggingSession*)session {
  (void)session;
  return YES;
}

- (NSMenu*)menu {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
  NSMenuItem* apply =
      [[NSMenuItem alloc] initWithTitle:@"Apply to selection"
                                 action:@selector(applyClicked:)
                          keyEquivalent:@""];
  apply.target = self;
  [menu addItem:apply];
  NSMenuItem* add =
      [[NSMenuItem alloc] initWithTitle:@"Add to document"
                                 action:@selector(addClicked:)
                          keyEquivalent:@""];
  add.target = self;
  [menu addItem:add];
  return menu;
}

- (void)applyClicked:(id)sender {
  (void)sender;
  if (self.applyHandler) self.applyHandler(self.entryId);
}

- (void)addClicked:(id)sender {
  (void)sender;
  if (self.addHandler) self.addHandler(self.entryId);
}

@end

@interface LibraryGridView : FlippedView
@property(nonatomic, copy) void (^applyHandler)(NSString* entry_id);
@property(nonatomic, copy) void (^addHandler)(NSString* entry_id);
- (void)reload;
- (void)setThumbnailPath:(NSString*)path forEntry:(NSString*)entry_id;
@end

@implementation LibraryGridView {
  NSMutableDictionary<NSString*, LibraryTile*>* tiles_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  tiles_ = [NSMutableDictionary dictionary];
  self.autoresizingMask = NSViewWidthSizable;
  return self;
}

- (void)reload {
  for (NSView* view in [self.subviews copy]) [view removeFromSuperview];
  [tiles_ removeAllObjects];
  if (!g_state) return;

  const CGFloat pad = 10.0;
  const CGFloat gap = 8.0;
  const CGFloat width = std::max(120.0, self.bounds.size.width - 2.0 * pad);
  const int columns = width >= 400.0 ? 4 : (width >= 290.0 ? 3 : 2);
  const CGFloat tile_width =
      std::floor((width - gap * (columns - 1)) / columns);
  const CGFloat image_height = tile_width - 6.0;
  const CGFloat tile_height = image_height + 32.0;

  CGFloat x = pad;
  CGFloat y = pad;
  int column = 0;
  for (const tetopath::LibraryEntry& entry : g_state->library.entries) {
    const bool in_scene =
        tetopath::library_entry_present(g_state->scene, entry.id);
    LibraryTile* tile = [[LibraryTile alloc]
        initWithFrame:NSMakeRect(x, y, tile_width, tile_height)
                 name:ns(entry.name)
              inScene:in_scene];
    tile.entryId = ns(entry.id);
    tile.applyHandler = self.applyHandler;
    tile.addHandler = self.addHandler;

    std::string help;
    if (!entry.unsupported.empty())
      help = entry.unsupported.front().reason;
    else if (!entry.unresolved_assets.empty())
      help = entry.unresolved_assets.front().reason;
    else if (!entry.approximations.empty())
      help = entry.approximations.front().reason;
    if (!help.empty()) tile.toolTip = ns(help);

    const std::string path =
        !entry.icon.empty()
            ? entry.icon
            : library_thumb_path(g_state->library_thumb_dir, entry.id);
    if (!path.empty()) {
      NSImage* image = [[NSImage alloc] initWithContentsOfFile:ns(path)];
      if (image) [tile setThumbnailImage:image];
    }
    [self addSubview:tile];
    tiles_[tile.entryId] = tile;

    ++column;
    if (column == columns) {
      column = 0;
      x = pad;
      y += tile_height + gap;
    } else {
      x += tile_width + gap;
    }
  }

  const size_t count = g_state->library.entries.size();
  const size_t rows = count == 0 ? 0 : (count + columns - 1) / columns;
  const CGFloat height =
      rows == 0 ? 0.0 : pad * 2.0 + rows * tile_height + (rows - 1) * gap;
  self.frame = NSMakeRect(self.frame.origin.x, self.frame.origin.y,
                          self.frame.size.width, height);
}

- (void)setThumbnailPath:(NSString*)path forEntry:(NSString*)entry_id {
  LibraryTile* tile = tiles_[entry_id];
  if (!tile || !path) return;
  NSImage* image = [[NSImage alloc] initWithContentsOfFile:path];
  if (image) [tile setThumbnailImage:image];
}

@end

// The library sidebar is a compact browser rather than a second settings
// form: a fixed header owns search, filters, and the import/add-missing
// actions, while only the material list scrolls. Rows expose one contextual
// Add/Assign action and encode report state as a subtle status dot plus a
// tooltip, so repeated status buttons never crowd the list.
enum LibraryState {
  kLibraryStateReady = 0,
  kLibraryStateApprox,
  kLibraryStateMissing,
  kLibraryStateUnsupported,
};

std::string library_entry_model(const tetopath::LibraryEntry& entry) {
  if (const tetopath::Item* root = entry.root_item()) {
    if (const tetopath::Channel* model = root->find("model"))
      if (model->type == tetopath::Channel::kString && !model->s.empty())
        return model->s;
  }
  return entry.source_root_type.empty() ? std::string("Material")
                                        : entry.source_root_type;
}

std::string library_entry_type(const tetopath::LibraryEntry& entry) {
  if (!entry.source_root_type.empty()) return entry.source_root_type;
  if (const tetopath::Item* root = entry.root_item()) return root->type;
  return "Material";
}

std::string library_entry_source_name(const tetopath::LibraryEntry& entry) {
  const std::string path =
      entry.source_file.empty() ? std::string("Untitled library")
                                : entry.source_file;
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

LibraryState library_entry_state(const tetopath::LibraryEntry& entry) {
  if (!entry.unsupported.empty()) return kLibraryStateUnsupported;
  if (!entry.unresolved_assets.empty()) return kLibraryStateMissing;
  if (!entry.approximations.empty()) return kLibraryStateApprox;
  return kLibraryStateReady;
}

NSColor* library_state_color(LibraryState state, BOOL present) {
  switch (state) {
    case kLibraryStateUnsupported: return Theme::danger();
    case kLibraryStateMissing: return Theme::warning();
    case kLibraryStateApprox: return Theme::accent();
    case kLibraryStateReady:
      return present ? Theme::success() : Theme::textTertiary();
  }
  return Theme::textTertiary();
}

NSString* library_state_label(LibraryState state, BOOL present) {
  switch (state) {
    case kLibraryStateUnsupported: return @"Unsupported";
    case kLibraryStateMissing: return @"Missing asset";
    case kLibraryStateApprox: return @"Approximation";
    case kLibraryStateReady:
      return present ? @"In scene" : @"Ready to add";
  }
  return @"";
}

NSString* library_entry_help(const tetopath::LibraryEntry& entry,
                             BOOL present) {
  NSMutableArray<NSString*>* lines = [NSMutableArray array];
  if (present) [lines addObject:@"Already in this document · Assign relinks the selected shape"];
  else [lines addObject:@"Not in this document · Add appends the graph fragment"];
  if (!entry.unsupported.empty())
    [lines addObject:[NSString stringWithFormat:@"Unsupported: %@",
                                                ns(entry.unsupported.front().reason)]];
  if (!entry.unresolved_assets.empty()) {
    const tetopath::LibraryNote& note = entry.unresolved_assets.front();
    NSString* asset = note.name.empty() ? ns(note.reason)
                                        : [NSString stringWithFormat:@"%@ — %@",
                                                                     ns(note.name),
                                                                     ns(note.reason)];
    [lines addObject:[NSString stringWithFormat:@"Missing asset: %@", asset]];
  }
  if (!entry.approximations.empty())
    [lines addObject:[NSString stringWithFormat:@"Approximation: %@",
                                                ns(entry.approximations.front().reason)]];
  return [lines componentsJoinedByString:@"\n"];
}

@class LibraryPanel;

@interface LibraryRowView : NSView <NSDraggingSource>
@property(nonatomic, copy) NSString* entryId;
@property(nonatomic, copy) NSString* finderName;
@property(nonatomic, copy) void (^applyHandler)(NSString* entry_id);
@property(nonatomic, copy) void (^addHandler)(NSString* entry_id);
- (void)configureName:(NSString*)name
                  meta:(NSString*)meta
                 state:(LibraryState)state
               present:(BOOL)present
                  help:(NSString*)help
              showPreview:(BOOL)showPreview;
- (void)setThumbnailImage:(NSImage*)image;
@end

@implementation LibraryRowView {
  NSString* name_;
  NSString* meta_;
  NSString* help_;
  LibraryState state_;
  BOOL present_;
  BOOL show_preview_;
  BOOL hover_;
  BOOL dragging_;
  NSPoint drag_down_;
  NSImage* thumb_;
  FlatButton* action_;
  NSTrackingArea* tracking_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  action_ = [[FlatButton alloc] initWithFrame:NSZeroRect];
  action_.font = [NSFont systemFontOfSize:9.5 weight:NSFontWeightSemibold];
  action_.textColor = Theme::text();
  action_.fillColor = Theme::surfaceRaised();
  action_.hoverColor = Theme::surfaceHover();
  action_.pressedColor = Theme::surfaceSunken();
  action_.borderColor = Theme::borderStrong();
  action_.drawsBorder = YES;
  action_.cornerRadius = 4.0;
  action_.target = self;
  action_.action = @selector(actionClicked:);
  [self addSubview:action_];
  return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }

- (void)configureName:(NSString*)name
                  meta:(NSString*)meta
                 state:(LibraryState)state
               present:(BOOL)present
                  help:(NSString*)help
            showPreview:(BOOL)showPreview {
  name_ = [name copy];
  meta_ = [meta copy];
  help_ = [help copy];
  state_ = state;
  present_ = present;
  show_preview_ = showPreview;
  self.toolTip = help_;
  action_.title = present ? @"Assign" : @"Add";
  action_.toolTip = present
      ? @"Relink this catalog material to the one selected shape"
      : @"Append this material to the document";
  [self setNeedsDisplay:YES];
}

- (void)setThumbnailImage:(NSImage*)image {
  thumb_ = image;
  [self setNeedsDisplay:YES];
}

- (void)layout {
  [super layout];
  const CGFloat button_w = present_ ? 54.0 : 44.0;
  action_.frame = NSMakeRect(self.bounds.size.width - button_w - 7.0,
                             std::floor((self.bounds.size.height - 20.0) * 0.5),
                             button_w, 20.0);
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (tracking_) [self removeTrackingArea:tracking_];
  tracking_ = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                   NSTrackingInVisibleRect
             owner:self
          userInfo:nil];
  [self addTrackingArea:tracking_];
}

- (void)mouseEntered:(NSEvent*)event {
  (void)event;
  hover_ = YES;
  [self setNeedsDisplay:YES];
}

- (void)mouseExited:(NSEvent*)event {
  (void)event;
  hover_ = NO;
  [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  const NSRect box = NSInsetRect(self.bounds, 4.0, 1.0);
  if (hover_) {
    [Theme::surfaceHover() setFill];
    [[NSBezierPath bezierPathWithRoundedRect:box xRadius:5.0 yRadius:5.0] fill];
  } else if (present_) {
    [Theme::surfaceRaised() setFill];
    [[NSBezierPath bezierPathWithRoundedRect:box xRadius:5.0 yRadius:5.0] fill];
  }

  const CGFloat left = 8.0;
  CGFloat text_left = left;
  if (show_preview_) {
    const NSRect image_box = NSMakeRect(left, std::floor((self.bounds.size.height - 28.0) * 0.5),
                                        28.0, 28.0);
    [[NSColor colorWithCalibratedWhite:1.0 alpha:0.045] setFill];
    [[NSBezierPath bezierPathWithRoundedRect:image_box xRadius:4.0 yRadius:4.0] fill];
    if (thumb_) {
      [thumb_ drawInRect:NSInsetRect(image_box, 1.0, 1.0)
                fromRect:NSZeroRect
               operation:NSCompositingOperationSourceOver
                fraction:1.0
          respectFlipped:YES
                   hints:nil];
    } else {
      [[NSColor colorWithCalibratedWhite:1.0 alpha:0.10] setFill];
      [[NSBezierPath bezierPathWithOvalInRect:NSInsetRect(image_box, 8.0, 8.0)] fill];
    }
    text_left = left + 36.0;
  }

  const CGFloat button_left =
      action_.frame.origin.x > 0 ? action_.frame.origin.x
                                 : self.bounds.size.width - 54.0;
  const CGFloat dot_x = button_left - 12.0;
  const CGFloat text_right = dot_x - 6.0;
  const CGFloat text_width = std::max(20.0, text_right - text_left);

  NSDictionary* name_attrs = @{
    NSFontAttributeName : Theme::bodySemibold(),
    NSForegroundColorAttributeName : Theme::text()
  };
  NSDictionary* meta_attrs = @{
    NSFontAttributeName : Theme::caption(),
    NSForegroundColorAttributeName : Theme::textSecondary()
  };
  [name_ drawInRect:NSMakeRect(text_left, 5.0, text_width, 15.0)
     withAttributes:name_attrs];
  [meta_ drawInRect:NSMakeRect(text_left, 21.0, text_width, 13.0)
     withAttributes:meta_attrs];

  const NSRect dot = NSMakeRect(dot_x, NSMidY(self.bounds) - 3.0, 6.0, 6.0);
  [library_state_color(state_, present_) setFill];
  [[NSBezierPath bezierPathWithOvalInRect:dot] fill];
}

- (void)mouseDown:(NSEvent*)event {
  drag_down_ = [self convertPoint:event.locationInWindow fromView:nil];
  dragging_ = NO;
}

- (void)mouseDragged:(NSEvent*)event {
  if (self.entryId.length == 0) return;
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  if (!dragging_ && std::hypot(p.x - drag_down_.x, p.y - drag_down_.y) < 4.0)
    return;
  dragging_ = YES;

  NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
  [item setString:self.entryId forType:kLibraryEntryPasteboardType];
  NSDraggingItem* dragging = [[NSDraggingItem alloc] initWithPasteboardWriter:item];
  NSImage* contents = thumb_;
  if (!contents) {
    NSString* label = name_ ?: self.entryId;
    contents = [NSImage imageWithSize:NSMakeSize(160.0, 24.0)
                              flipped:NO
                       drawingHandler:^BOOL(NSRect rect) {
      [[NSColor colorWithCalibratedWhite:0.14 alpha:0.97] setFill];
      [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(rect, 1.0, 1.0)
                                       xRadius:4.0
                                       yRadius:4.0] fill];
      NSDictionary* attrs = @{
        NSFontAttributeName : Theme::bodyMedium(),
        NSForegroundColorAttributeName : Theme::text()
      };
      [label drawInRect:NSInsetRect(rect, 8.0, 4.0) withAttributes:attrs];
      return YES;
    }];
  }
  [dragging setDraggingFrame:NSMakeRect(NSMidX(self.bounds) - 40.0,
                                        NSMidY(self.bounds) - 20.0, 160.0, 40.0)
                    contents:contents];
  [self beginDraggingSessionWithItems:@[ dragging ] event:event source:self];
}

- (void)mouseUp:(NSEvent*)event {
  if (dragging_) {
    dragging_ = NO;
    return;
  }
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  if (std::hypot(p.x - drag_down_.x, p.y - drag_down_.y) > 4.0) return;
  if (self.applyHandler) self.applyHandler(self.entryId);
}

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
  (void)session;
  (void)context;
  return NSDragOperationCopy;
}

- (BOOL)ignoreModifierKeysForDraggingSession:(NSDraggingSession*)session {
  (void)session;
  return YES;
}

- (void)actionClicked:(id)sender {
  (void)sender;
  if (self.addHandler) self.addHandler(self.entryId);
}

- (NSMenu*)menu {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
  NSMenuItem* apply =
      [[NSMenuItem alloc] initWithTitle:@"Apply to selection"
                                 action:@selector(menuApply:)
                          keyEquivalent:@""];
  apply.target = self;
  [menu addItem:apply];
  NSMenuItem* add =
      [[NSMenuItem alloc] initWithTitle:present_ ? @"Assign to selected shape"
                                                  : @"Add to document"
                                 action:@selector(menuAdd:)
                          keyEquivalent:@""];
  add.target = self;
  [menu addItem:add];
  return menu;
}

- (void)menuApply:(id)sender {
  (void)sender;
  if (self.applyHandler) self.applyHandler(self.entryId);
}

- (void)menuAdd:(id)sender {
  (void)sender;
  if (self.addHandler) self.addHandler(self.entryId);
}

@end

@interface LibraryGroupHeaderView : NSView
@property(nonatomic, copy) void (^toggleHandler)(void);
@property(nonatomic, assign) BOOL collapsed;
- (void)configureTitle:(NSString*)title count:(NSUInteger)count;
@end

@implementation LibraryGroupHeaderView {
  NSString* title_;
  NSUInteger count_;
  BOOL hover_;
  NSTrackingArea* tracking_;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }

- (void)configureTitle:(NSString*)title count:(NSUInteger)count {
  title_ = [title copy];
  count_ = count;
  [self setNeedsDisplay:YES];
}

- (void)setCollapsed:(BOOL)collapsed {
  _collapsed = collapsed;
  [self setNeedsDisplay:YES];
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (tracking_) [self removeTrackingArea:tracking_];
  tracking_ = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                   NSTrackingInVisibleRect
             owner:self
          userInfo:nil];
  [self addTrackingArea:tracking_];
}

- (void)mouseEntered:(NSEvent*)event {
  (void)event;
  hover_ = YES;
  [self setNeedsDisplay:YES];
}

- (void)mouseExited:(NSEvent*)event {
  (void)event;
  hover_ = NO;
  [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent*)event {
  (void)event;
  if (self.toggleHandler) self.toggleHandler();
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  if (hover_) {
    [Theme::surfaceRaised() setFill];
    NSRectFill(NSInsetRect(self.bounds, 4.0, 1.0));
  }

  const CGFloat mid = NSMidY(self.bounds);
  NSBezierPath* arrow = [NSBezierPath bezierPath];
  if (self.collapsed) {
    [arrow moveToPoint:NSMakePoint(7.0, mid - 3.0)];
    [arrow lineToPoint:NSMakePoint(12.0, mid)];
    [arrow lineToPoint:NSMakePoint(7.0, mid + 3.0)];
  } else {
    [arrow moveToPoint:NSMakePoint(6.0, mid - 1.0)];
    [arrow lineToPoint:NSMakePoint(13.0, mid - 1.0)];
    [arrow lineToPoint:NSMakePoint(9.5, mid + 3.0)];
  }
  [arrow closePath];
  [Theme::textTertiary() setFill];
  [arrow fill];

  NSDictionary* title_attrs = @{
    NSFontAttributeName : Theme::section(),
    NSForegroundColorAttributeName : Theme::textSecondary()
  };
  NSDictionary* count_attrs = @{
    NSFontAttributeName : Theme::caption(),
    NSForegroundColorAttributeName : Theme::textTertiary()
  };
  [title_ drawAtPoint:NSMakePoint(19.0, mid - 7.0) withAttributes:title_attrs];
  NSString* count = [NSString stringWithFormat:@"%lu", (unsigned long)count_];
  const NSSize count_size = [count sizeWithAttributes:count_attrs];
  [count drawAtPoint:NSMakePoint(self.bounds.size.width - 10.0 - count_size.width,
                                 mid - 6.0)
       withAttributes:count_attrs];

  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.06] setFill];
  NSRectFill(NSMakeRect(8.0, self.bounds.size.height - 1.0,
                        self.bounds.size.width - 16.0, 1.0));
}
@end

@interface LibraryPanel : NSView <NSSearchFieldDelegate>
@property(nonatomic, copy) void (^importHandler)(void);
@property(nonatomic, copy) void (^applyHandler)(NSString* entry_id);
@property(nonatomic, copy) void (^addHandler)(NSString* entry_id);
@property(nonatomic, copy) void (^addAllHandler)(void);
- (void)reloadFromLibrary;
- (void)setThumbnailPath:(NSString*)path forEntry:(NSString*)entry_id;
@end

@implementation LibraryPanel {
  NSTextField* title_;
  NSTextField* count_;
  FlatButton* import_;
  FlatButton* add_missing_;
  NSSearchField* search_;
  NSPopUpButton* category_;
  NSPopUpButton* sort_;
  NSPopUpButton* group_;
  FlatButton* previews_;
  NSTextField* summary_;
  NSScrollView* scroll_;
  FlippedView* document_;
  NSMutableSet<NSString*>* collapsed_;
  NSMutableDictionary<NSString*, LibraryRowView*>* rows_;
  BOOL rebuilding_;
}

- (BOOL)isFlipped { return YES; }

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  self.autoresizesSubviews = YES;
  self.wantsLayer = YES;
  self.layer.backgroundColor = Theme::surface().CGColor;
  self.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];

  collapsed_ = [NSMutableSet set];
  rows_ = [NSMutableDictionary dictionary];

  title_ = [self labelWithText:@"Materials" font:Theme::title() color:Theme::text()];
  count_ = [self labelWithText:@"" font:Theme::captionMedium() color:Theme::textTertiary()];
  count_.alignment = NSTextAlignmentRight;
  [self addSubview:title_];
  [self addSubview:count_];

  import_ = [[FlatButton alloc] initWithFrame:NSZeroRect];
  import_.title = @"Import Library…";
  import_.font = Theme::bodySemibold();
  import_.textColor = [NSColor whiteColor];
  import_.fillColor = Theme::accentSoft();
  import_.hoverColor = Theme::accent();
  import_.pressedColor = [NSColor colorWithCalibratedRed:0.24 green:0.48 blue:0.56 alpha:1.0];
  import_.cornerRadius = 5.0;
  import_.target = self;
  import_.action = @selector(importClicked:);
  import_.toolTip = @"Translate an Spectral .orbx shader library, or open a "
                    "tetopath library .json";
  [self addSubview:import_];

  add_missing_ = [[FlatButton alloc] initWithFrame:NSZeroRect];
  add_missing_.title = @"Add Missing";
  add_missing_.font = Theme::bodyMedium();
  add_missing_.textColor = Theme::text();
  add_missing_.fillColor = Theme::surfaceRaised();
  add_missing_.hoverColor = Theme::surfaceHover();
  add_missing_.pressedColor = Theme::surfaceSunken();
  add_missing_.borderColor = Theme::borderStrong();
  add_missing_.drawsBorder = YES;
  add_missing_.cornerRadius = 5.0;
  add_missing_.target = self;
  add_missing_.action = @selector(addAllClicked:);
  add_missing_.toolTip = @"Append every catalog material that is not in the document yet";
  [self addSubview:add_missing_];

  search_ = [[NSSearchField alloc] initWithFrame:NSZeroRect];
  search_.font = Theme::body();
  search_.placeholderString = @"Search materials";
  search_.delegate = self;
  search_.sendsSearchStringImmediately = YES;
  search_.sendsWholeSearchString = NO;
  search_.toolTip = @"Filter by name, model, type, or source package";
  [self addSubview:search_];

  category_ = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  sort_ = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  group_ = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  for (NSPopUpButton* popup in @[ category_, sort_, group_ ]) {
    popup.font = [NSFont systemFontOfSize:10.0 weight:NSFontWeightMedium];
    popup.controlSize = NSControlSizeSmall;
    popup.bezelStyle = NSBezelStyleRounded;
    [self addSubview:popup];
  }
  category_.toolTip = @"Filter by material model, document state, or report warnings";
  sort_.toolTip = @"Sort the visible materials";
  group_.toolTip = @"Group the visible materials by model or source package";
  [category_ addItemsWithTitles:@[ @"All", @"Metal", @"Specular", @"Diffuse",
                                   @"Other", @"In Scene", @"Attention" ]];
  [sort_ addItemsWithTitles:@[ @"A–Z", @"Z–A", @"Type", @"Status", @"Source" ]];
  [group_ addItemsWithTitles:@[ @"Category", @"Source", @"None" ]];
  category_.target = self;
  category_.action = @selector(filterChanged:);
  sort_.target = self;
  sort_.action = @selector(filterChanged:);
  group_.target = self;
  group_.action = @selector(filterChanged:);

  previews_ = [[FlatButton alloc] initWithFrame:NSZeroRect];
  previews_.title = @"Previews";
  previews_.font = [NSFont systemFontOfSize:9.5 weight:NSFontWeightMedium];
  previews_.textColor = Theme::textSecondary();
  previews_.fillColor = [NSColor clearColor];
  previews_.hoverColor = Theme::surfaceRaised();
  previews_.pressedColor = Theme::surfaceSunken();
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  const BOOL show_previews =
      [defaults objectForKey:@"tetopath.library.previews"]
          ? [defaults boolForKey:@"tetopath.library.previews"]
          : YES;
  previews_.selected = show_previews;
  previews_.textColor = show_previews ? Theme::accent() : Theme::textSecondary();
  previews_.target = self;
  previews_.action = @selector(previewsClicked:);
  previews_.toolTip = @"Show rendered material previews when available";
  [self addSubview:previews_];

  summary_ = [self labelWithText:@"" font:Theme::caption() color:Theme::textSecondary()];
  summary_.lineBreakMode = NSLineBreakByTruncatingTail;
  [self addSubview:summary_];

  scroll_ = [[NSScrollView alloc] initWithFrame:NSZeroRect];
  scroll_.drawsBackground = YES;
  scroll_.backgroundColor = Theme::surface();
  scroll_.hasVerticalScroller = YES;
  scroll_.autohidesScrollers = YES;
  scroll_.borderType = NSNoBorder;
  scroll_.scrollerStyle = NSScrollerStyleOverlay;
  scroll_.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  [self addSubview:scroll_];

  document_ = [[FlippedView alloc] initWithFrame:NSZeroRect];
  document_.autoresizingMask = NSViewWidthSizable;
  scroll_.documentView = document_;

  [self reloadFromLibrary];
  return self;
}

- (NSTextField*)labelWithText:(NSString*)text
                         font:(NSFont*)font
                        color:(NSColor*)color {
  NSTextField* label = [[NSTextField alloc] initWithFrame:NSZeroRect];
  label.bezeled = NO;
  label.drawsBackground = NO;
  label.editable = NO;
  label.selectable = NO;
  label.stringValue = text ?: @"";
  label.font = font;
  label.textColor = color;
  label.lineBreakMode = NSLineBreakByTruncatingTail;
  return label;
}

- (void)layout {
  [super layout];
  const CGFloat left = 12.0;
  const CGFloat width = std::max(120.0, self.bounds.size.width - 2.0 * left);
  CGFloat y = 10.0;

  title_.frame = NSMakeRect(left, y, width - 76.0, 18.0);
  count_.frame = NSMakeRect(self.bounds.size.width - left - 72.0, y + 2.0, 72.0, 14.0);
  y += 25.0;

  const CGFloat gap = 6.0;
  const CGFloat import_w = std::floor((width - gap) * 0.56);
  import_.frame = NSMakeRect(left, y, import_w, 26.0);
  add_missing_.frame =
      NSMakeRect(left + import_w + gap, y, width - import_w - gap, 26.0);
  y += 32.0;

  search_.frame = NSMakeRect(left, y, width, 24.0);
  y += 29.0;

  const CGFloat filter_gap = 4.0;
  const CGFloat category_w = std::floor((width - filter_gap * 2.0) * 0.38);
  const CGFloat sort_w = std::floor((width - filter_gap * 2.0) * 0.33);
  category_.frame = NSMakeRect(left, y, category_w, 22.0);
  sort_.frame = NSMakeRect(left + category_w + filter_gap, y, sort_w, 22.0);
  group_.frame = NSMakeRect(left + category_w + sort_w + filter_gap * 2.0, y,
                            width - category_w - sort_w - filter_gap * 2.0, 22.0);
  y += 28.0;

  summary_.frame = NSMakeRect(left, y + 1.0, width - 74.0, 14.0);
  previews_.frame = NSMakeRect(self.bounds.size.width - left - 70.0, y - 4.0,
                               70.0, 22.0);
  y += 24.0;

  scroll_.frame = NSMakeRect(0.0, y, self.bounds.size.width,
                             std::max(0.0, self.bounds.size.height - y));
  const CGFloat doc_height =
      std::max(document_.frame.size.height, scroll_.contentSize.height);
  document_.frame = NSMakeRect(0, 0, self.bounds.size.width, doc_height);
}

- (NSString*)selectedCategory {
  NSString* title = category_.titleOfSelectedItem ?: @"All";
  return title;
}

- (BOOL)entryMatchesSearch:(const tetopath::LibraryEntry&)entry
                     query:(NSString*)query {
  if (query.length == 0) return YES;
  NSString* haystack = [NSString stringWithFormat:@"%@ %@ %@ %@ %@",
                                                 ns(entry.name), ns(entry.id),
                                                 ns(library_entry_model(entry)),
                                                 ns(library_entry_type(entry)),
                                                 ns(library_entry_source_name(entry))];
  return [haystack rangeOfString:query
                         options:NSCaseInsensitiveSearch].location != NSNotFound;
}

- (BOOL)entryMatchesCategory:(const tetopath::LibraryEntry&)entry
                    category:(NSString*)category
                     present:(BOOL)present {
  if ([category isEqualToString:@"All"]) return YES;
  if ([category isEqualToString:@"In Scene"]) return present;
  if ([category isEqualToString:@"Attention"])
    return !entry.unsupported.empty() || !entry.unresolved_assets.empty();
  NSString* model = ns(library_entry_model(entry));
  if ([category isEqualToString:@"Other"])
    return ![model isEqualToString:@"Metal"] &&
           ![model isEqualToString:@"Specular"] &&
           ![model isEqualToString:@"Diffuse"];
  return [model caseInsensitiveCompare:category] == NSOrderedSame;
}

- (void)filterChanged:(id)sender {
  (void)sender;
  if (rebuilding_) return;
  [self reloadFromLibrary];
}

- (void)controlTextDidChange:(NSNotification*)note {
  if (note.object == search_ && !rebuilding_) [self reloadFromLibrary];
}

- (void)previewsClicked:(id)sender {
  (void)sender;
  previews_.selected = !previews_.selected;
  previews_.textColor = previews_.selected ? Theme::accent() : Theme::textSecondary();
  [[NSUserDefaults standardUserDefaults] setBool:previews_.selected
                                          forKey:@"tetopath.library.previews"];
  [self reloadFromLibrary];
}

- (void)reloadFromLibrary {
  rebuilding_ = YES;
  NSString* category = [self selectedCategory];
  NSString* query = search_.stringValue ?: @"";
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  const BOOL show_previews =
      [defaults objectForKey:@"tetopath.library.previews"]
          ? [defaults boolForKey:@"tetopath.library.previews"]
          : YES;

  [rows_ removeAllObjects];
  for (NSView* view in [document_.subviews copy]) [view removeFromSuperview];

  size_t present = 0;
  if (g_state) {
    for (const tetopath::LibraryEntry& entry : g_state->library.entries)
      if (tetopath::library_entry_present(g_state->scene, entry.id)) ++present;
  }
  const size_t total = g_state ? g_state->library.entries.size() : 0;
  count_.stringValue = [NSString stringWithFormat:@"%zu", total];
  import_.enabled = g_state != nullptr;
  add_missing_.enabled = g_state && present < total;

  if (!g_state || total == 0) {
    summary_.stringValue = @"No catalog loaded";
    search_.enabled = NO;
    category_.enabled = NO;
    sort_.enabled = NO;
    group_.enabled = NO;
    previews_.enabled = NO;

    CGFloat cursor = 18.0;
    NSTextField* empty = [self labelWithText:
        @"Import an Spectral .orbx shader library or a tetopath library .json. "
         "Entries stay in the catalog until you add them to the document."
                                           font:[NSFont systemFontOfSize:10.5]
                                          color:Theme::textSecondary()];
    empty.frame = NSMakeRect(14.0, cursor, std::max(120.0, self.bounds.size.width - 28.0), 62.0);
    empty.lineBreakMode = NSLineBreakByWordWrapping;
    empty.maximumNumberOfLines = 5;
    [document_ addSubview:empty];
    cursor += 72.0;
    document_.frame = NSMakeRect(0, 0, self.bounds.size.width,
                                 std::max(cursor, scroll_.contentSize.height));
    [self setNeedsLayout:YES];
    rebuilding_ = NO;
    return;
  }

  search_.enabled = YES;
  category_.enabled = YES;
  sort_.enabled = YES;
  group_.enabled = YES;
  previews_.enabled = YES;

  // Collect the visible catalog in the chosen order. Status rank keeps the
  // rows that need attention together without moving entries between refreshes.
  std::vector<const tetopath::LibraryEntry*> visible;
  for (const tetopath::LibraryEntry& entry : g_state->library.entries) {
    const BOOL in_scene = tetopath::library_entry_present(g_state->scene, entry.id);
    if (![self entryMatchesSearch:entry query:query]) continue;
    if (![self entryMatchesCategory:entry category:category present:in_scene]) continue;
    visible.push_back(&entry);
  }

  NSString* sort = sort_.titleOfSelectedItem ?: @"A–Z";
  std::sort(visible.begin(), visible.end(),
            [&](const tetopath::LibraryEntry* a, const tetopath::LibraryEntry* b) {
              if ([sort isEqualToString:@"Z–A"])
                return [ns(a->name) caseInsensitiveCompare:ns(b->name)] ==
                       NSOrderedDescending;
              if ([sort isEqualToString:@"Type"]) {
                const int model_cmp = [ns(library_entry_model(*a))
                    caseInsensitiveCompare:ns(library_entry_model(*b))];
                if (model_cmp != NSOrderedSame) return model_cmp == NSOrderedAscending;
              } else if ([sort isEqualToString:@"Status"]) {
                const int state_cmp = static_cast<int>(library_entry_state(*a)) -
                                      static_cast<int>(library_entry_state(*b));
                if (state_cmp != 0) return state_cmp > 0;
              } else if ([sort isEqualToString:@"Source"]) {
                const int source_cmp = [ns(library_entry_source_name(*a))
                    caseInsensitiveCompare:ns(library_entry_source_name(*b))];
                if (source_cmp != NSOrderedSame)
                  return source_cmp == NSOrderedAscending;
              }
              return [ns(a->name) caseInsensitiveCompare:ns(b->name)] ==
                     NSOrderedAscending;
            });

  summary_.stringValue =
      [NSString stringWithFormat:@"%zu of %zu · %zu in scene", visible.size(), total,
                                 present];
  summary_.toolTip =
      [NSString stringWithFormat:@"%zu approximations · %zu unsupported · %zu missing assets",
                                 g_state->library.approximation_count(),
                                 g_state->library.unsupported_count(),
                                 g_state->library.unresolved_asset_count()];

  NSString* group_mode = group_.titleOfSelectedItem ?: @"Category";
  const BOOL no_groups = [group_mode isEqualToString:@"None"];
  const BOOL show_preview_flag = show_previews;

  CGFloat cursor = 6.0;
  NSString* current_group = nil;
  const CGFloat row_height = show_preview_flag ? 44.0 : 36.0;
  const CGFloat width = std::max(120.0, self.bounds.size.width);

  for (const tetopath::LibraryEntry* entry : visible) {
    NSString* group_key = nil;
    if (!no_groups) {
      group_key = [group_mode isEqualToString:@"Source"]
                      ? ns(library_entry_source_name(*entry))
                      : ns(library_entry_model(*entry));
    }

    if (!no_groups && (!current_group || ![current_group isEqualToString:group_key])) {
      current_group = group_key;
      NSUInteger group_count = 0;
      for (const tetopath::LibraryEntry* candidate : visible) {
        NSString* candidate_key =
            [group_mode isEqualToString:@"Source"]
                ? ns(library_entry_source_name(*candidate))
                : ns(library_entry_model(*candidate));
        if ([candidate_key isEqualToString:group_key]) ++group_count;
      }
      LibraryGroupHeaderView* header =
          [[LibraryGroupHeaderView alloc] initWithFrame:NSMakeRect(0, cursor, width, 24.0)];
      [header configureTitle:[group_key uppercaseString] count:group_count];
      header.collapsed = [collapsed_ containsObject:group_key];
      header.toggleHandler = ^{
        if ([collapsed_ containsObject:group_key])
          [collapsed_ removeObject:group_key];
        else
          [collapsed_ addObject:group_key];
        [self reloadFromLibrary];
      };
      [document_ addSubview:header];
      cursor += 25.0;
      if ([collapsed_ containsObject:group_key]) continue;
    }

    const BOOL in_scene = tetopath::library_entry_present(g_state->scene, entry->id);
    const LibraryState state = library_entry_state(*entry);
    NSString* state_suffix = in_scene ? @" · in scene" : @"";
    if (state == kLibraryStateUnsupported)
      state_suffix = @" · unsupported";
    else if (state == kLibraryStateMissing)
      state_suffix = @" · missing asset";
    else if (state == kLibraryStateApprox)
      state_suffix = in_scene ? @" · in scene · approx" : @" · approx";
    NSString* meta =
        [NSString stringWithFormat:@"%@ · %@ · %zu node%@%@",
                                   ns(library_entry_model(*entry)),
                                   ns(library_entry_type(*entry)),
                                   entry->items.size(),
                                   entry->items.size() == 1 ? @"" : @"s",
                                   state_suffix];
    LibraryRowView* row =
        [[LibraryRowView alloc] initWithFrame:NSMakeRect(0, cursor, width, row_height)];
    row.entryId = ns(entry->id);
    row.finderName = ns(entry->name);
    row.applyHandler = self.applyHandler;
    row.addHandler = self.addHandler;
    [row configureName:ns(entry->name)
                  meta:meta
                 state:state
               present:in_scene
                  help:library_entry_help(*entry, in_scene)
            showPreview:show_preview_flag];
    const std::string thumb =
        !entry->icon.empty()
            ? entry->icon
            : library_thumb_path(g_state->library_thumb_dir, entry->id);
    if (!thumb.empty()) {
      NSImage* image = [[NSImage alloc] initWithContentsOfFile:ns(thumb)];
      if (image) [row setThumbnailImage:image];
    }
    [document_ addSubview:row];
    rows_[row.entryId] = row;
    cursor += row_height + 2.0;
  }

  if (visible.empty()) {
    NSTextField* empty = [self labelWithText:
        @"No materials match this search.\nClear the search or pick another filter."
                                           font:Theme::body()
                                          color:Theme::textSecondary()];
    empty.frame = NSMakeRect(14.0, cursor + 18.0,
                             std::max(120.0, width - 28.0), 38.0);
    empty.alignment = NSTextAlignmentCenter;
    empty.lineBreakMode = NSLineBreakByWordWrapping;
    empty.maximumNumberOfLines = 2;
    [document_ addSubview:empty];
    cursor += 70.0;
  }

  document_.frame =
      NSMakeRect(0, 0, width, std::max(cursor + 8.0, scroll_.contentSize.height));
  [self setNeedsLayout:YES];
  rebuilding_ = NO;
}

- (void)setThumbnailPath:(NSString*)path forEntry:(NSString*)entry_id {
  if (!path || !entry_id) return;
  LibraryRowView* row = rows_[entry_id];
  if (!row) return;
  NSImage* image = [[NSImage alloc] initWithContentsOfFile:path];
  if (image) [row setThumbnailImage:image];
}

- (void)importClicked:(id)sender {
  (void)sender;
  if (self.importHandler) self.importHandler();
}

- (void)addAllClicked:(id)sender {
  (void)sender;
  if (self.addAllHandler) self.addAllHandler();
}

@end

// Bottom text strip (docs/design/24-bottom-action-bar.md). Text only; the
// Kernel and Camera buttons select the matching tab in the right pane. The
// row is expected to grow with more section knobs.
@interface BottomBarView : NSView
@property(nonatomic, copy) void (^handler)(tetopath::BarAction);
- (void)setContext:(const tetopath::BarContext&)ctx;
- (void)setActiveAction:(tetopath::BarAction)action;
- (void)setStatusText:(NSString*)text;
- (NSRect)frameForAction:(tetopath::BarAction)action;
@end

@implementation BottomBarView {
  NSMutableArray* buttons_;
  NSTextField* status_;
  tetopath::BarAction active_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  buttons_ = [NSMutableArray array];
  active_ = tetopath::BarAction::kBeauty;

  for (const tetopath::BarItem& item : tetopath::action_bar()) {
    NSButton* button = [NSButton buttonWithTitle:ns(item.label)
                                          target:self
                                          action:@selector(clicked:)];
    button.tag = static_cast<NSInteger>(item.action);
    button.bordered = NO;
    button.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    button.contentTintColor = [NSColor colorWithCalibratedWhite:0.62 alpha:1.0];
    button.toolTip = ns(item.tooltip);
    [self addSubview:button];
    [buttons_ addObject:button];
  }

  status_ = [[NSTextField alloc] initWithFrame:NSZeroRect];
  status_.bezeled = NO;
  status_.drawsBackground = NO;
  status_.editable = NO;
  status_.selectable = NO;
  status_.alignment = NSTextAlignmentRight;
  status_.font = [NSFont systemFontOfSize:10.0];
  status_.textColor = [NSColor colorWithCalibratedWhite:0.55 alpha:1.0];
  status_.lineBreakMode = NSLineBreakByTruncatingTail;
  [self addSubview:status_];
  return self;
}

- (void)clicked:(NSButton*)sender {
  if (self.handler)
    self.handler(static_cast<tetopath::BarAction>(sender.tag));
}

- (void)setContext:(const tetopath::BarContext&)ctx {
  for (NSButton* button in buttons_)
    button.enabled = tetopath::bar_enabled(
        static_cast<tetopath::BarAction>(button.tag), ctx);
  [self setNeedsDisplay:YES];
}

- (void)setActiveAction:(tetopath::BarAction)action {
  active_ = action;
  [self setNeedsDisplay:YES];
}

// Popover anchor: the Materials button's frame in the bar (docs/design/26
// §4.1). Falls back to the whole bar if the action is not in the catalog.
- (NSRect)frameForAction:(tetopath::BarAction)action {
  for (NSButton* button in buttons_)
    if (static_cast<tetopath::BarAction>(button.tag) == action)
      return button.frame;
  return self.bounds;
}

- (void)setStatusText:(NSString*)text {
  status_.stringValue = text ?: @"";
}

- (void)layout {
  [super layout];
  const CGFloat height = self.bounds.size.height;
  const CGFloat y = std::floor((height - 18.0) * 0.5);
  CGFloat x = 12.0;
  for (NSUInteger i = 0; i < buttons_.count; ++i) {
    NSButton* button = [buttons_ objectAtIndex:i];
    [button sizeToFit];
    const CGFloat width = std::ceil(button.frame.size.width) + 14.0;
    button.frame = NSMakeRect(x, y, width, 18.0);
    x += width + 8.0;
  }

  const CGFloat status_left = x + 6.0;
  const CGFloat status_right = self.bounds.size.width - 12.0;
  status_.frame = NSMakeRect(status_left, y + 1.0,
                             std::max(0.0, status_right - status_left), 16.0);
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  [[NSColor colorWithCalibratedWhite:0.115 alpha:1.0] setFill];
  NSRectFill(self.bounds);
  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.06] setFill];
  NSRectFill(NSMakeRect(0, self.bounds.size.height - 1.0, self.bounds.size.width, 1.0));

  NSButton* active = nil;
  for (NSButton* button in buttons_)
    if (button.tag == static_cast<NSInteger>(active_)) active = button;
  if (active && active.enabled) {
    NSRect f = active.frame;
    [[NSColor systemBlueColor] setFill];
    NSRectFill(NSMakeRect(f.origin.x + 5.0, 2.0, std::max(0.0, f.size.width - 10.0), 2.0));
  }
}
@end

namespace {
struct PinHit {
  bool found = false;
  bool is_output = false;
  uint64_t id = 0;
  std::string channel;
};

NSString* node_label(const tetopath::NodeGraphLayout& layout, uint64_t id) {
  const tetopath::GraphNode* node = layout.find(id);
  if (!node) return [NSString stringWithFormat:@"item#%llu", (unsigned long long)id];
  return [NSString stringWithFormat:@"%s '%s'", node->type.c_str(), node->name.c_str()];
}
}  // namespace

@interface NodeCanvasView : NSView
@property(weak) NSTextField* statusField;
- (void)reloadGraph;
- (void)setStatusText:(NSString*)text;
@end

@implementation NodeCanvasView {
  tetopath::NodeGraphLayout layout_;
  uint64_t selected_node_;
  bool has_selected_input_;
  tetopath::OutRef selected_input_;
  bool has_pending_;
  tetopath::OutRef pending_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  selected_node_ = 0;
  has_selected_input_ = false;
  has_pending_ = false;
  g_canvas = self;
  return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)becomeFirstResponder { return YES; }

- (void)setStatus:(NSString*)text {
  if (self.statusField) self.statusField.stringValue = text ?: @"";
}

- (void)setStatusText:(NSString*)text { [self setStatus:text]; }

// With live off the document still changes, but no restart follows; say so
// instead of letting the pane imply a render.
- (NSString*)liveNote:(NSString*)text {
  if (g_state && !g_state->live)
    return [text stringByAppendingString:@" · live off (press l in the render view)"];
  return text;
}

- (void)updateLayout {
  if (!g_state) return;
  layout_ = tetopath::layout_graph(g_state->scene);

  if (selected_node_ && !layout_.find(selected_node_)) selected_node_ = 0;
  if (has_selected_input_ &&
      (!layout_.find(selected_input_.id) ||
       !layout_.input(selected_input_.id, selected_input_.ch)))
    has_selected_input_ = false;
  if (has_pending_ &&
      (!layout_.find(pending_.id) || !layout_.output(pending_.id, pending_.ch)))
    has_pending_ = false;
}

- (void)reloadGraph {
  [self updateLayout];
  NSSize clip = self.enclosingScrollView ? self.enclosingScrollView.contentSize : self.bounds.size;
  [self setFrameSize:NSMakeSize(std::max<CGFloat>(layout_.width, clip.width),
                                std::max<CGFloat>(layout_.height, clip.height))];
  [self setNeedsDisplay:YES];
}

- (PinHit)pinAt:(NSPoint)point {
  PinHit hit;
  const CGFloat radius2 = 11.0 * 11.0;
  for (const tetopath::GraphNode& node : layout_.nodes) {
    for (const tetopath::NodePort& port : node.outputs) {
      const CGFloat dx = point.x - port.x, dy = point.y - port.y;
      if (dx * dx + dy * dy <= radius2) {
        hit.found = true;
        hit.is_output = true;
        hit.id = node.id;
        hit.channel = port.channel;
        return hit;
      }
    }
    for (const tetopath::NodePort& port : node.inputs) {
      const CGFloat dx = point.x - port.x, dy = point.y - port.y;
      if (dx * dx + dy * dy <= radius2) {
        hit.found = true;
        hit.is_output = false;
        hit.id = node.id;
        hit.channel = port.channel;
        return hit;
      }
    }
  }
  return hit;
}

- (const tetopath::GraphNode*)nodeAt:(NSPoint)point {
  for (const tetopath::GraphNode& node : layout_.nodes) {
    if (point.x >= node.x && point.x <= node.x + node.w && point.y >= node.y &&
        point.y <= node.y + node.h)
      return &node;
  }
  return nullptr;
}

- (void)selectInput:(const tetopath::OutRef&)ref {
  has_selected_input_ = true;
  selected_input_ = ref;
  selected_node_ = ref.id;
}

- (void)mouseDown:(NSEvent*)event {
  if (!g_state) return;
  [self.window makeFirstResponder:self];
  [self updateLayout];

  NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
  const PinHit hit = [self pinAt:point];
  const bool option = (event.modifierFlags & NSEventModifierFlagOption) != 0;

  if (hit.found && hit.is_output) {
    pending_.id = hit.id;
    pending_.ch = hit.channel;
    has_pending_ = true;
    has_selected_input_ = false;
    selected_node_ = hit.id;
    [self setStatus:[self liveNote:[NSString stringWithFormat:
        @"linking %@.%s — click an input pin", node_label(layout_, hit.id),
        hit.channel.c_str()]]];
    [self setNeedsDisplay:YES];
    return;
  }

  if (hit.found && !hit.is_output) {
    tetopath::OutRef target{hit.id, hit.channel};
    const tetopath::NodePort* port = layout_.input(target.id, target.ch);
    const bool imported = port && inert_pin(port->kind);
    if (has_pending_) {
      std::string err;
      bool replaced = false;
      const tetopath::NodeLinkResult result =
          tetopath::link_nodes(&g_state->scene, pending_, target, &replaced, &err);
      if (result == tetopath::NodeLinkResult::kOk) {
        NSString* message = [NSString stringWithFormat:@"linked %@.output → %@.%s%@",
                                                       node_label(layout_, pending_.id),
                                                       node_label(layout_, hit.id),
                                                       hit.channel.c_str(),
                                                       replaced ? @" (replaced)" : @""];
        has_pending_ = false;
        [self selectInput:target];
        [self reloadGraph];
        [self setStatus:[self liveNote:message]];
      } else {
        NSBeep();
        [self setStatus:[@"refused: " stringByAppendingString:ns(err)]];
      }
      [self setNeedsDisplay:YES];
      return;
    }
    if (option && imported) {
      NSBeep();
      [self setStatus:@"import-only edge (read-only) — re-import the .lxo to change it"];
      [self setNeedsDisplay:YES];
      return;
    }
    if (option) {
      std::string err;
      const tetopath::NodeLinkResult result =
          tetopath::unlink_input(&g_state->scene, target, &err);
      if (result == tetopath::NodeLinkResult::kOk) {
        [self selectInput:target];
        [self reloadGraph];
        [self setStatus:[self liveNote:[NSString stringWithFormat:@"unlinked %@.%s",
                                                                  node_label(layout_, hit.id),
                                                                  hit.channel.c_str()]]];
      } else {
        NSBeep();
        [self setStatus:ns(err)];
      }
      [self setNeedsDisplay:YES];
      return;
    }
    [self selectInput:target];
    const tetopath::Link* link = g_state->scene.link_into(target);
    if (link && imported)
      [self setStatus:[NSString stringWithFormat:@"%@.%s ← %@.output · import-only edge (read-only)",
                                                 node_label(layout_, hit.id),
                                                 hit.channel.c_str(),
                                                 node_label(layout_, link->from.id)]];
    else if (link)
      [self setStatus:[NSString stringWithFormat:@"%@.%s ← %@.output · Option-click or Delete unlinks",
                                                 node_label(layout_, hit.id),
                                                 hit.channel.c_str(),
                                                 node_label(layout_, link->from.id)]];
    else
      [self setStatus:[NSString stringWithFormat:@"%@.%s is unlinked · click an output pin to link it",
                                                 node_label(layout_, hit.id),
                                                 hit.channel.c_str()]];
    [self setNeedsDisplay:YES];
    return;
  }

  if (const tetopath::GraphNode* node = [self nodeAt:point]) {
    selected_node_ = node->id;
    has_selected_input_ = false;
    [self setStatus:[NSString stringWithFormat:@"%@ selected · click a pin to edit links",
                                               node_label(layout_, node->id)]];
  } else {
    selected_node_ = 0;
    has_selected_input_ = false;
    has_pending_ = false;
    [self setStatus:kGraphHint];
  }
  [self setNeedsDisplay:YES];
}

- (void)keyDown:(NSEvent*)event {
  NSString* chars = event.charactersIgnoringModifiers;
  const unichar key = chars.length ? [chars characterAtIndex:0] : 0;
  if (key == 0x1b) {  // Esc
    if (has_pending_) {
      has_pending_ = false;
      [self setStatus:kGraphHint];
      [self setNeedsDisplay:YES];
      return;
    }
    [super keyDown:event];
    return;
  }
  if (key == 0x7f || key == 0x08) {  // Delete / Backspace
    if (has_selected_input_ && g_state) {
      const tetopath::NodePort* port =
          layout_.input(selected_input_.id, selected_input_.ch);
      if (port && inert_pin(port->kind)) {
        NSBeep();
        [self setStatus:@"import-only edge (read-only) — re-import the .lxo to change it"];
        return;
      }
      std::string err;
      const tetopath::NodeLinkResult result =
          tetopath::unlink_input(&g_state->scene, selected_input_, &err);
      if (result == tetopath::NodeLinkResult::kOk) {
        [self reloadGraph];
        [self setStatus:[self liveNote:[NSString stringWithFormat:@"unlinked %@.%s",
                                                                  node_label(layout_, selected_input_.id),
                                                                  selected_input_.ch.c_str()]]];
      } else {
        NSBeep();
        [self setStatus:ns(err)];
      }
      return;
    }
    [super keyDown:event];
    return;
  }
  [super keyDown:event];
}

- (void)drawPin:(const tetopath::NodePort&)pin
         inNode:(const tetopath::GraphNode&)node
         output:(BOOL)output {
  const CGFloat radius = 4.5;
  NSRect box = NSMakeRect(pin.x - radius, pin.y - radius, 2 * radius, 2 * radius);
  NSBezierPath* circle = [NSBezierPath bezierPathWithOvalInRect:box];
  NSColor* color = pin_color(pin.kind);
  if (pin.connected) {
    [color setFill];
    [circle fill];
  } else {
    [[NSColor colorWithCalibratedWhite:0.115 alpha:1.0] setFill];
    [circle fill];
    [color setStroke];
    circle.lineWidth = 1.5;
    [circle stroke];
  }

  const bool selected = !output && has_selected_input_ &&
                        selected_input_.id == node.id &&
                        selected_input_.ch == pin.channel;
  const bool source = output && has_pending_ && pending_.id == node.id &&
                      pending_.ch == pin.channel;
  if (selected || source) {
    NSBezierPath* ring =
        [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(box, -3.0, -3.0)];
    ring.lineWidth = 1.5;
    [(source ? pin_color(tetopath::PortKind::kTexture)
             : [NSColor colorWithCalibratedWhite:0.95 alpha:1.0]) setStroke];
    [ring stroke];
  }

  NSString* label = [NSString stringWithUTF8String:pin.channel.c_str()] ?: @"";
  NSDictionary* attrs = @{
    NSFontAttributeName: [NSFont systemFontOfSize:9.5],
    NSForegroundColorAttributeName: [NSColor colorWithCalibratedWhite:0.78 alpha:1.0]
  };
  const NSSize size = [label sizeWithAttributes:attrs];
  const CGFloat x = output ? node.x + node.w - 10.0 - size.width : node.x + 10.0;
  [label drawAtPoint:NSMakePoint(x, pin.y - size.height * 0.5) withAttributes:attrs];
}

- (void)drawNode:(const tetopath::GraphNode&)node {
  NSRect box = NSMakeRect(node.x, node.y, node.w, node.h);
  NSBezierPath* card = [NSBezierPath bezierPathWithRoundedRect:box xRadius:7.0 yRadius:7.0];
  [family_fill(node.family) setFill];
  [card fill];

  [NSGraphicsContext saveGraphicsState];
  [card addClip];
  [family_header(node.family) setFill];
  NSRectFill(NSMakeRect(node.x, node.y, node.w, tetopath::nodegraph::kHeaderHeight));
  [NSGraphicsContext restoreGraphicsState];

  const bool selected = selected_node_ == node.id;
  const bool source = has_pending_ && pending_.id == node.id;
  card.lineWidth = (selected || source) ? 2.0 : 1.0;
  if (source)
    [pin_color(tetopath::PortKind::kTexture) setStroke];
  else if (selected)
    [[NSColor colorWithCalibratedWhite:0.95 alpha:0.85] setStroke];
  else
    [[NSColor colorWithCalibratedWhite:0.06 alpha:0.9] setStroke];
  [card stroke];

  NSDictionary* name_attrs = @{
    NSFontAttributeName: [NSFont boldSystemFontOfSize:11.0],
    NSForegroundColorAttributeName: [NSColor colorWithCalibratedWhite:0.95 alpha:1.0]
  };
  NSDictionary* type_attrs = @{
    NSFontAttributeName: [NSFont systemFontOfSize:8.5],
    NSForegroundColorAttributeName: [NSColor colorWithCalibratedWhite:0.64 alpha:1.0]
  };
  NSString* name = [NSString stringWithUTF8String:node.name.c_str()] ?: @"";
  NSString* type = [NSString stringWithUTF8String:node.type.c_str()] ?: @"";
  if (node.family == "source") type = [type stringByAppendingString:@" · inert"];
  [name drawInRect:NSMakeRect(node.x + 8.0, node.y + 4.0, node.w - 16.0, 14.0)
    withAttributes:name_attrs];
  [type drawInRect:NSMakeRect(node.x + 8.0, node.y + 16.0, node.w - 16.0, 10.0)
    withAttributes:type_attrs];

  for (const tetopath::NodePort& pin : node.inputs) [self drawPin:pin inNode:node output:NO];
  for (const tetopath::NodePort& pin : node.outputs) [self drawPin:pin inNode:node output:YES];
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  [[NSColor colorWithCalibratedWhite:0.115 alpha:1.0] set];
  NSRectFill(self.bounds);
  if (!g_state) return;
  [self updateLayout];

  for (const tetopath::GraphEdge& edge : layout_.edges) {
    const tetopath::NodePort* from = layout_.output(edge.from, edge.from_channel);
    const tetopath::NodePort* to = layout_.input(edge.to, edge.to_channel);
    if (!from || !to) continue;
    const CGFloat offset = std::max(36.0f, std::fabs(to->x - from->x) * 0.45f);
    NSBezierPath* path = [NSBezierPath bezierPath];
    [path moveToPoint:NSMakePoint(from->x, from->y)];
    [path curveToPoint:NSMakePoint(to->x, to->y)
         controlPoint1:NSMakePoint(from->x + offset, from->y)
         controlPoint2:NSMakePoint(to->x - offset, to->y)];
    if (inert_pin(from->kind) || inert_pin(to->kind)) {
      const CGFloat dash[2] = {4.0, 3.0};
      [path setLineDash:dash count:2 phase:0.0];
      path.lineWidth = 1.4;
      [[NSColor colorWithCalibratedWhite:0.62 alpha:0.5] setStroke];
    } else {
      path.lineWidth = 1.8;
      [[pin_color(from->kind) colorWithAlphaComponent:0.65] setStroke];
    }
    [path stroke];
  }

  for (const tetopath::GraphNode& node : layout_.nodes) [self drawNode:node];
}
@end

@interface NodeEditorPane : NSView
- (void)reloadGraph;
@end

@implementation NodeEditorPane {
  NSScrollView* scroll_;
  NodeCanvasView* canvas_;
  NSTextField* status_;
}

- (BOOL)isFlipped { return YES; }

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  self.autoresizesSubviews = YES;

  NSTextField* title = [[NSTextField alloc] initWithFrame:NSMakeRect(12, 7, 96, 14)];
  title.bezeled = NO;
  title.drawsBackground = NO;
  title.editable = NO;
  title.selectable = NO;
  title.stringValue = @"NODE GRAPH";
  title.font = [NSFont boldSystemFontOfSize:9.5];
  title.textColor = panel_dim();
  [self addSubview:title];

  status_ = [[NSTextField alloc] initWithFrame:NSMakeRect(106, 6, frame.size.width - 118, 15)];
  status_.bezeled = NO;
  status_.drawsBackground = NO;
  status_.editable = NO;
  status_.selectable = NO;
  status_.font = [NSFont systemFontOfSize:10.0];
  status_.textColor = panel_text();
  status_.lineBreakMode = NSLineBreakByTruncatingTail;
  status_.autoresizingMask = NSViewWidthSizable;
  status_.stringValue = kGraphHint;
  [self addSubview:status_];

  scroll_ = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 26, frame.size.width, frame.size.height - 26)];
  scroll_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  scroll_.drawsBackground = YES;
  scroll_.backgroundColor = [NSColor colorWithCalibratedWhite:0.115 alpha:1.0];
  scroll_.hasVerticalScroller = YES;
  scroll_.hasHorizontalScroller = YES;
  scroll_.autohidesScrollers = YES;
  scroll_.borderType = NSNoBorder;
  [self addSubview:scroll_];

  canvas_ = [[NodeCanvasView alloc] initWithFrame:scroll_.contentView.bounds];
  canvas_.statusField = status_;
  scroll_.documentView = canvas_;
  [self reloadGraph];
  return self;
}

- (void)reloadGraph { [canvas_ reloadGraph]; }

- (void)setFrameSize:(NSSize)size {
  [super setFrameSize:size];
  self.needsLayout = YES;
}

- (void)layout {
  [super layout];
  [self reloadGraph];
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  [[NSColor colorWithCalibratedWhite:0.145 alpha:1.0] set];
  NSRectFill(self.bounds);
  [[NSColor colorWithCalibratedWhite:0.06 alpha:1.0] set];
  NSRectFill(NSMakeRect(0, 0, self.bounds.size.width, 1.0));
}
@end

// ── modeling history ──────────────────────────────────────────────────────
// A confirmed transform (or a component re-pivot that edits the document) is
// one undo step. The modeling stack is separate from the lighting stack; the
// shell routes Edit ▸ Undo/Redo to the family that made the last edit.
void modeling_commit(AppState* state, const char* reason) {
  if (!state) return;
  state->modeling_history.record(state->scene);
  state->last_edit_family = 2;
  state->transform = tetopath::TransformSession{};
  sync_navigation(state, true);
  if (g_panel) [g_panel syncFromScene];
  if (g_camera_panel) [g_camera_panel syncFromScene];
  if (g_lighting_panel) [g_lighting_panel refreshStatus];
  if (g_canvas) [g_canvas reloadGraph];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (state->live) start_render(state, reason ? reason : "modeling");
}

// Undo/redo changed the document wholesale: drop transient gestures, refresh
// the geometry snapshot (so picks/bounds match), and repaint every surface.
void after_document_history_change(AppState* state, const char* reason) {
  if (!state) return;
  lighting_prune_selection(state);
  state->has_preset_compare = false;
  state->transform = tetopath::TransformSession{};
  if (!state->modeling.pivot_persist) state->viewport.clear_pivot();
  sync_navigation(state, true);
  if (g_panel) [g_panel syncFromScene];
  if (g_camera_panel) [g_camera_panel syncFromScene];
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_canvas) [g_canvas reloadGraph];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  if (state->live) start_render(state, reason ? reason : "undo");
}

void document_undo(AppState* state) {
  if (!state) return;
  if (state->transform.active()) state->transform.cancel(&state->scene);
  bool did = false;
  if (state->last_edit_family == 2) {
    did = state->modeling_history.undo(&state->scene);
    if (!did) {
      did = state->lighting_history.undo(&state->scene);
      if (did) state->last_edit_family = 1;
    }
  } else {
    did = state->lighting_history.undo(&state->scene);
    if (did) {
      state->last_edit_family = 1;
    } else {
      did = state->modeling_history.undo(&state->scene);
      if (did) state->last_edit_family = 2;
    }
  }
  if (!did) {
    NSBeep();
    return;
  }
  after_document_history_change(state, "undo");
}

void document_redo(AppState* state) {
  if (!state) return;
  if (state->transform.active()) state->transform.cancel(&state->scene);
  bool did = false;
  if (state->last_edit_family == 2) {
    did = state->modeling_history.redo(&state->scene);
    if (!did) {
      did = state->lighting_history.redo(&state->scene);
      if (did) state->last_edit_family = 1;
    }
  } else {
    did = state->lighting_history.redo(&state->scene);
    if (did) {
      state->last_edit_family = 1;
    } else {
      did = state->modeling_history.redo(&state->scene);
      if (did) state->last_edit_family = 2;
    }
  }
  if (!did) {
    NSBeep();
    return;
  }
  after_document_history_change(state, "redo");
}

// ── viewport interaction (docs/design/27-viewport-navigation.md) ────────────
// Cocoa only converts NSEvents here; every binding decision and every camera
// change happens in the portable ViewportSession. Nothing below writes the
// document unless the user clicks Apply view.

namespace {

enum NavButtonIndex {
  kNavBtnOrbit = 0,
  kNavBtnPan,
  kNavBtnZoom,
  kNavBtnFrame,
  kNavBtnSelected,
  kNavBtnProjection,
  kNavBtnReset,
  kNavBtnApply,
  kNavBtnSpin,
  kNavBtnFront,
  kNavBtnBack,
  kNavBtnLeft,
  kNavBtnRight,
  kNavBtnTop,
  kNavBtnBottom,
  kNavBtnIso,
  kNavBtnCount
};

// Modeling buttons live in the same strip so the pivot/snap state is always
// visible next to navigation. Two rows are enough for the required controls.
enum ModelButtonIndex {
  kModelBtnMove = kNavBtnCount,
  kModelBtnRotate,
  kModelBtnScale,
  kModelBtnObject,
  kModelBtnVertex,
  kModelBtnEdge,
  kModelBtnFace,
  kModelBtnSnap,
  kModelBtnSetPivot,
  kModelBtnPivotSelection,
  kModelBtnResetPivot,
  kModelBtnMarker,
  kModelBtnSurfaceFocus,
  kModelBtnFocusSelection,
  kModelBtnApproach,
  kModelBtnCount
};
constexpr int kViewportBtnCount = kModelBtnCount;

// Menu/command tags for the modeling actions. They are deliberately outside
// the NavAction range so viewMenuCommand can branch without collisions.
enum ModelingCommand {
  kModelCmdSetPivot = 20,
  kModelCmdFocusSelection,
  kModelCmdApproach,
  kModelCmdAlignSurface,
  kModelCmdResetPivot,
  kModelCmdToggleMarker,
  kModelCmdSurfaceFocus,
  kModelCmdToggleSnap,
  kModelCmdPreferences,
  kModelCmdMove = 40,
  kModelCmdRotate,
  kModelCmdScale,
  kModelCmdObject = 50,
  kModelCmdVertex,
  kModelCmdEdge,
  kModelCmdFace,
};
// Compact, grouped icon strip. Groups wrap whole rather than splitting a
// camera set across rows; the rendered viewport stays the dominant region even
// at the minimum window width. Every control keeps its old command mapping.
struct ToolbarGroup {
  const char* name;
  int first;
  int count;
};
const ToolbarGroup kToolbarGroups[] = {
    {"Navigate", kNavBtnOrbit, 3},
    {"Frame", kNavBtnFrame, 2},
    {"Camera", kNavBtnProjection, 4},
    {"Standard views", kNavBtnFront, 7},
    {"Transform", kModelBtnMove, 3},
    {"Selection", kModelBtnObject, 4},
    {"Modeling", kModelBtnSnap, 8},
};
constexpr int kToolbarGroupCount = sizeof(kToolbarGroups) / sizeof(kToolbarGroups[0]);
constexpr CGFloat kToolbarButtonW = 28.0;
constexpr CGFloat kToolbarButtonH = 26.0;
constexpr CGFloat kToolbarButtonGap = 3.0;
constexpr CGFloat kToolbarGroupGap = 16.0;
constexpr CGFloat kToolbarRowGap = 5.0;
constexpr CGFloat kToolbarPadLeft = 10.0;
constexpr CGFloat kToolbarPadTop = 8.0;
constexpr CGFloat kToolbarPadBottom = 7.0;
constexpr CGFloat kStatusBarHeight = 42.0;

struct ToolbarLayout {
  NSRect buttons[kViewportBtnCount];
  NSRect groups[kToolbarGroupCount];
  int visibleGroups = 0;
  int rows = 1;
  CGFloat height = 0.0;
};

const char* nav_button_label(int index) {
  static const char* const labels[kViewportBtnCount] = {
      "Orbit",   "Pan",     "Zoom",      "Frame",   "Frame Sel",
      "Persp",   "Reset",   "Apply",     "Spin",    "Front",
      "Back",    "Left",    "Right",     "Top",     "Bottom",
      "Iso",     "Move",    "Rotate",    "Scale",   "Object",
      "Vertex",  "Edge",    "Face",      "Snap",    "Set Pivot",
      "Pivot Sel", "Reset Pivot", "Marker", "Surface", "Focus",
      "Approach"};
  return index >= 0 && index < kViewportBtnCount ? labels[index] : "";
}

const char* nav_button_symbol(int index) {
  static const char* const symbols[kViewportBtnCount] = {
      "rotate.3d", "hand.raised", "magnifyingglass", "viewfinder",
      "viewfinder.circle", "cube", "arrow.counterclockwise", "checkmark.circle",
      "play.circle", "square", "square.dashed", "arrow.left", "arrow.right",
      "arrow.up", "arrow.down", "cube.transparent", "move.3d", "rotate.3d",
      "arrow.up.left.and.arrow.down.right", "cube", "circle.grid.3x3",
      "line.diagonal", "square.fill", "dot.squareshape", "scope", "target",
      "arrow.uturn.backward", "location", "cursorarrow.rays", "viewfinder",
      "arrow.down.forward.and.arrow.up.backward"};
  return index >= 0 && index < kViewportBtnCount ? symbols[index] : "";
}

NSString* nav_button_glyph(int index) {
  switch (index) {
    case kNavBtnFront: return @"F";
    case kNavBtnBack: return @"B";
    case kNavBtnLeft: return @"L";
    case kNavBtnRight: return @"R";
    case kNavBtnTop: return @"T";
    case kNavBtnBottom: return @"Bt";
    case kNavBtnIso: return @"ISO";
    default: return nil;
  }
}

CGFloat toolbar_group_width(int group_index) {
  const ToolbarGroup& group = kToolbarGroups[group_index];
  return group.count * kToolbarButtonW +
         (group.count - 1) * kToolbarButtonGap;
}

ToolbarLayout viewport_toolbar_layout(CGFloat width) {
  ToolbarLayout layout;
  const CGFloat available = std::max(0.0, width - 2.0 * kToolbarPadLeft);
  CGFloat x = 0.0;
  CGFloat top = 0.0;
  int row = 0;

  for (int g = 0; g < kToolbarGroupCount; ++g) {
    const CGFloat group_width = toolbar_group_width(g);
    if (x > 0.0 && x + group_width > available) {
      top += kToolbarButtonH + kToolbarRowGap;
      x = 0.0;
      ++row;
    }
    layout.groups[g] = NSMakeRect(kToolbarPadLeft + x, top, group_width,
                                  kToolbarButtonH);
    for (int i = 0; i < kToolbarGroups[g].count; ++i) {
      const int index = kToolbarGroups[g].first + i;
      layout.buttons[index] =
          NSMakeRect(kToolbarPadLeft + x + i * (kToolbarButtonW + kToolbarButtonGap),
                     top, kToolbarButtonW, kToolbarButtonH);
    }
    x += group_width + kToolbarGroupGap;
  }
  layout.visibleGroups = kToolbarGroupCount;
  layout.rows = row + 1;
  layout.height = kToolbarPadTop + layout.rows * kToolbarButtonH +
                  (layout.rows - 1) * kToolbarRowGap + kToolbarPadBottom;

  // Convert the top-down construction into AppKit's bottom-left coordinates.
  for (int i = 0; i < kViewportBtnCount; ++i) {
    const NSRect& r = layout.buttons[i];
    layout.buttons[i] = NSMakeRect(r.origin.x, layout.height - r.origin.y - r.size.height,
                                   r.size.width, r.size.height);
  }
  for (int g = 0; g < kToolbarGroupCount; ++g) {
    const NSRect& r = layout.groups[g];
    layout.groups[g] = NSMakeRect(r.origin.x, layout.height - r.origin.y - r.size.height,
                                  r.size.width, r.size.height);
  }
  return layout;
}

CGFloat toolbar_height_for_width(CGFloat width) {
  return viewport_toolbar_layout(width).height;
}

NSRect nav_button_rect(NSRect bounds, int index) {
  if (index < 0 || index >= kViewportBtnCount) return NSZeroRect;
  return viewport_toolbar_layout(bounds.size.width).buttons[index];
}

bool nav_button_enabled(int index) {
  if (!g_state) return false;
  if (index == kNavBtnSelected || index == kModelBtnPivotSelection ||
      index == kModelBtnFocusSelection)
    return !g_state->viewport.selection().empty();
  if (index == kNavBtnApply) return g_state->viewport.free_view();
  return true;
}

NSString* nav_button_tooltip(int index) {
  static const char* const tips[kViewportBtnCount] = {
      "Free trackball · ⌥ drag",
      "Image-plane pan · ⇧⌥ drag",
      "Cursor-centred zoom · ⌥ wheel or scroll",
      "Frame all renderable items · A",
      "Frame the current selection · ⇧A",
      "Toggle perspective / orthographic · P",
      "Reset the view to the render camera · 0",
      "Write the transient view into the render camera",
      "Continuous spin · /",
      "Standard front view",
      "Standard back view",
      "Standard left view",
      "Standard right view",
      "Standard top view",
      "Standard bottom view",
      "Standard isometric view",
      "Move the selection · W",
      "Rotate around the active pivot · E",
      "Scale the selection · R",
      "Object selection mode",
      "Vertex selection mode (welded baked vertices)",
      "Edge selection mode (shared triangle edges)",
      "Face selection mode (baked triangles)",
      "Persistent snapping · hold ⇧ during a transform",
      "Set the pivot to the surface under the cursor",
      "Move the pivot to the selection bounds",
      "Reset the pivot to the view target",
      "Show or hide the pivot marker",
      "Click-only surface-focus tool",
      "Focus the selection without moving the camera",
      "Move closer to the pivot"};
  if (index < 0 || index >= kViewportBtnCount) return @"";
  if (!nav_button_enabled(index))
    return [NSString stringWithFormat:@"%s — select a mesh first", nav_button_label(index)];
  return [NSString stringWithFormat:@"%s — %s", nav_button_label(index), tips[index]];
}

NSImage* toolbar_symbol_image(int index, NSColor* color, CGFloat point_size) {
  NSString* name = ns(nav_button_symbol(index));
  if (name.length == 0) return nil;
  NSImage* image = [NSImage imageWithSystemSymbolName:name
                             accessibilityDescription:ns(nav_button_label(index))];
  if (!image) return nil;
  NSImageSymbolConfiguration* config =
      [NSImageSymbolConfiguration configurationWithPointSize:point_size
                                                      weight:NSFontWeightMedium];
  image = [image imageWithSymbolConfiguration:config];
  if (@available(macOS 12.0, *)) {
    NSImageSymbolConfiguration* palette =
        [NSImageSymbolConfiguration configurationWithPaletteColors:@[ color ]];
    image = [image imageWithSymbolConfiguration:palette];
  }
  return image;
}

int nav_tool_for_button(int button) {
  switch (button) {
    case kNavBtnOrbit: return kNavToolOrbit;
    case kNavBtnPan: return kNavToolPan;
    case kNavBtnZoom: return kNavToolZoom;
    default: return kNavToolSelect;
  }
}

tetopath::NavAction nav_action_for_tool(int tool) {
  switch (tool) {
    case kNavToolOrbit: return tetopath::NavAction::kTrackball;
    case kNavToolPan: return tetopath::NavAction::kPan;
    case kNavToolZoom: return tetopath::NavAction::kZoomDrag;
    default: return tetopath::NavAction::kNone;
  }
}

int nav_button_at_point(NSRect bounds, NSPoint p) {
  for (int i = 0; i < kViewportBtnCount; ++i)
    if (NSPointInRect(p, nav_button_rect(bounds, i))) return i;
  return -1;
}

unsigned nav_modifier_bits(NSEvent* event) {
  const NSEventModifierFlags f =
      event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
  unsigned m = 0;
  if (f & NSEventModifierFlagShift) m |= tetopath::kNavShift;
  if (f & NSEventModifierFlagOption) m |= tetopath::kNavOption;
  if (f & NSEventModifierFlagControl) m |= tetopath::kNavControl;
  if (f & NSEventModifierFlagCommand) m |= tetopath::kNavCommand;
  return m;
}

bool perform_navigation_command(AppState* state, tetopath::NavAction action,
                                double u, double v, std::string* err) {
  if (!state) return false;
  bool ok = false;
  switch (action) {
    case tetopath::NavAction::kFrameAll:
      sync_navigation(state, true);
      ok = state->viewport.frame_all();
      break;
    case tetopath::NavAction::kFrameSelected:
      sync_navigation(state, true);
      ok = state->viewport.frame_selected();
      break;
    case tetopath::NavAction::kCenterCursor:
      sync_navigation(state, false);
      ok = state->viewport.center_under_cursor(u, v);
      break;
    case tetopath::NavAction::kZoomIn:
      ok = state->viewport.zoom_step(1);
      break;
    case tetopath::NavAction::kZoomOut:
      ok = state->viewport.zoom_step(-1);
      break;
    case tetopath::NavAction::kRestoreHorizon:
      ok = state->viewport.restore_horizon();
      break;
    case tetopath::NavAction::kToggleSpin:
      state->viewport.toggle_spin();
      ok = true;
      break;
    case tetopath::NavAction::kToggleProjection:
      state->viewport.toggle_projection();
      ok = true;
      break;
    case tetopath::NavAction::kResetView:
      sync_navigation(state, false);
      ok = state->viewport.reset_view(state->scene);
      break;
    case tetopath::NavAction::kApplyView:
      sync_navigation(state, false);
      ok = state->viewport.apply_view(&state->scene, err);
      if (ok) state->viewport.reset_view(state->scene);
      break;
    default:
      return false;
  }
  if (ok) {
    if (action == tetopath::NavAction::kZoomIn ||
        action == tetopath::NavAction::kZoomOut)
      mark_navigation_debounced(state);
    else
      mark_navigation(state, true);
  } else if (err && err->empty()) {
    *err = "The current view cannot perform that action.";
  }
  return ok;
}

double point_segment_distance(NSPoint p, NSPoint a, NSPoint b) {
  const double dx = b.x - a.x, dy = b.y - a.y;
  const double len2 = dx * dx + dy * dy;
  double t = len2 > 1e-12 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2 : 0.0;
  t = std::max(0.0, std::min(1.0, t));
  return std::hypot(p.x - (a.x + dx * t), p.y - (a.y + dy * t));
}

bool point_in_quad(NSPoint p, NSPoint a, NSPoint b, NSPoint c, NSPoint d) {
  // Convex quad: same side of every edge.
  auto cross2 = [](NSPoint o, NSPoint u, NSPoint v) {
    return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x);
  };
  const double c1 = cross2(a, b, p), c2 = cross2(b, c, p);
  const double c3 = cross2(c, d, p), c4 = cross2(d, a, p);
  const bool any_pos = c1 > 0 || c2 > 0 || c3 > 0 || c4 > 0;
  const bool any_neg = c1 < 0 || c2 < 0 || c3 < 0 || c4 < 0;
  return !(any_pos && any_neg);
}

bool navigation_button_action(AppState* state, int button, std::string* err) {
  if (!state || button < 0 || button >= kNavBtnCount) return false;
  sync_navigation(state, false);
  // Orbit/Pan/Zoom are modal drag tools. Clicking the active tool returns to
  // Select. They are pure UI state: no camera change and no render restart.
  if (button == kNavBtnOrbit || button == kNavBtnPan || button == kNavBtnZoom) {
    const int tool = nav_tool_for_button(button);
    state->nav_tool = state->nav_tool == tool ? kNavToolSelect : tool;
    if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
    return true;
  }
  switch (button) {
    case kNavBtnFrame:
      return perform_navigation_command(state, tetopath::NavAction::kFrameAll,
                                        0.5, 0.5, err);
    case kNavBtnSelected:
      return perform_navigation_command(
          state, tetopath::NavAction::kFrameSelected, 0.5, 0.5, err);
    case kNavBtnProjection:
      return perform_navigation_command(
          state, tetopath::NavAction::kToggleProjection, 0.5, 0.5, err);
    case kNavBtnReset:
      return perform_navigation_command(state, tetopath::NavAction::kResetView,
                                        0.5, 0.5, err);
    case kNavBtnApply:
      return perform_navigation_command(state, tetopath::NavAction::kApplyView,
                                        0.5, 0.5, err);
    case kNavBtnSpin:
      return perform_navigation_command(state, tetopath::NavAction::kToggleSpin,
                                        0.5, 0.5, err);
    case kNavBtnFront:
      state->viewport.set_standard_view(tetopath::StandardView::kFront);
      break;
    case kNavBtnBack:
      state->viewport.set_standard_view(tetopath::StandardView::kBack);
      break;
    case kNavBtnLeft:
      state->viewport.set_standard_view(tetopath::StandardView::kLeft);
      break;
    case kNavBtnRight:
      state->viewport.set_standard_view(tetopath::StandardView::kRight);
      break;
    case kNavBtnTop:
      state->viewport.set_standard_view(tetopath::StandardView::kTop);
      break;
    case kNavBtnBottom:
      state->viewport.set_standard_view(tetopath::StandardView::kBottom);
      break;
    case kNavBtnIso:
      state->viewport.set_standard_view(tetopath::StandardView::kIsometric);
      break;
    default:
      return false;
  }
  // A standard view is still a camera change, so it refines like any command.
  mark_navigation(state, true);
  return true;
}

}  // namespace

@interface RenderView : NSView {
  NSPoint nav_down_;
  NSPoint nav_last_;
  NSPoint plain_down_;
  NSTimeInterval nav_last_time_;
  unsigned nav_mods_;
  unsigned plain_mods_;
  tetopath::NavAction nav_action_;
  bool nav_active_;
  bool plain_click_;
  bool plain_moved_;
  // Lighting gizmo drag: the document is edited in place, so the marker drag
  // is a normal lighting edit that the supervisor restarts through the live
  // path. One gesture is one undo step.
  bool light_drag_active_;
  bool light_drag_moved_;
  int light_drag_mode_;  // 0 move, 1 aim, 2 rotate, 3 scale
  uint64_t light_drag_id_;
  NSPoint light_drag_start_;
  tetopath::Vec3 light_drag_position_;
  tetopath::Vec3 light_drag_direction_;
  tetopath::Vec3 light_drag_right_;
  tetopath::Vec3 light_drag_up_;
  double light_drag_depth_;
  double light_drag_scale_;
  // Modeling: the hover point keeps the last cursor position inside the image
  // so toolbar/menu pivot commands act on the mesh the artist was inspecting.
  NSTrackingArea* tracking_;
  NSPoint hover_;
  bool hover_valid_;
  bool transform_drag_moved_;
  int toolbar_hover_;
  NSMutableArray<NSNumber*>* tooltip_tags_;
}
- (void)syncViewportMetrics;
- (BOOL)cursorUV:(double*)u v:(double*)v;
- (BOOL)hoverUV:(double*)u v:(double*)v;
- (void)performModelingCommand:(NSInteger)tag;
- (void)performModelingButton:(int)button;
- (tetopath::Vec3)modelingPivot;
- (double)modelingGizmoLength;
- (BOOL)projectWorld:(const tetopath::Vec3&)p
                 rect:(NSRect)r
               aspect:(double)aspect
               point:(NSPoint*)out;
- (tetopath::TransformAxis)gizmoAxisAtPoint:(NSPoint)p;
- (void)beginTransformAtPoint:(NSPoint)p axis:(tetopath::TransformAxis)axis;
- (void)dragTransformToPoint:(NSPoint)p shift:(BOOL)shift;
- (void)finishTransform:(BOOL)commit;
- (void)drawModelingGizmo;
- (void)drawModelingHud;
// Scene/mesh file drop (docs/design/32 §4). The app owns the existing import
// policy; the view only validates the drop and hands one file URL over.
@property(nonatomic, copy) void (^sceneDropHandler)(NSURL* url);
@end

@implementation RenderView
- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (self) {
    toolbar_hover_ = -1;
    tooltip_tags_ = [NSMutableArray array];
    [self registerForDraggedTypes:@[ kLibraryEntryPasteboardType,
                                    NSPasteboardTypeFileURL ]];
  }
  return self;
}

- (BOOL)acceptsFirstResponder { return YES; }

- (BOOL)isOpaque { return YES; }

- (BOOL)isFlipped { return NO; }

- (NSRect)imageRect {
  NSRect b = self.bounds;
  // Reserve the toolbar and the navigation status band; the render should be
  // framed by the chrome, never hidden underneath it.
  const CGFloat top = toolbar_height_for_width(b.size.width);
  NSRect content = NSMakeRect(0.0, kStatusBarHeight, b.size.width,
                              std::max(0.0, b.size.height - top - kStatusBarHeight));
  int w = 0, h = 0;
  if (g_state) {
    std::lock_guard<std::mutex> lock(g_state->mu);
    w = g_state->w;
    h = g_state->h;
  }
  if (w <= 0 || h <= 0) return content;
  const double scale = std::min(content.size.width / w, content.size.height / h);
  return NSMakeRect(content.origin.x + (content.size.width - w * scale) * 0.5,
                    content.origin.y + (content.size.height - h * scale) * 0.5,
                    w * scale, h * scale);
}

- (double)imageAspect {
  int w = 0, h = 0;
  if (g_state) {
    std::lock_guard<std::mutex> lock(g_state->mu);
    w = g_state->w;
    h = g_state->h;
  }
  if (w > 0 && h > 0) return double(w) / double(h);
  NSRect b = self.bounds;
  return b.size.height > 0 ? b.size.width / b.size.height : 4.0 / 3.0;
}

- (void)syncViewportMetrics {
  if (g_state) sync_navigation(g_state, false);
}

- (BOOL)uvForPoint:(NSPoint)p u:(double*)u v:(double*)v {
  NSRect r = [self imageRect];
  if (r.size.width <= 0.0 || r.size.height <= 0.0) return NO;
  double uu = (p.x - r.origin.x) / r.size.width;
  double vv = (p.y - r.origin.y) / r.size.height;
  uu = std::max(0.0, std::min(1.0, uu));
  vv = std::max(0.0, std::min(1.0, vv));
  if (u) *u = uu;
  if (v) *v = vv;
  return YES;
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (tracking_) [self removeTrackingArea:tracking_];
  tracking_ = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                   NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
             owner:self
          userInfo:nil];
  [self addTrackingArea:tracking_];

  // Tooltips are rebuilt whenever the split view changes the viewport width so
  // they follow wrapped groups instead of describing stale button rectangles.
  for (NSNumber* tag in tooltip_tags_) [self removeToolTip:tag.integerValue];
  [tooltip_tags_ removeAllObjects];
  const ToolbarLayout layout = viewport_toolbar_layout(self.bounds.size.width);
  for (int i = 0; i < kViewportBtnCount; ++i) {
    const NSToolTipTag tag =
        [self addToolTipRect:layout.buttons[i]
                       owner:self
                    userData:reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1))];
    if (tag != 0) [tooltip_tags_ addObject:@(tag)];
  }
}

- (NSString*)view:(NSView*)view
    stringForToolTip:(NSToolTipTag)tag
               point:(NSPoint)point
            userData:(void*)data {
  (void)view;
  (void)tag;
  (void)point;
  const int index = static_cast<int>(reinterpret_cast<uintptr_t>(data)) - 1;
  if (index < 0 || index >= kViewportBtnCount) return nil;
  return nav_button_tooltip(index);
}

- (void)mouseMoved:(NSEvent*)event {
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  const CGFloat bar = toolbar_height_for_width(self.bounds.size.width);
  // Keep the last point that was over the image, not over the toolbar strip.
  if (p.y <= self.bounds.size.height - bar) {
    hover_ = p;
    hover_valid_ = true;
  }
  const int button = nav_button_at_point(self.bounds, p);
  if (button != toolbar_hover_) {
    toolbar_hover_ = button;
    [self setNeedsDisplay:YES];
  }
}

- (void)mouseExited:(NSEvent*)event {
  (void)event;
  if (toolbar_hover_ != -1) {
    toolbar_hover_ = -1;
    [self setNeedsDisplay:YES];
  }
}

- (BOOL)cursorUV:(double*)u v:(double*)v {
  const NSPoint p =
      [self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil];
  return [self uvForPoint:p u:u v:v];
}

- (BOOL)hoverUV:(double*)u v:(double*)v {
  NSPoint p;
  if (hover_valid_ &&
      hover_.y <= self.bounds.size.height -
                      toolbar_height_for_width(self.bounds.size.width)) {
    p = hover_;
  } else {
    p = self.bounds.size.width > 0 && self.bounds.size.height > 0
            ? NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds))
            : NSZeroPoint;
  }
  return [self uvForPoint:p u:u v:v];
}

// ── modeling commands (toolbar, menu, keys) ────────────────────────────────
- (void)setFocusFeedback:(NSString*)text error:(BOOL)error {
  if (!g_state) return;
  g_state->focus_feedback = text.UTF8String ?: "";
  g_state->focus_feedback_error = error;
  g_state->focus_feedback_until = [NSDate timeIntervalSinceReferenceDate] + 1.8;
  [self setNeedsDisplay:YES];
}

- (void)performModelingCommand:(NSInteger)tag {
  if (!g_state) return;
  AppState* s = g_state;
  double u = 0.5, v = 0.5;
  const bool has_hover = [self hoverUV:&u v:&v];
  switch (tag) {
    case kModelCmdSetPivot: {
      tetopath::ViewportPick hit;
      if (has_hover && s->viewport.set_pivot_from_surface(u, v, &hit)) {
        [self setFocusFeedback:[NSString stringWithFormat:@"Pivot set on surface  %.3f, %.3f, %.3f",
                                                        hit.point.x, hit.point.y,
                                                        hit.point.z]
                         error:NO];
      } else {
        [self setFocusFeedback:@"No surface under the cursor — pivot unchanged"
                         error:YES];
      }
      break;
    }
    case kModelCmdFocusSelection:
      if (s->viewport.focus_selection()) {
        const tetopath::Vec3 p = s->viewport.pivot();
        [self setFocusFeedback:[NSString stringWithFormat:@"Pivot on selection  %.3f, %.3f, %.3f",
                                                        p.x, p.y, p.z]
                         error:NO];
      } else {
        [self setFocusFeedback:@"Nothing selected — pivot unchanged" error:YES];
      }
      break;
    case kModelCmdApproach:
      if (s->viewport.approach_pivot(s->modeling.focus_distance,
                                      s->modeling.min_focus_distance)) {
        mark_navigation(s, true);
      } else {
        [self setFocusFeedback:@"No pivot to move closer to" error:YES];
      }
      break;
    case kModelCmdAlignSurface:
      if (has_hover && s->viewport.align_view_to_surface(
                           u, v, s->modeling.focus_distance,
                           s->modeling.min_focus_distance)) {
        mark_navigation(s, true);
        [self setFocusFeedback:@"View aligned to the surface" error:NO];
      } else {
        [self setFocusFeedback:@"No surface under the cursor — view unchanged"
                         error:YES];
      }
      break;
    case kModelCmdResetPivot:
      s->viewport.clear_pivot();
      [self setFocusFeedback:@"Pivot reset to the view target" error:NO];
      break;
    case kModelCmdToggleMarker:
      s->modeling.show_pivot_marker = !s->modeling.show_pivot_marker;
      save_modeling_preferences(s);
      break;
    case kModelCmdSurfaceFocus:
      s->surface_focus_tool = !s->surface_focus_tool;
      s->nav_tool = kNavToolSelect;
      [self setFocusFeedback:s->surface_focus_tool
                                 ? @"Surface focus: click a mesh to set the pivot"
                                 : @"Surface focus off"
                          error:NO];
      break;
    case kModelCmdToggleSnap:
      s->modeling.snap_enabled = !s->modeling.snap_enabled;
      save_modeling_preferences(s);
      break;
    case kModelCmdMove:
    case kModelCmdRotate:
    case kModelCmdScale: {
      const tetopath::TransformMode mode =
          tag == kModelCmdMove
              ? tetopath::TransformMode::kMove
              : (tag == kModelCmdRotate ? tetopath::TransformMode::kRotate
                                        : tetopath::TransformMode::kScale);
      s->transform_mode = s->transform_mode == mode
                              ? tetopath::TransformMode::kNone
                              : mode;
      if (s->transform_mode != tetopath::TransformMode::kNone)
        s->surface_focus_tool = false;
      break;
    }
    case kModelCmdObject:
    case kModelCmdVertex:
    case kModelCmdEdge:
    case kModelCmdFace: {
      const tetopath::SelectionMode mode =
          tag == kModelCmdObject
              ? tetopath::SelectionMode::kObject
              : (tag == kModelCmdVertex
                     ? tetopath::SelectionMode::kVertex
                     : (tag == kModelCmdEdge ? tetopath::SelectionMode::kEdge
                                             : tetopath::SelectionMode::kFace));
      s->viewport.set_selection_mode(mode);
      s->modeling.selection_mode = mode;
      if (!s->modeling.pivot_persist) s->viewport.clear_pivot();
      save_modeling_preferences(s);
      break;
    }
    case kModelCmdPreferences:
      [NSApp sendAction:@selector(showModelingPreferences:) to:nil from:self];
      break;
    default:
      break;
  }
  [self setNeedsDisplay:YES];
}

- (void)performModelingButton:(int)button {
  switch (button) {
    case kModelBtnMove: [self performModelingCommand:kModelCmdMove]; break;
    case kModelBtnRotate: [self performModelingCommand:kModelCmdRotate]; break;
    case kModelBtnScale: [self performModelingCommand:kModelCmdScale]; break;
    case kModelBtnObject: [self performModelingCommand:kModelCmdObject]; break;
    case kModelBtnVertex: [self performModelingCommand:kModelCmdVertex]; break;
    case kModelBtnEdge: [self performModelingCommand:kModelCmdEdge]; break;
    case kModelBtnFace: [self performModelingCommand:kModelCmdFace]; break;
    case kModelBtnSnap: [self performModelingCommand:kModelCmdToggleSnap]; break;
    case kModelBtnSetPivot:
      [self performModelingCommand:kModelCmdSetPivot];
      break;
    case kModelBtnPivotSelection:
    case kModelBtnFocusSelection:
      [self performModelingCommand:kModelCmdFocusSelection];
      break;
    case kModelBtnResetPivot:
      [self performModelingCommand:kModelCmdResetPivot];
      break;
    case kModelBtnMarker:
      [self performModelingCommand:kModelCmdToggleMarker];
      break;
    case kModelBtnSurfaceFocus:
      [self performModelingCommand:kModelCmdSurfaceFocus];
      break;
    case kModelBtnApproach:
      [self performModelingCommand:kModelCmdApproach];
      break;
    default:
      break;
  }
}

- (void)beginNavigation:(tetopath::NavAction)action
                  point:(NSPoint)p
              modifiers:(unsigned)mods {
  if (!g_state) return;
  double u = 0.5, v = 0.5;
  if (![self uvForPoint:p u:&u v:&v]) return;
  if (!g_state->viewport.begin_navigation(action, u, v)) return;
  nav_active_ = true;
  nav_action_ = action;
  nav_mods_ = mods;
  nav_down_ = nav_last_ = p;
  nav_last_time_ = [NSDate timeIntervalSinceReferenceDate];
  plain_click_ = false;
}

- (void)dragNavigationTo:(NSPoint)p {
  if (!g_state || !nav_active_) return;
  double u = 0.5, v = 0.5;
  if (![self uvForPoint:p u:&u v:&v]) return;
  const double now = [NSDate timeIntervalSinceReferenceDate];
  double dt = now - nav_last_time_;
  nav_last_time_ = now;
  if (!(dt > 0.0) || dt > 0.5) dt = 1.0 / 60.0;
  nav_last_ = p;
  if (g_state->viewport.drag_navigation(u, v, dt)) mark_navigation(g_state, false);
}

- (void)finishNavigationAt:(NSPoint)p {
  if (!g_state || !nav_active_) return;
  double u = 0.5, v = 0.5;
  [self uvForPoint:p u:&u v:&v];
  const bool moved = g_state->viewport.drag_moved();
  const tetopath::NavAction action = nav_action_;
  g_state->viewport.end_navigation();
  // An Option-click that never crossed the drag threshold sets an explicit
  // pivot instead of selecting. This keeps navigation modifiers authoritative.
  // A tool drag (Orbit with no modifier) never changes the pivot on a click.
  if (!moved && action == tetopath::NavAction::kTrackball &&
      (nav_mods_ & tetopath::kNavOption))
    g_state->viewport.set_pivot_at(u, v);
  nav_active_ = false;
  mark_navigation(g_state, true);
}

// ── modeling transform gesture ─────────────────────────────────────────────
- (tetopath::Vec3)modelingPivot {
  const tetopath::ViewportSession& vp = g_state->viewport;
  if (vp.selection().empty()) return vp.pivot();
  if (vp.selection().size() == 1) {
    const tetopath::ViewObject* o = vp.geometry().object(vp.selection().front());
    if (o) return o->origin;
  }
  tetopath::Vec3 center;
  if (vp.geometry().bounds_for(vp.selection(), &center, nullptr)) return center;
  return vp.pivot();
}

- (double)modelingGizmoLength {
  const tetopath::Vec3 pivot = [self modelingPivot];
  const double dist = (pivot - g_state->viewport.camera().position).len();
  return std::max(1e-3, dist * 0.16);
}

- (BOOL)projectWorld:(const tetopath::Vec3&)p
                 rect:(NSRect)r
               aspect:(double)aspect
               point:(NSPoint*)out {
  double u = 0.0, v = 0.0;
  if (!g_state->viewport.camera().project(p, aspect, &u, &v)) return NO;
  if (out)
    *out = NSMakePoint(r.origin.x + u * r.size.width,
                       r.origin.y + v * r.size.height);
  return YES;
}

- (tetopath::TransformAxis)gizmoAxisAtPoint:(NSPoint)p {
  if (!g_state || g_state->transform_mode == tetopath::TransformMode::kNone)
    return tetopath::TransformAxis::kNone;
  if (g_state->viewport.selection().empty())
    return tetopath::TransformAxis::kNone;
  const NSRect r = [self imageRect];
  const double aspect = [self imageAspect];
  if (r.size.width < 8.0 || r.size.height < 8.0)
    return tetopath::TransformAxis::kNone;
  const tetopath::Vec3 pivot = [self modelingPivot];
  const double len = [self modelingGizmoLength];
  NSPoint center;
  if (![self projectWorld:pivot rect:r aspect:aspect point:&center])
    return tetopath::TransformAxis::kNone;

  if (g_state->transform_mode == tetopath::TransformMode::kRotate) {
    struct Ring {
      tetopath::Vec3 a, b;
      tetopath::TransformAxis axis;
    } rings[3] = {{{0, 1, 0}, {0, 0, 1}, tetopath::TransformAxis::kX},
                  {{0, 0, 1}, {1, 0, 0}, tetopath::TransformAxis::kY},
                  {{1, 0, 0}, {0, 1, 0}, tetopath::TransformAxis::kZ}};
    double best = 7.0;
    tetopath::TransformAxis hit = tetopath::TransformAxis::kNone;
    for (const Ring& ring : rings) {
      NSPoint prev;
      bool have_prev = false;
      for (int i = 0; i <= 48; ++i) {
        const double t =
            2.0 * 3.14159265358979323846 * double(i) / 48.0;
        const tetopath::Vec3 p3 =
            pivot + ring.a * (std::cos(t) * len) + ring.b * (std::sin(t) * len);
        NSPoint cur;
        if (![self projectWorld:p3 rect:r aspect:aspect point:&cur]) {
          have_prev = false;
          continue;
        }
        if (have_prev) {
          const double d = point_segment_distance(p, prev, cur);
          if (d < best) {
            best = d;
            hit = ring.axis;
          }
        }
        prev = cur;
        have_prev = true;
      }
    }
    return hit;
  }

  // Move/scale axes.
  const tetopath::Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  const tetopath::TransformAxis axis_ids[3] = {tetopath::TransformAxis::kX,
                                               tetopath::TransformAxis::kY,
                                               tetopath::TransformAxis::kZ};
  double best = 8.0;
  tetopath::TransformAxis hit = tetopath::TransformAxis::kNone;
  for (int i = 0; i < 3; ++i) {
    NSPoint tip;
    if (![self projectWorld:pivot + axes[i] * len rect:r aspect:aspect
                      point:&tip])
      continue;
    const double d = point_segment_distance(p, center, tip);
    if (d < best) {
      best = d;
      hit = axis_ids[i];
    }
  }
  if (hit != tetopath::TransformAxis::kNone) return hit;

  if (g_state->transform_mode == tetopath::TransformMode::kScale) {
    if (std::hypot(p.x - center.x, p.y - center.y) < 13.0)
      return tetopath::TransformAxis::kNone;  // uniform: caller uses kNone
    return tetopath::TransformAxis::kNone;
  }

  // Plane handles sit between the axes at 40% of the gizmo length.
  struct PlaneHandle {
    tetopath::Vec3 a, b;
    tetopath::TransformAxis axis;
  } planes[3] = {{{1, 0, 0}, {0, 1, 0}, tetopath::TransformAxis::kXY},
                 {{0, 1, 0}, {0, 0, 1}, tetopath::TransformAxis::kYZ},
                 {{1, 0, 0}, {0, 0, 1}, tetopath::TransformAxis::kXZ}};
  NSPoint o, a, b, ab;
  for (const PlaneHandle& plane : planes) {
    const tetopath::Vec3 scale = plane.a * (len * 0.38) + plane.b * (len * 0.38);
    if (![self projectWorld:pivot + plane.a * (len * 0.38) rect:r aspect:aspect
                      point:&a] ||
        ![self projectWorld:pivot + plane.b * (len * 0.38) rect:r aspect:aspect
                      point:&b] ||
        ![self projectWorld:pivot + scale rect:r aspect:aspect point:&ab] ||
        ![self projectWorld:pivot rect:r aspect:aspect point:&o])
      continue;
    if (point_in_quad(p, o, a, ab, b)) return plane.axis;
  }
  return tetopath::TransformAxis::kNone;
}

- (void)beginTransformAtPoint:(NSPoint)p axis:(tetopath::TransformAxis)axis {
  if (!g_state) return;
  AppState* s = g_state;
  if (s->transform_mode == tetopath::TransformMode::kNone) return;
  if (s->viewport.selection().empty()) {
    [self setFocusFeedback:@"Select a mesh before transforming" error:YES];
    return;
  }
  double u = 0.5, v = 0.5;
  if (![self uvForPoint:p u:&u v:&v]) return;
  sync_navigation(s, false);
  tetopath::TransformAxis use = axis;
  if (s->transform_mode == tetopath::TransformMode::kScale &&
      use == tetopath::TransformAxis::kNone) {
    // Center handle / any unhandled click on the scale tool: uniform.
    use = tetopath::TransformAxis::kNone;
  }
  if (!s->transform.begin(&s->scene, s->viewport.geometry(),
                          s->viewport.selection(), s->transform_mode, use,
                          s->viewport.camera(), s->viewport.aspect(), u, v,
                          s->modeling)) {
    [self setFocusFeedback:@"This object cannot use that transform" error:YES];
    return;
  }
  transform_drag_moved_ = false;
  s->surface_focus_tool = false;
  [self setNeedsDisplay:YES];
}

- (void)dragTransformToPoint:(NSPoint)p shift:(BOOL)shift {
  if (!g_state || !g_state->transform.active()) return;
  double u = 0.5, v = 0.5;
  if (![self uvForPoint:p u:&u v:&v]) return;
  AppState* s = g_state;
  sync_navigation(s, false);
  if (s->transform.update(&s->scene, s->viewport.geometry(),
                          s->viewport.camera(), s->viewport.aspect(), u, v,
                          shift != NO, s->viewport.pivot())) {
    transform_drag_moved_ = true;
    [self setNeedsDisplay:YES];
  }
}

- (void)finishTransform:(BOOL)commit {
  if (!g_state || !g_state->transform.active()) return;
  AppState* s = g_state;
  if (!commit) {
    s->transform.cancel(&s->scene);
    [self setFocusFeedback:@"Transform cancelled" error:NO];
    sync_navigation(s, true);
    if (g_view) [g_view setNeedsDisplay:YES];
    if (s->live) start_render(s, "modeling cancel");
    return;
  }
  const bool moved = s->transform.confirm(&s->scene);
  if (!moved) {
    s->transform = tetopath::TransformSession{};
    [self setNeedsDisplay:YES];
    return;
  }
  const tetopath::TransformReadout readout = s->transform.readout();
  modeling_commit(s, "modeling");
  if (readout.mode == tetopath::TransformMode::kMove) {
    [self setFocusFeedback:[NSString stringWithFormat:@"Moved %@  %.3f, %.3f, %.3f",
                                                      ns(tetopath::transform_axis_label(readout.axis)),
                                                      readout.delta.x, readout.delta.y,
                                                      readout.delta.z]
                     error:NO];
  } else if (readout.mode == tetopath::TransformMode::kRotate) {
    [self setFocusFeedback:[NSString stringWithFormat:@"Rotated %@  %.1f°",
                                                      ns(tetopath::transform_axis_label(readout.axis)),
                                                      readout.angle_deg]
                     error:NO];
  } else if (readout.mode == tetopath::TransformMode::kScale) {
    [self setFocusFeedback:[NSString stringWithFormat:@"Scaled %@  %.3f×",
                                                      ns(tetopath::transform_axis_label(readout.axis)),
                                                      readout.scale_factor]
                     error:NO];
  }
}

- (void)drawNavigationGridInRect:(NSRect)r aspect:(double)aspect {
  const tetopath::ViewCamera& cam = g_state->viewport.camera();
  auto project = [&](const tetopath::Vec3& p, NSPoint* out) {
    double u = 0.0, v = 0.0;
    if (!cam.project(p, aspect, &u, &v)) return false;
    out->x = r.origin.x + u * r.size.width;
    out->y = r.origin.y + v * r.size.height;
    return true;
  };
  NSBezierPath* grid = [NSBezierPath bezierPath];
  grid.lineWidth = 1.0;
  for (int i = -10; i <= 10; ++i) {
    if (i == 0) continue;
    NSPoint a, b;
    if (project({double(i), 0, -10}, &a) && project({double(i), 0, 10}, &b)) {
      [grid moveToPoint:a];
      [grid lineToPoint:b];
    }
    if (project({-10, 0, double(i)}, &a) && project({10, 0, double(i)}, &b)) {
      [grid moveToPoint:a];
      [grid lineToPoint:b];
    }
  }
  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.10] setStroke];
  [grid stroke];

  NSBezierPath* x_axis = [NSBezierPath bezierPath];
  NSBezierPath* z_axis = [NSBezierPath bezierPath];
  NSPoint a, b;
  if (project({-10, 0, 0}, &a) && project({10, 0, 0}, &b)) {
    [x_axis moveToPoint:a];
    [x_axis lineToPoint:b];
  }
  if (project({0, 0, -10}, &a) && project({0, 0, 10}, &b)) {
    [z_axis moveToPoint:a];
    [z_axis lineToPoint:b];
  }
  [[NSColor colorWithCalibratedRed:0.85 green:0.28 blue:0.28 alpha:0.38] setStroke];
  [x_axis stroke];
  [[NSColor colorWithCalibratedRed:0.30 green:0.48 blue:0.90 alpha:0.38] setStroke];
  [z_axis stroke];
}

- (void)drawSelectionInRect:(NSRect)r aspect:(double)aspect {
  const tetopath::ViewportGeometry& geometry = g_state->viewport.geometry();
  const tetopath::ViewCamera& cam = g_state->viewport.camera();

  if (!g_state->viewport.has_component_selection()) {
    if (g_state->viewport.selection().empty()) return;
    NSBezierPath* path = [NSBezierPath bezierPath];
    path.lineWidth = 1.25;
    for (uint64_t id : g_state->viewport.selection()) {
      const tetopath::ViewObject* o = geometry.object(id);
      if (!o || !o->bounded) continue;
      NSPoint corners[8];
      bool visible = true;
      for (int i = 0; i < 8 && visible; ++i) {
        const tetopath::Vec3 p{(i & 1) ? o->hi.x : o->lo.x,
                               (i & 2) ? o->hi.y : o->lo.y,
                               (i & 4) ? o->hi.z : o->lo.z};
        double u = 0.0, v = 0.0;
        if (!cam.project(p, aspect, &u, &v)) {
          visible = false;
          break;
        }
        corners[i] = NSMakePoint(r.origin.x + u * r.size.width,
                                 r.origin.y + v * r.size.height);
      }
      if (!visible) continue;
      for (int i = 0; i < 8; ++i) {
        for (int j = i + 1; j < 8; ++j) {
          if (__builtin_popcount(unsigned(i ^ j)) != 1) continue;
          [path moveToPoint:corners[i]];
          [path lineToPoint:corners[j]];
        }
      }
    }
    [[NSColor colorWithCalibratedRed:0.35 green:0.95 blue:0.95 alpha:0.9]
        setStroke];
    [path stroke];
    return;
  }

  // Component selection: vertices are welded positions, edges are shared
  // triangle edges, faces are baked triangles. Nothing here invents a polygon.
  const auto& components = g_state->viewport.component_selection();
  const auto& meshes = geometry.component_meshes();
  const NSColor* color =
      [NSColor colorWithCalibratedRed:1.0 green:0.62 blue:0.18 alpha:0.95];
  auto project = [&](const tetopath::Vec3& p, NSPoint* out) {
    double u = 0.0, v = 0.0;
    if (!cam.project(p, aspect, &u, &v)) return false;
    *out = NSMakePoint(r.origin.x + u * r.size.width,
                       r.origin.y + v * r.size.height);
    return true;
  };
  [color setStroke];
  [color setFill];
  for (const tetopath::ComponentSelection& pick : components) {
    const tetopath::MeshComponents* mesh = nullptr;
    for (const tetopath::MeshComponents& candidate : meshes)
      if (candidate.item_id == pick.item_id) {
        mesh = &candidate;
        break;
      }
    if (!mesh || pick.component < 0) continue;
    const size_t index = static_cast<size_t>(pick.component);
    if (pick.mode == tetopath::SelectionMode::kVertex) {
      if (index >= mesh->vertices.size()) continue;
      NSPoint p;
      if (!project(mesh->vertices[index], &p)) continue;
      NSBezierPath* dot = [NSBezierPath
          bezierPathWithOvalInRect:NSMakeRect(p.x - 4, p.y - 4, 8, 8)];
      dot.lineWidth = 1.5;
      [dot fill];
      [[NSColor colorWithCalibratedWhite:0.05 alpha:0.9] setStroke];
      [dot stroke];
      [color setStroke];
    } else if (pick.mode == tetopath::SelectionMode::kEdge) {
      if (index >= mesh->edges.size()) continue;
      const tetopath::MeshComponentEdge& edge = mesh->edges[index];
      if (edge.a < 0 || edge.b < 0 ||
          size_t(edge.a) >= mesh->vertices.size() ||
          size_t(edge.b) >= mesh->vertices.size())
        continue;
      NSPoint a, b;
      if (!project(mesh->vertices[size_t(edge.a)], &a) ||
          !project(mesh->vertices[size_t(edge.b)], &b))
        continue;
      NSBezierPath* line = [NSBezierPath bezierPath];
      [line moveToPoint:a];
      [line lineToPoint:b];
      line.lineWidth = 2.5;
      [line stroke];
    } else if (pick.mode == tetopath::SelectionMode::kFace) {
      if (index >= mesh->faces.size()) continue;
      const tetopath::MeshComponentFace& face = mesh->faces[index];
      if (face.a < 0 || face.b < 0 || face.c < 0 ||
          size_t(face.a) >= mesh->vertices.size() ||
          size_t(face.b) >= mesh->vertices.size() ||
          size_t(face.c) >= mesh->vertices.size())
        continue;
      NSPoint a, b, c;
      if (!project(mesh->vertices[size_t(face.a)], &a) ||
          !project(mesh->vertices[size_t(face.b)], &b) ||
          !project(mesh->vertices[size_t(face.c)], &c))
        continue;
      NSBezierPath* tri = [NSBezierPath bezierPath];
      [tri moveToPoint:a];
      [tri lineToPoint:b];
      [tri lineToPoint:c];
      [tri closePath];
      [[color colorWithAlphaComponent:0.28] setFill];
      [tri fill];
      [color setStroke];
      tri.lineWidth = 1.6;
      [tri stroke];
    }
  }
}

- (void)drawPivotInRect:(NSRect)r aspect:(double)aspect {
  if (!g_state->viewport.has_explicit_pivot() && !g_state->viewport.navigating())
    return;
  double u = 0.0, v = 0.0;
  if (!g_state->viewport.camera().project(g_state->viewport.pivot(), aspect, &u,
                                          &v))
    return;
  const NSPoint c = NSMakePoint(r.origin.x + u * r.size.width,
                                r.origin.y + v * r.size.height);
  NSBezierPath* ring =
      [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 5, c.y - 5, 10, 10)];
  ring.lineWidth = 1.5;
  [[NSColor colorWithCalibratedRed:1.0 green:0.62 blue:0.18 alpha:0.95]
      setStroke];
  [ring stroke];
  NSBezierPath* cross = [NSBezierPath bezierPath];
  [cross moveToPoint:NSMakePoint(c.x - 9, c.y)];
  [cross lineToPoint:NSMakePoint(c.x + 9, c.y)];
  [cross moveToPoint:NSMakePoint(c.x, c.y - 9)];
  [cross lineToPoint:NSMakePoint(c.x, c.y + 9)];
  cross.lineWidth = 1.0;
  [cross stroke];
}

- (void)drawModelingGizmo {
  if (!g_state) return;
  if (g_state->transform_mode == tetopath::TransformMode::kNone &&
      !g_state->transform.active())
    return;
  if (g_state->viewport.selection().empty()) return;
  const NSRect r = [self imageRect];
  const double aspect = [self imageAspect];
  if (r.size.width < 8.0 || r.size.height < 8.0) return;

  const tetopath::Vec3 pivot = g_state->transform.active()
                                   ? g_state->transform.pivot()
                                   : [self modelingPivot];
  const double len = [self modelingGizmoLength];
  NSPoint center;
  if (![self projectWorld:pivot rect:r aspect:aspect point:&center]) return;

  const tetopath::TransformMode mode = g_state->transform_mode;
  NSColor* const colors[3] = {
      [NSColor colorWithCalibratedRed:0.95 green:0.30 blue:0.30 alpha:0.95],
      [NSColor colorWithCalibratedRed:0.35 green:0.90 blue:0.35 alpha:0.95],
      [NSColor colorWithCalibratedRed:0.35 green:0.55 blue:0.98 alpha:0.95]};
  struct AxisDef {
    tetopath::Vec3 dir;
    NSColor* color;
    const char* label;
  } axes[3] = {{{1, 0, 0}, colors[0], "X"},
               {{0, 1, 0}, colors[1], "Y"},
               {{0, 0, 1}, colors[2], "Z"}};
  NSDictionary* attrs = @{
    NSFontAttributeName: [NSFont boldSystemFontOfSize:10],
    NSForegroundColorAttributeName: [NSColor colorWithCalibratedWhite:0.96 alpha:1.0]
  };

  if (mode == tetopath::TransformMode::kRotate ||
      (g_state->transform.active() &&
       g_state->transform.mode() == tetopath::TransformMode::kRotate)) {
    struct Ring {
      tetopath::Vec3 a, b;
      NSColor* color;
    } rings[3] = {{{0, 1, 0}, {0, 0, 1}, colors[0]},
                  {{0, 0, 1}, {1, 0, 0}, colors[1]},
                  {{1, 0, 0}, {0, 1, 0}, colors[2]}};
    for (const Ring& ring : rings) {
      NSBezierPath* path = [NSBezierPath bezierPath];
      bool started = false;
      for (int i = 0; i <= 64; ++i) {
        const double t =
            2.0 * 3.14159265358979323846 * double(i) / 64.0;
        const tetopath::Vec3 p3 =
            pivot + ring.a * (std::cos(t) * len) + ring.b * (std::sin(t) * len);
        NSPoint sp;
        if (![self projectWorld:p3 rect:r aspect:aspect point:&sp]) {
          started = false;
          continue;
        }
        if (!started) {
          [path moveToPoint:sp];
          started = true;
        } else {
          [path lineToPoint:sp];
        }
      }
      path.lineWidth = 1.6;
      [ring.color setStroke];
      [path stroke];
    }
    // Free rotation around the view axis: the outer circle.
    NSBezierPath* outer =
        [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(center.x - len,
                                                          center.y - len,
                                                          len * 2, len * 2)];
    outer.lineWidth = 1.0;
    [[NSColor colorWithCalibratedWhite:0.9 alpha:0.30] setStroke];
    [outer stroke];
    return;
  }

  // Move/scale axis handles.
  for (const AxisDef& axis : axes) {
    NSPoint tip;
    if (![self projectWorld:pivot + axis.dir * len rect:r aspect:aspect
                      point:&tip])
      continue;
    NSBezierPath* line = [NSBezierPath bezierPath];
    [line moveToPoint:center];
    [line lineToPoint:tip];
    line.lineWidth = 2.0;
    [axis.color setStroke];
    [line stroke];
    if (mode == tetopath::TransformMode::kScale) {
      const CGFloat s = 4.0;
      NSRect box = NSMakeRect(tip.x - s, tip.y - s, s * 2, s * 2);
      [axis.color setFill];
      NSRectFill(box);
    } else {
      // Arrowhead.
      NSBezierPath* head = [NSBezierPath bezierPath];
      const CGFloat dx = tip.x - center.x, dy = tip.y - center.y;
      const CGFloat dl = std::max<CGFloat>(1.0, std::hypot(dx, dy));
      const CGFloat ux = dx / dl, uy = dy / dl;
      [head moveToPoint:tip];
      [head lineToPoint:NSMakePoint(tip.x - ux * 9 - uy * 4,
                                    tip.y - uy * 9 + ux * 4)];
      [head lineToPoint:NSMakePoint(tip.x - ux * 9 + uy * 4,
                                    tip.y - uy * 9 - ux * 4)];
      [head closePath];
      [axis.color setFill];
      [head fill];
    }
    NSString* label = ns(axis.label);
    NSSize size = [label sizeWithAttributes:attrs];
    [label drawAtPoint:NSMakePoint(tip.x + 5, tip.y - size.height * 0.5)
        withAttributes:attrs];
  }

  if (mode == tetopath::TransformMode::kMove) {
    struct PlaneHandle {
      tetopath::Vec3 a, b;
      NSColor* color;
    } planes[3] = {{{1, 0, 0}, {0, 1, 0}, colors[2]},
                   {{0, 1, 0}, {0, 0, 1}, colors[0]},
                   {{1, 0, 0}, {0, 0, 1}, colors[1]}};
    for (const PlaneHandle& plane : planes) {
      NSPoint o, a, b, ab;
      if (![self projectWorld:pivot rect:r aspect:aspect point:&o] ||
          ![self projectWorld:pivot + plane.a * (len * 0.38) rect:r
                        aspect:aspect
                         point:&a] ||
          ![self projectWorld:pivot + plane.b * (len * 0.38) rect:r
                        aspect:aspect
                         point:&b] ||
          ![self projectWorld:pivot + (plane.a + plane.b) * (len * 0.38)
                          rect:r
                        aspect:aspect
                         point:&ab])
        continue;
      NSBezierPath* quad = [NSBezierPath bezierPath];
      [quad moveToPoint:o];
      [quad lineToPoint:a];
      [quad lineToPoint:ab];
      [quad lineToPoint:b];
      [quad closePath];
      [plane.color setFill];
      [[plane.color colorWithAlphaComponent:0.18] setFill];
      [quad fill];
      [plane.color setStroke];
      quad.lineWidth = 1.0;
      [quad stroke];
    }
  }

  // Pivot dot.
  NSBezierPath* dot =
      [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(center.x - 3.5,
                                                        center.y - 3.5, 7, 7)];
  [[NSColor colorWithCalibratedWhite:0.98 alpha:0.95] setFill];
  [dot fill];
  if (mode == tetopath::TransformMode::kScale) {
    // Uniform-scale handle.
    [[NSColor colorWithCalibratedWhite:0.98 alpha:0.95] setStroke];
    NSBezierPath* box =
        [NSBezierPath bezierPathWithRect:NSMakeRect(center.x - 7, center.y - 7,
                                                    14, 14)];
    box.lineWidth = 1.2;
    [box stroke];
  }

  // Snap indicator: a ring at the actual target and a short label.
  const tetopath::SnapIndicator& snap = g_state->transform.snap();
  if (snap.visible) {
    NSPoint sp;
    if ([self projectWorld:snap.point rect:r aspect:aspect point:&sp]) {
      NSBezierPath* ring = [NSBezierPath
          bezierPathWithOvalInRect:NSMakeRect(sp.x - 7, sp.y - 7, 14, 14)];
      ring.lineWidth = 2.0;
      [[NSColor colorWithCalibratedRed:1.0 green:0.85 blue:0.25 alpha:0.95]
          setStroke];
      [ring stroke];
      NSString* name = ns(snap.label);
      NSDictionary* snap_attrs = @{
        NSFontAttributeName: [NSFont boldSystemFontOfSize:10],
        NSForegroundColorAttributeName:
            [NSColor colorWithCalibratedRed:1.0 green:0.85 blue:0.25 alpha:0.95]
      };
      [name drawAtPoint:NSMakePoint(sp.x + 9, sp.y + 6)
         withAttributes:snap_attrs];
    }
  }
}

- (void)drawModelingHud {
  if (!g_state) return;
  NSDictionary* attrs = @{
    NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:11
                                                         weight:NSFontWeightMedium],
    NSForegroundColorAttributeName:
        [NSColor colorWithCalibratedWhite:0.94 alpha:0.95]
  };
  const tetopath::TransformMode mode = g_state->transform_mode;
  if (mode != tetopath::TransformMode::kNone) {
    NSString* text = [NSString stringWithFormat:@"%@ · drag a handle", ns(tetopath::transform_mode_label(mode))];
    if (g_state->transform.active()) {
      const tetopath::TransformReadout& r = g_state->transform.readout();
      NSString* axis = ns(tetopath::transform_axis_label(r.axis));
      if (r.mode == tetopath::TransformMode::kMove) {
        text = [NSString stringWithFormat:@"Move %@  %.3f  %.3f  %.3f%@", axis,
                                          r.delta.x, r.delta.y, r.delta.z,
                                          r.snapped ? @"  · snapped" : @""];
      } else if (r.mode == tetopath::TransformMode::kRotate) {
        text = [NSString stringWithFormat:@"Rotate %@  %.1f°%@", axis,
                                          r.angle_deg,
                                          r.snapped ? @"  · snapped" : @""];
      } else if (r.mode == tetopath::TransformMode::kScale) {
        text = [NSString stringWithFormat:@"Scale %@  %.3f×%@", axis,
                                          r.scale_factor,
                                          r.snapped ? @"  · snapped" : @""];
      }
    }
    [text drawAtPoint:NSMakePoint(12, 44) withAttributes:attrs];
  }

  const double now = [NSDate timeIntervalSinceReferenceDate];
  if (now < g_state->focus_feedback_until && !g_state->focus_feedback.empty()) {
    NSColor* color = g_state->focus_feedback_error ? Theme::warning() : Theme::success();
    NSDictionary* f = @{
      NSFontAttributeName : Theme::bodyMedium(),
      NSForegroundColorAttributeName : color
    };
    const CGFloat top =
        self.bounds.size.height -
        toolbar_height_for_width(self.bounds.size.width) - 18.0;
    [ns(g_state->focus_feedback) drawAtPoint:NSMakePoint(12.0, top)
                              withAttributes:f];
  }
}

- (void)drawGizmoInRect:(NSRect)b {
  tetopath::Vec3 f, right, up;
  if (!g_state->viewport.camera().basis(&f, &right, &up)) return;
  const NSPoint center = NSMakePoint(b.size.width - 52.0, b.size.height - 52.0);
  const CGFloat radius = 38.0;
  NSBezierPath* disk = [NSBezierPath
      bezierPathWithOvalInRect:NSMakeRect(center.x - radius, center.y - radius,
                                          radius * 2, radius * 2)];
  [[NSColor colorWithCalibratedWhite:0.06 alpha:0.55] setFill];
  [disk fill];
  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.10] setStroke];
  disk.lineWidth = 1.0;
  [disk stroke];

  struct Axis {
    tetopath::Vec3 dir;
    NSColor* color;
    NSString* label;
  };
  Axis axes[3] = {
      {{1, 0, 0}, [NSColor colorWithCalibratedRed:0.95 green:0.32 blue:0.32 alpha:0.95], @"X"},
      {{0, 1, 0}, [NSColor colorWithCalibratedRed:0.40 green:0.90 blue:0.40 alpha:0.95], @"Y"},
      {{0, 0, 1}, [NSColor colorWithCalibratedRed:0.38 green:0.55 blue:0.98 alpha:0.95], @"Z"},
  };
  NSDictionary* attrs = @{
    NSFontAttributeName: [NSFont boldSystemFontOfSize:10],
    NSForegroundColorAttributeName: [NSColor colorWithCalibratedWhite:0.95 alpha:1.0]
  };
  for (const Axis& axis : axes) {
    const CGFloat dx = axis.dir.dot(right);
    const CGFloat dy = axis.dir.dot(up);
    const CGFloat len = std::sqrt(dx * dx + dy * dy);
    const NSPoint tip = NSMakePoint(center.x + dx * (radius - 12),
                                    center.y + dy * (radius - 12));
    if (len > 0.03) {
      NSBezierPath* line = [NSBezierPath bezierPath];
      [line moveToPoint:center];
      [line lineToPoint:tip];
      line.lineWidth = 1.4;
      [axis.color setStroke];
      [line stroke];
    }
    NSSize size = [axis.label sizeWithAttributes:attrs];
    [axis.label drawAtPoint:NSMakePoint(tip.x - size.width * 0.5,
                                        tip.y - size.height * 0.5)
             withAttributes:attrs];
  }
}

- (void)drawToolbarInRect:(NSRect)b {
  if (!g_state) return;
  const tetopath::ViewportSession& vp = g_state->viewport;
  const ToolbarLayout layout = viewport_toolbar_layout(b.size.width);

  const NSRect strip = NSMakeRect(0.0, b.size.height - layout.height,
                                  b.size.width, layout.height);
  [[NSColor colorWithCalibratedWhite:0.045 alpha:0.94] setFill];
  NSRectFill(strip);
  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.055] setFill];
  NSRectFill(NSMakeRect(0.0, strip.origin.y, b.size.width, 1.0));

  // Soft separators keep the camera, transform, selection, and modeling sets
  // distinct without adding labels to the working viewport.
  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.07] setFill];
  for (int g = 1; g < layout.visibleGroups; ++g) {
    const NSRect group = layout.groups[g];
    if (group.origin.x <= kToolbarPadLeft + 1.0) continue;
    NSRectFill(NSMakeRect(group.origin.x - kToolbarGroupGap * 0.5,
                          group.origin.y + 4.0, 1.0, group.size.height - 8.0));
  }

  for (int i = 0; i < kViewportBtnCount; ++i) {
    const NSRect r = layout.buttons[i];
    bool active = false;
    if (i == kNavBtnProjection) active = vp.camera().ortho;
    if (i == kNavBtnSpin) active = vp.spin_enabled();
    if (i == kNavBtnOrbit) active = g_state->nav_tool == kNavToolOrbit;
    if (i == kNavBtnPan) active = g_state->nav_tool == kNavToolPan;
    if (i == kNavBtnZoom) active = g_state->nav_tool == kNavToolZoom;
    if (i == kModelBtnMove)
      active = g_state->transform_mode == tetopath::TransformMode::kMove;
    if (i == kModelBtnRotate)
      active = g_state->transform_mode == tetopath::TransformMode::kRotate;
    if (i == kModelBtnScale)
      active = g_state->transform_mode == tetopath::TransformMode::kScale;
    if (i == kModelBtnObject)
      active = vp.selection_mode() == tetopath::SelectionMode::kObject;
    if (i == kModelBtnVertex)
      active = vp.selection_mode() == tetopath::SelectionMode::kVertex;
    if (i == kModelBtnEdge)
      active = vp.selection_mode() == tetopath::SelectionMode::kEdge;
    if (i == kModelBtnFace)
      active = vp.selection_mode() == tetopath::SelectionMode::kFace;
    if (i == kModelBtnSnap) active = g_state->modeling.snap_enabled;
    if (i == kModelBtnMarker) active = g_state->modeling.show_pivot_marker;
    if (i == kModelBtnSurfaceFocus) active = g_state->surface_focus_tool;

    const bool enabled = nav_button_enabled(i);
    const bool hovered = toolbar_hover_ == i;
    NSBezierPath* path = [NSBezierPath bezierPathWithRoundedRect:
        NSInsetRect(r, 0.5, 0.5) xRadius:5.0 yRadius:5.0];
    if (active) {
      [Theme::selection() setFill];
      [path fill];
      [Theme::accent() setStroke];
      path.lineWidth = 1.0;
      [path stroke];
    } else if (hovered && enabled) {
      [Theme::surfaceHover() setFill];
      [path fill];
      [Theme::borderStrong() setStroke];
      path.lineWidth = 1.0;
      [path stroke];
    } else {
      [[NSColor colorWithCalibratedWhite:1.0 alpha:0.045] setFill];
      [path fill];
    }

    NSColor* tint = !enabled ? [Theme::textTertiary() colorWithAlphaComponent:0.58]
                   : active ? Theme::accent()
                            : Theme::textSecondary();
    NSString* glyph = nav_button_glyph(i);
    if (glyph.length) {
      NSDictionary* attrs = @{
        NSFontAttributeName : [NSFont systemFontOfSize:i == kNavBtnIso ? 8.0 : 9.5
                                               weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName : tint
      };
      const NSSize size = [glyph sizeWithAttributes:attrs];
      [glyph drawAtPoint:NSMakePoint(NSMidX(r) - size.width * 0.5,
                                     NSMidY(r) - size.height * 0.5)
          withAttributes:attrs];
    } else {
      NSImage* image = toolbar_symbol_image(i, tint, 13.0);
      if (image) {
        const NSSize size = image.size;
        [image drawInRect:NSMakeRect(NSMidX(r) - size.width * 0.5,
                                     NSMidY(r) - size.height * 0.5,
                                     size.width, size.height)
                 fromRect:NSZeroRect
                operation:NSCompositingOperationSourceOver
                 fraction:1.0
           respectFlipped:YES
                    hints:nil];
      } else {
        NSString* fallback = [[ns(nav_button_label(i)) substringToIndex:1] uppercaseString];
        NSDictionary* attrs = @{
          NSFontAttributeName : [NSFont systemFontOfSize:10 weight:NSFontWeightSemibold],
          NSForegroundColorAttributeName : tint
        };
        const NSSize size = [fallback sizeWithAttributes:attrs];
        [fallback drawAtPoint:NSMakePoint(NSMidX(r) - size.width * 0.5,
                                          NSMidY(r) - size.height * 0.5)
               withAttributes:attrs];
      }
    }
  }
}

- (void)drawNavigationStatusInRect:(NSRect)b {
  if (!g_state) return;
  const tetopath::ViewportSession& vp = g_state->viewport;
  const NSRect band = NSMakeRect(0.0, 0.0, b.size.width, kStatusBarHeight);
  [[NSColor colorWithCalibratedWhite:0.045 alpha:0.82] setFill];
  NSRectFill(band);
  [[NSColor colorWithCalibratedWhite:1.0 alpha:0.05] setFill];
  NSRectFill(NSMakeRect(0.0, kStatusBarHeight - 1.0, b.size.width, 1.0));

  NSString* mode = vp.free_view() ? @"free view" : @"render camera";
  NSString* tool = @"";
  if (g_state->nav_tool == kNavToolOrbit) tool = @" · orbit tool";
  if (g_state->nav_tool == kNavToolPan) tool = @" · pan tool";
  if (g_state->nav_tool == kNavToolZoom) tool = @" · zoom tool";
  NSString* status = [NSString
      stringWithFormat:@"%@ · %@%@", mode,
                       vp.camera().ortho ? @"orthographic" : @"perspective", tool];
  if (g_state->transform_mode != tetopath::TransformMode::kNone) {
    status = [status stringByAppendingFormat:@" · %@ tool",
                       ns(tetopath::transform_mode_label(
                           g_state->transform_mode))];
  }
  if (g_state->surface_focus_tool)
    status = [status stringByAppendingString:@" · surface focus"];
  if (vp.selection_mode() != tetopath::SelectionMode::kObject) {
    status = [status stringByAppendingFormat:@" · %@ select",
                       ns(tetopath::selection_mode_label(vp.selection_mode()))];
  }

  [[Theme::accent() colorWithAlphaComponent:0.9] setFill];
  [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(13.0, 26.0, 5.0, 5.0)] fill];
  NSDictionary* status_attrs = @{
    NSFontAttributeName : Theme::captionMedium(),
    NSForegroundColorAttributeName : Theme::text()
  };
  [status drawAtPoint:NSMakePoint(23.0, 21.0) withAttributes:status_attrs];

  NSDictionary* hint_attrs = @{
    NSFontAttributeName : [NSFont systemFontOfSize:9.5],
    NSForegroundColorAttributeName : Theme::textTertiary()
  };
  NSString* hint =
      g_state->nav_tool == kNavToolSelect
          ? @"⌥ drag orbit · ⇧⌥ pan · ⌃⌥ zoom · ⌥MMB roll · ⌥RMB spin · "
            @"A frame · ⇧A selected · G centre · W/E/R transform · ⇧ snap"
          : @"drag in the viewport uses the active tool · Esc returns to select";
  if (!tetopath::scene_lights(&g_state->scene).empty()) {
    hint = [hint stringByAppendingString:
                     @" · light marker: drag move · ⌘ aim · ⇧ rotate · ⌃ scale"];
  }
  [hint drawAtPoint:NSMakePoint(12.0, 5.0) withAttributes:hint_attrs];
}

- (void)drawNavigationOverlay {
  if (!g_state) return;
  const NSRect r = [self imageRect];
  const double aspect = [self imageAspect];
  if (r.size.width > 4.0 && r.size.height > 4.0) {
    [self drawNavigationGridInRect:r aspect:aspect];
    [self drawSelectionInRect:r aspect:aspect];
    if (g_state->modeling.show_pivot_marker)
      [self drawPivotInRect:r aspect:aspect];
    [self drawModelingGizmo];
  }
  [self drawGizmoInRect:self.bounds];
  [self drawToolbarInRect:self.bounds];
  [self drawNavigationStatusInRect:self.bounds];
  [self drawModelingHud];
}

- (tetopath::Vec3)lightAnchor:(const tetopath::Item&)item {
  if (item.type == "DirectionalLight" || item.type == "SunLight")
    return g_state->viewport.pivot();
  return g_state->scene.eval_vec3(item, "position", {0.0, 2.0, 3.0});
}

- (BOOL)lightScreenPoint:(const tetopath::Item&)item
                   point:(NSPoint*)out
                   depth:(double*)depth {
  const NSRect r = [self imageRect];
  if (r.size.width < 8.0 || r.size.height < 8.0) return NO;
  double u = 0.0, v = 0.0, d = 0.0;
  if (!g_state->viewport.camera().project([self lightAnchor:item],
                                          [self imageAspect], &u, &v, &d))
    return NO;
  if (out)
    *out = NSMakePoint(r.origin.x + u * r.size.width,
                       r.origin.y + v * r.size.height);
  if (depth) *depth = d;
  return u > -0.25 && u < 1.25 && v > -0.25 && v < 1.25;
}

- (tetopath::Item*)lightMarkerAtPoint:(NSPoint)p {
  if (!g_state) return nullptr;
  tetopath::Item* best = nullptr;
  double best_distance = 13.0;
  for (tetopath::Item* item : tetopath::scene_lights(&g_state->scene)) {
    NSPoint screen;
    if (![self lightScreenPoint:*item point:&screen depth:nullptr]) continue;
    const double distance = std::hypot(screen.x - p.x, screen.y - p.y);
    if (distance < best_distance) {
      best_distance = distance;
      best = item;
    }
  }
  return best;
}

- (void)beginLightDrag:(tetopath::Item*)item
                  mode:(int)mode
                 point:(NSPoint)p {
  if (!g_state || !item) return;
  g_state->selected_lights = {item->id};
  if (g_lighting_panel) [g_lighting_panel rebuild];
  const bool locked = g_state->lighting_frozen ||
                      g_state->scene.eval_bool(*item, "locked", false);
  NSPoint screen;
  double depth = 4.0;
  [self lightScreenPoint:*item point:&screen depth:&depth];
  light_drag_active_ = !locked;
  light_drag_moved_ = false;
  light_drag_mode_ = mode;
  light_drag_id_ = item->id;
  light_drag_start_ = p;
  light_drag_depth_ = std::max(0.05, depth);
  light_drag_position_ =
      g_state->scene.eval_vec3(*item, "position", {0, 2, 3});
  light_drag_direction_ =
      g_state->scene.eval_vec3(*item, "direction", {0, -1, 0});
  tetopath::Vec3 f;
  if (!g_state->viewport.camera().basis(&f, &light_drag_right_,
                                        &light_drag_up_)) {
    light_drag_right_ = {1, 0, 0};
    light_drag_up_ = {0, 1, 0};
  }
  const NSRect r = [self imageRect];
  const tetopath::ViewCamera& cam = g_state->viewport.camera();
  light_drag_scale_ =
      cam.ortho ? cam.ortho_width / std::max(1.0, r.size.width)
                : 2.0 * cam.half_height_tangent() * light_drag_depth_ /
                      std::max(1.0, r.size.height);
  if (locked) NSBeep();
}

- (void)dragLightTo:(NSPoint)p {
  if (!g_state || !light_drag_active_) return;
  tetopath::Item* item =
      tetopath::find_scene_light(&g_state->scene, light_drag_id_);
  if (!item) return;
  const double dx = p.x - light_drag_start_.x;
  const double dy = p.y - light_drag_start_.y;
  if (std::hypot(dx, dy) > 2.0) light_drag_moved_ = true;
  const tetopath::Vec3 delta =
      light_drag_right_ * (dx * light_drag_scale_) +
      light_drag_up_ * (dy * light_drag_scale_);
  bool wrote = false;
  const bool directional =
      item->type == "DirectionalLight" || item->type == "SunLight";
  int mode = light_drag_mode_;
  if (mode == 0 && directional) mode = 1;
  if (mode == 0) {
    tetopath::Channel& channel = item->channel("position");
    channel.type = tetopath::Channel::kVec3;
    channel.v = light_drag_position_ + delta;
    wrote = true;
  } else if (mode == 1) {
    const tetopath::Vec3 target =
        light_drag_position_ + light_drag_direction_ * 1.5 + delta;
    tetopath::Channel& channel = item->channel("direction");
    channel.type = tetopath::Channel::kVec3;
    channel.v = (target - light_drag_position_).normalize();
    wrote = true;
  } else if (mode == 2) {
    const double yaw = dx * 0.01;
    const double pitch = -dy * 0.008;
    tetopath::Vec3 d = light_drag_direction_;
    const double c = std::cos(yaw), s = std::sin(yaw);
    d = {d.x * c + d.z * s, d.y + pitch, -d.x * s + d.z * c};
    if (d.len() < 1e-6) d = {0, -1, 0};
    tetopath::Channel& channel = item->channel("direction");
    channel.type = tetopath::Channel::kVec3;
    channel.v = d.normalize();
    wrote = true;
  } else if (mode == 3) {
    const double factor = std::exp(dx * 0.012);
    if (item->type == "AreaLight" || item->type == "EmissiveObject") {
      tetopath::Channel& x = item->channel("sizeX");
      x.type = tetopath::Channel::kFloat;
      x.f = std::max(0.01,
                     std::min(1000.0,
                              g_state->scene.eval_float(*item, "sizeX", 2.0) *
                                  factor));
      tetopath::Channel& y = item->channel("sizeY");
      y.type = tetopath::Channel::kFloat;
      y.f = std::max(0.01,
                     std::min(1000.0,
                              g_state->scene.eval_float(*item, "sizeY", 2.0) *
                                  factor));
    } else {
      tetopath::Channel& radius = item->channel("radius");
      radius.type = tetopath::Channel::kFloat;
      radius.f = std::max(
          0.001, std::min(10.0,
                          g_state->scene.eval_float(*item, "radius", 0.05) *
                              factor));
    }
    wrote = true;
  }
  if (wrote) lighting_apply(g_state, "lighting gizmo", false, false);
}

- (void)finishLightDrag {
  if (!g_state || !light_drag_active_) return;
  light_drag_active_ = false;
  if (light_drag_moved_)
    lighting_apply(g_state, "lighting gizmo", true, false);
  else if (g_lighting_panel)
    [g_lighting_panel refreshStatus];
  light_drag_moved_ = false;
}

- (void)drawLightingOverlay {
  if (!g_state) return;
  const NSRect r = [self imageRect];
  if (r.size.width < 16.0 || r.size.height < 16.0) return;
  const int w = g_state->w, h = g_state->h;

  // Overexposure is measured from the displayed bytes; it is honest about
  // being a display diagnostic rather than a second render pass.
  if (g_state->dbg_overexposure && w > 0 && h > 0) {
    std::vector<NSRect> clipped;
    size_t samples = 0, hot = 0;
    {
      std::lock_guard<std::mutex> lock(g_state->mu);
      const size_t count = g_state->rgb.size() / 3;
      const int step = 6;
      for (int y = 0; y < h; y += step) {
        for (int x = 0; x < w; x += step) {
          const size_t index = size_t(y) * size_t(w) + size_t(x);
          if (index >= count) continue;
          const unsigned char* p = &g_state->rgb[index * 3];
          const int luma =
              (int(p[0]) * 54 + int(p[1]) * 183 + int(p[2]) * 19) >> 8;
          ++samples;
          if (luma < 250) continue;
          ++hot;
          const CGFloat px = r.origin.x + (CGFloat(x) + 0.5) / w * r.size.width;
          const CGFloat py =
              r.origin.y + (1.0 - (CGFloat(y) + 0.5) / h) * r.size.height;
          const CGFloat size = std::max(3.0, r.size.width / w * step);
          clipped.push_back(NSMakeRect(px - size * 0.5, py - size * 0.5, size,
                                       size));
        }
      }
    }
    [[NSColor colorWithCalibratedRed:1.0 green:0.15 blue:0.2 alpha:0.30]
        setFill];
    for (const NSRect& rect : clipped) NSRectFill(rect);
    if (samples) {
      NSString* label = [NSString
          stringWithFormat:@"Overexposed %.2f%%", 100.0 * double(hot) / samples];
      NSDictionary* attrs = @{
        NSFontAttributeName : [NSFont boldSystemFontOfSize:11],
        NSForegroundColorAttributeName :
            [NSColor colorWithCalibratedRed:1.0 green:0.45 blue:0.45 alpha:0.95]
      };
      [label drawAtPoint:NSMakePoint(12, self.bounds.size.height - 24)
          withAttributes:attrs];
    }
  }

  const tetopath::ViewCamera& cam = g_state->viewport.camera();
  const double aspect = [self imageAspect];
  auto project = [&](const tetopath::Vec3& p, NSPoint* out) {
    double u = 0, v = 0;
    if (!cam.project(p, aspect, &u, &v)) return false;
    *out = NSMakePoint(r.origin.x + u * r.size.width,
                       r.origin.y + v * r.size.height);
    return true;
  };
  auto line = [&](const tetopath::Vec3& a, const tetopath::Vec3& b) {
    NSPoint pa, pb;
    if (!project(a, &pa) || !project(b, &pb)) return;
    NSBezierPath* path = [NSBezierPath bezierPath];
    [path moveToPoint:pa];
    [path lineToPoint:pb];
    path.lineWidth = 1.0;
    [path stroke];
  };

  int enabled = 0;
  for (tetopath::Item* item : tetopath::scene_lights(&g_state->scene)) {
    if (g_state->scene.eval_bool(*item, "enabled", true)) ++enabled;
    if (!g_state->dbg_light_positions && !g_state->dbg_light_directions &&
        !g_state->dbg_light_cones && !g_state->dbg_light_ranges &&
        !g_state->dbg_shadow_coverage)
      continue;
    const tetopath::Vec3 anchor = [self lightAnchor:*item];
    NSPoint screen;
    if (![self lightScreenPoint:*item point:&screen depth:nullptr]) continue;
    const std::string role = g_state->scene.eval_string(*item, "role", "");
    NSColor* tint = role_color(role);
    const bool selected =
        std::find(g_state->selected_lights.begin(),
                  g_state->selected_lights.end(), item->id) !=
        g_state->selected_lights.end();
    const bool directional =
        item->type == "DirectionalLight" || item->type == "SunLight";
    const tetopath::Vec3 direction =
        g_state->scene.eval_vec3(*item, "direction", {0, -1, 0}).normalize();
    const double range = g_state->scene.eval_float(*item, "range", 0.0);

    if (g_state->dbg_light_ranges && range > 0.0 && !directional) {
      NSPoint px, py;
      if (project(anchor + tetopath::Vec3(range, 0, 0), &px) &&
          project(anchor + tetopath::Vec3(0, range, 0), &py)) {
        const CGFloat rx = std::hypot(px.x - screen.x, px.y - screen.y);
        const CGFloat ry = std::hypot(py.x - screen.x, py.y - screen.y);
        if (rx > 1.0 && ry > 1.0) {
          NSBezierPath* oval = [NSBezierPath
              bezierPathWithOvalInRect:NSMakeRect(screen.x - rx, screen.y - ry,
                                                  rx * 2, ry * 2)];
          oval.lineWidth = 1.0;
          [[tint colorWithAlphaComponent:selected ? 0.65 : 0.30] setStroke];
          CGFloat dash[] = {4, 4};
          [oval setLineDash:dash count:2 phase:0];
          [oval stroke];
        }
      }
    }

    if (g_state->dbg_light_directions) {
      [[tint colorWithAlphaComponent:selected ? 0.95 : 0.55] setStroke];
      const tetopath::Vec3 side = tetopath::cross(direction, cam.up) * 0.12;
      line(anchor, anchor + direction * 1.6);
      line(anchor + direction * 1.6, anchor + direction * 1.25 + side);
      line(anchor + direction * 1.6, anchor + direction * 1.25 - side);
    }

    if (g_state->dbg_light_cones && item->type == "SpotLight") {
      const double angle =
          g_state->scene.eval_float(*item, "coneAngle", 45.0) * M_PI / 180.0;
      const double length = range > 0.0 ? std::min(range, 5.0) : 2.4;
      const double radius = std::tan(std::max(0.01, angle)) * length;
      const tetopath::Vec3 helper =
          std::fabs(direction.y) < 0.9 ? tetopath::Vec3(0, 1, 0)
                                       : tetopath::Vec3(1, 0, 0);
      const tetopath::Vec3 u = tetopath::cross(direction, helper).normalize();
      const tetopath::Vec3 v = tetopath::cross(direction, u).normalize();
      NSBezierPath* cone = [NSBezierPath bezierPath];
      const int steps = 24;
      bool started = false;
      for (int i = 0; i <= steps; ++i) {
        const double a = 2.0 * M_PI * double(i) / steps;
        const tetopath::Vec3 point = anchor + direction * length +
                                     (u * std::cos(a) + v * std::sin(a)) *
                                         radius;
        NSPoint screen_point;
        if (!project(point, &screen_point)) continue;
        if (!started) {
          [cone moveToPoint:screen_point];
          started = true;
        } else {
          [cone lineToPoint:screen_point];
        }
      }
      [[tint colorWithAlphaComponent:selected ? 0.75 : 0.35] setStroke];
      cone.lineWidth = 1.0;
      [cone stroke];
      [[tint colorWithAlphaComponent:selected ? 0.75 : 0.35] setStroke];
      line(anchor, anchor + direction * length);
    }

    if (g_state->dbg_light_cones &&
        (item->type == "AreaLight" || item->type == "EmissiveObject")) {
      const double sx = g_state->scene.eval_float(*item, "sizeX", 2.0);
      const double sy = g_state->scene.eval_float(*item, "sizeY", 2.0);
      const tetopath::Vec3 helper =
          std::fabs(direction.y) < 0.9 ? tetopath::Vec3(0, 1, 0)
                                       : tetopath::Vec3(1, 0, 0);
      const tetopath::Vec3 u = tetopath::cross(direction, helper).normalize();
      const tetopath::Vec3 v = tetopath::cross(direction, u).normalize();
      NSPoint corners[4];
      const tetopath::Vec3 points[4] = {
          anchor - u * (sx * 0.5) - v * (sy * 0.5),
          anchor + u * (sx * 0.5) - v * (sy * 0.5),
          anchor + u * (sx * 0.5) + v * (sy * 0.5),
          anchor - u * (sx * 0.5) + v * (sy * 0.5)};
      bool visible = true;
      for (int i = 0; i < 4 && visible; ++i)
        visible = project(points[i], &corners[i]);
      if (visible) {
        NSBezierPath* quad = [NSBezierPath bezierPath];
        [quad moveToPoint:corners[0]];
        for (int i = 1; i < 4; ++i) [quad lineToPoint:corners[i]];
        [quad closePath];
        quad.lineWidth = 1.0;
        [[tint colorWithAlphaComponent:selected ? 0.8 : 0.4] setStroke];
        [quad stroke];
      }
    }

    if (g_state->dbg_shadow_coverage &&
        g_state->scene.eval_bool(*item, "shadows", true)) {
      CGFloat dash[] = {3, 5};
      NSBezierPath* path = [NSBezierPath bezierPath];
      [path moveToPoint:screen];
      [path lineToPoint:NSMakePoint(NSMidX(r), NSMidY(r))];
      path.lineWidth = 1.0;
      [path setLineDash:dash count:2 phase:0];
      [[NSColor colorWithCalibratedRed:1.0 green:0.9 blue:0.45 alpha:0.22]
          setStroke];
      [path stroke];
    }

    if (g_state->dbg_light_positions) {
      const CGFloat radius = selected ? 8.0 : 6.0;
      NSBezierPath* marker = [NSBezierPath
          bezierPathWithOvalInRect:NSMakeRect(
                                     screen.x - radius, screen.y - radius,
                                     radius * 2, radius * 2)];
      [[NSColor colorWithCalibratedWhite:0.05 alpha:0.65] setFill];
      [marker fill];
      marker.lineWidth = selected ? 2.0 : 1.0;
      [(selected ? [NSColor colorWithCalibratedWhite:1.0 alpha:0.95] : tint)
          setStroke];
      [marker stroke];
      NSDictionary* attrs = @{
        NSFontAttributeName : [NSFont boldSystemFontOfSize:8.0],
        NSForegroundColorAttributeName : tint
      };
      NSString* badge = light_badge(item->type);
      const NSSize size = [badge sizeWithAttributes:attrs];
      [badge drawAtPoint:NSMakePoint(screen.x - size.width * 0.5,
                                     screen.y - size.height * 0.5)
          withAttributes:attrs];
    }
  }

  if (g_state->dbg_unlit && enabled == 0) {
    NSDictionary* attrs = @{
      NSFontAttributeName : [NSFont boldSystemFontOfSize:12],
      NSForegroundColorAttributeName :
          [NSColor colorWithCalibratedRed:1.0 green:0.45 blue:0.3 alpha:0.95]
    };
    [@"UNLIT · no enabled analytic light" drawAtPoint:NSMakePoint(12, 44)
                                       withAttributes:attrs];
  }
  if (g_state->dbg_linked_out) {
    NSString* excluded = @"";
    for (uint64_t id : g_state->selected_lights) {
      const tetopath::Item* item =
          tetopath::find_scene_light(g_state->scene, id);
      if (!item) continue;
      const std::string list = g_state->scene.eval_string(*item, "exclude", "");
      if (!list.empty()) excluded = ns(list);
    }
    if (excluded.length) {
      NSDictionary* attrs = @{
        NSFontAttributeName : [NSFont systemFontOfSize:10],
        NSForegroundColorAttributeName :
            [NSColor colorWithCalibratedRed:1.0 green:0.7 blue:0.35 alpha:0.9]
      };
      [[NSString stringWithFormat:@"Excluded from selected light: %@", excluded]
          drawAtPoint:NSMakePoint(12, 28)
       withAttributes:attrs];
    }
  }
}

- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  [[NSColor colorWithCalibratedWhite:0.12 alpha:1.0] set];
  NSRectFill(self.bounds);

  std::vector<unsigned char> rgb;
  int w = 0, h = 0;
  {
    std::lock_guard<std::mutex> lock(g_state->mu);
    rgb = g_state->rgb;
    w = g_state->w;
    h = g_state->h;
  }

  if (w > 0 && h > 0 && !rgb.empty()) {
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:nullptr
                      pixelsWide:w
                      pixelsHigh:h
                   bitsPerSample:8
                 samplesPerPixel:3
                        hasAlpha:NO
                        isPlanar:NO
                  colorSpaceName:NSCalibratedRGBColorSpace
                    bitmapFormat:0
                     bytesPerRow:w * 3
                    bitsPerPixel:24];
    memcpy([rep bitmapData], rgb.data(), rgb.size());
    NSImage* img = [[NSImage alloc] init];
    [img addRepresentation:rep];
    // Fit the render into the area framed by the toolbar and status band.
    NSRect r = [self imageRect];
    [NSGraphicsContext.currentContext saveGraphicsState];
    [NSGraphicsContext.currentContext setImageInterpolation:NSImageInterpolationDefault];
    [img drawInRect:r fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
    [NSGraphicsContext.currentContext restoreGraphicsState];
  } else {
    NSDictionary* attrs = @{NSFontAttributeName: [NSFont boldSystemFontOfSize:28],
                            NSForegroundColorAttributeName: [NSColor colorWithCalibratedWhite:0.4 alpha:1.0]};
    [@"tetopath — rendering…" drawAtPoint:NSMakePoint(24, self.bounds.size.height - 48) withAttributes:attrs];
  }

  [self drawNavigationOverlay];
  [self drawLightingOverlay];
}

// ── mouse: navigation modifier wins over selection ─────────────────────────
- (void)mouseDown:(NSEvent*)event {
  if (!g_state) return;
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  if (p.y < kStatusBarHeight) return;  // status band is informational only
  const int button = nav_button_at_point(self.bounds, p);
  if (button >= 0) {
    if (!nav_button_enabled(button)) {
      [self setNeedsDisplay:YES];
      return;
    }
    if (button < kNavBtnCount) {
      std::string error;
      if (!navigation_button_action(g_state, button, &error) && !error.empty())
        show_alert(self.window, @"Viewport", ns(error));
      if (g_camera_panel) [g_camera_panel syncFromScene];
    } else {
      [self performModelingButton:button];
    }
    [self setNeedsDisplay:YES];
    return;
  }
  sync_navigation(g_state, false);
  const unsigned mods = nav_modifier_bits(event);
  tetopath::NavInputMap map(g_state->viewport.settings());
  const tetopath::NavAction action =
      map.mouse_action(tetopath::NavMouseButton::kLeft, mods);
  if (action != tetopath::NavAction::kNone) {
    [self beginNavigation:action point:p modifiers:mods];
    return;
  }
  // No modifier binding: the active Orbit/Pan/Zoom tool takes a plain drag.
  // Modifiers above always win, so the documented map stays authoritative.
  if (g_state->nav_tool != kNavToolSelect) {
    [self beginNavigation:nav_action_for_tool(g_state->nav_tool)
                    point:p
                modifiers:mods];
    return;
  }
  // Surface focus is a click-only tool. It runs after the navigation map so
  // Option/Shift+Option/Control+Option drags keep winning, and it can never
  // fall through to selection or to a transform gesture.
  if (g_state->surface_focus_tool) {
    double u = 0.5, v = 0.5;
    if ([self uvForPoint:p u:&u v:&v]) {
      tetopath::ViewportPick hit;
      if (g_state->viewport.set_pivot_from_surface(u, v, &hit)) {
        [self setFocusFeedback:[NSString stringWithFormat:
            @"Pivot on surface  %.3f, %.3f, %.3f", hit.point.x, hit.point.y,
            hit.point.z]
                         error:NO];
      } else {
        [self setFocusFeedback:@"No surface under the cursor — pivot unchanged"
                         error:YES];
      }
      [self setNeedsDisplay:YES];
    }
    return;
  }

  // A transform handle wins over object selection, but only while a transform
  // tool is explicitly active. A plain click away from the gizmo still selects.
  if (g_state->transform_mode != tetopath::TransformMode::kNone &&
      !g_state->viewport.selection().empty()) {
    const tetopath::TransformAxis axis = [self gizmoAxisAtPoint:p];
    bool start = axis != tetopath::TransformAxis::kNone;
    if (!start && g_state->transform_mode == tetopath::TransformMode::kScale) {
      const NSRect r = [self imageRect];
      NSPoint center;
      if ([self projectWorld:[self modelingPivot] rect:r
                      aspect:[self imageAspect] point:&center])
        start = std::hypot(p.x - center.x, p.y - center.y) < 13.0;
    }
    if (start) {
      [self beginTransformAtPoint:p axis:axis];
      return;
    }
  }

  // Light markers win over object picking only when the pointer is on one.
  // Drag modifiers select the gizmo operation instead of navigation.
  if (tetopath::Item* light = [self lightMarkerAtPoint:p]) {
    int mode = 0;
    if (mods & tetopath::kNavCommand) mode = 1;       // aim
    else if (mods & tetopath::kNavShift) mode = 2;    // rotate
    else if (mods & tetopath::kNavControl) mode = 3;  // scale
    [self beginLightDrag:light mode:mode point:p];
    return;
  }
  plain_click_ = true;
  plain_moved_ = false;
  plain_down_ = p;
  plain_mods_ = mods;
}

- (void)mouseDragged:(NSEvent*)event {
  if (g_state && g_state->transform.active()) {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [self dragTransformToPoint:p
                         shift:(event.modifierFlags & NSEventModifierFlagShift) != 0];
    return;
  }
  if (light_drag_active_) {
    [self dragLightTo:[self convertPoint:event.locationInWindow fromView:nil]];
    return;
  }
  if (nav_active_) {
    [self dragNavigationTo:[self convertPoint:event.locationInWindow fromView:nil]];
    return;
  }
  if (plain_click_) {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (std::hypot(p.x - plain_down_.x, p.y - plain_down_.y) > 3.0)
      plain_moved_ = true;
  }
}

- (void)mouseUp:(NSEvent*)event {
  if (!g_state) return;
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  if (g_state->transform.active()) {
    [self finishTransform:YES];
    return;
  }
  if (nav_active_) {
    [self finishNavigationAt:p];
    return;
  }
  if (light_drag_active_) {
    [self finishLightDrag];
    [self setNeedsDisplay:YES];
    return;
  }
  if (!plain_click_) return;
  plain_click_ = false;
  if (plain_moved_) return;  // a drag is never a selection
  if (std::hypot(p.x - plain_down_.x, p.y - plain_down_.y) > 3.0) return;
  double u = 0.5, v = 0.5;
  if (![self uvForPoint:p u:&u v:&v]) return;
  const bool toggle = (plain_mods_ & tetopath::kNavShift) != 0;
  if (g_state->viewport.selection_mode() == tetopath::SelectionMode::kObject) {
    g_state->viewport.select_at(u, v, toggle);
  } else {
    g_state->viewport.select_component_at(u, v, toggle);
  }
  if (!g_state->modeling.pivot_persist) g_state->viewport.clear_pivot();
  [self setNeedsDisplay:YES];
}

// ── library drag-and-drop (docs/design/32 §3) ─────────────────────────────
// A library row is dragged from the right pane onto a shape. The drop point
// uses the same pick as selection, and the core assignment owns every rule
// (reuse, replace, non-shape refusal). A miss never falls back to "the nearest
// object": it reports and leaves the document untouched.
- (BOOL)libraryDropHit:(id<NSDraggingInfo>)sender
                  pick:(tetopath::ViewportPick*)out {
  if (!g_state || !out) return NO;
  const NSPoint p = [self convertPoint:sender.draggingLocation fromView:nil];
  double u = 0.5, v = 0.5;
  if (![self uvForPoint:p u:&u v:&v]) return NO;
  tetopath::ViewportPick hit;
  if (!g_state->viewport.pick_at(u, v, &hit)) return NO;
  if (hit.item_type != "Sphere" && hit.item_type != "Plane" &&
      hit.item_type != "MeshRef")
    return NO;
  *out = hit;
  return YES;
}

- (NSArray<NSURL*>*)droppedFileURLs:(id<NSDraggingInfo>)sender {
  NSArray<NSURL*>* urls = [sender.draggingPasteboard
      readObjectsForClasses:@[ [NSURL class] ]
                    options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  return urls ?: @[];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
  NSString* entry = [sender.draggingPasteboard stringForType:kLibraryEntryPasteboardType];
  if (entry.length > 0) {
    tetopath::ViewportPick hit;
    return [self libraryDropHit:sender pick:&hit] ? NSDragOperationCopy
                                                  : NSDragOperationNone;
  }
  NSArray<NSURL*>* urls = [self droppedFileURLs:sender];
  if (urls.count != 1) return NSDragOperationNone;
  return is_scene_drop_extension(urls.firstObject.pathExtension)
             ? NSDragOperationCopy
             : NSDragOperationNone;
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
  return [self draggingEntered:sender];
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
  NSString* entry = [sender.draggingPasteboard stringForType:kLibraryEntryPasteboardType];
  if (entry.length > 0) return YES;
  NSArray<NSURL*>* urls = [self droppedFileURLs:sender];
  return urls.count == 1 &&
         is_scene_drop_extension(urls.firstObject.pathExtension);
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
  if (!g_state) return NO;
  NSString* entry = [sender.draggingPasteboard stringForType:kLibraryEntryPasteboardType];
  if (entry.length > 0) {
    tetopath::ViewportPick hit;
    if (![self libraryDropHit:sender pick:&hit]) {
      if (g_canvas)
        [g_canvas setStatusText:@"Drop a material onto a visible shape to assign it"];
      return NO;
    }

    tetopath::LibraryAssignment assignment;
    std::string error;
    if (!tetopath::assign_library_entry_to_shape(
            &g_state->scene, g_state->library, entry.UTF8String ?: "", hit.item_id,
            &assignment, &error)) {
      if (g_canvas)
        [g_canvas setStatusText:[NSString stringWithFormat:@"Assign failed: %s",
                                                           error.c_str()]];
      return NO;
    }

    // The document changed through the normal edit path: refresh every view and
    // let the live pass restart from the new fingerprint.
    if (g_canvas) [g_canvas reloadGraph];
    if (g_panel) [g_panel syncFromScene];
    if (g_camera_panel) [g_camera_panel syncFromScene];
    if (g_library_panel) [g_library_panel reloadFromLibrary];
    if (g_lighting_panel) [g_lighting_panel rebuild];
    [self setNeedsDisplay:YES];
    if (g_state->live) start_render(g_state, "library assign");

    if (g_canvas) {
      NSString* verb = assignment.replaced ? @"replaced" : @"applied";
      [g_canvas setStatusText:live_note(*g_state,
          [NSString stringWithFormat:@"%@ %@ on %@", verb, entry,
                                     ns(hit.item_name)])];
    }
    return YES;
  }

  // Scene drop: one file, routed through the existing File → Import Scene
  // policy. The view never parses or merges; it only validates and hands over.
  NSArray<NSURL*>* urls = [self droppedFileURLs:sender];
  if (urls.count == 0) return NO;
  if (urls.count > 1) {
    if (g_canvas)
      [g_canvas setStatusText:@"Drop one scene file at a time"];
    return NO;
  }
  NSURL* url = urls.firstObject;
  if (!is_scene_drop_extension(url.pathExtension)) {
    if (g_canvas)
      [g_canvas setStatusText:
          [NSString stringWithFormat:@"%@ is not a scene file (.mrx, .lxo, .orbx)",
                                     url.lastPathComponent]];
    return NO;
  }
  if (!self.sceneDropHandler) return NO;
  if (g_canvas)
    [g_canvas setStatusText:[NSString stringWithFormat:@"importing %@…",
                                                       url.lastPathComponent]];
  self.sceneDropHandler(url);
  return YES;
}

- (void)rightMouseDown:(NSEvent*)event {
  if (!g_state) return;
  sync_navigation(g_state, false);
  const unsigned mods = nav_modifier_bits(event);
  tetopath::NavInputMap map(g_state->viewport.settings());
  const tetopath::NavAction action =
      map.mouse_action(tetopath::NavMouseButton::kRight, mods);
  if (action == tetopath::NavAction::kNone) {
    [super rightMouseDown:event];
    return;
  }
  [self beginNavigation:action
                  point:[self convertPoint:event.locationInWindow fromView:nil]
              modifiers:mods];
}

- (void)rightMouseDragged:(NSEvent*)event {
  if (!nav_active_) return;
  [self dragNavigationTo:[self convertPoint:event.locationInWindow fromView:nil]];
}

- (void)rightMouseUp:(NSEvent*)event {
  if (!nav_active_) return;
  [self finishNavigationAt:[self convertPoint:event.locationInWindow fromView:nil]];
}

- (void)otherMouseDown:(NSEvent*)event {
  if (!g_state || event.buttonNumber != 2) {
    [super otherMouseDown:event];
    return;
  }
  sync_navigation(g_state, false);
  const unsigned mods = nav_modifier_bits(event);
  tetopath::NavInputMap map(g_state->viewport.settings());
  const tetopath::NavAction action =
      map.mouse_action(tetopath::NavMouseButton::kMiddle, mods);
  if (action == tetopath::NavAction::kNone) {
    [super otherMouseDown:event];
    return;
  }
  [self beginNavigation:action
                  point:[self convertPoint:event.locationInWindow fromView:nil]
              modifiers:mods];
}

- (void)otherMouseDragged:(NSEvent*)event {
  if (!nav_active_ || event.buttonNumber != 2) return;
  [self dragNavigationTo:[self convertPoint:event.locationInWindow fromView:nil]];
}

- (void)otherMouseUp:(NSEvent*)event {
  if (!nav_active_ || event.buttonNumber != 2) return;
  [self finishNavigationAt:[self convertPoint:event.locationInWindow fromView:nil]];
}

// ── wheel / trackpad ──────────────────────────────────────────────────────
- (void)scrollWheel:(NSEvent*)event {
  if (!g_state) return;
  sync_navigation(g_state, false);
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  double u = 0.5, v = 0.5;
  [self uvForPoint:p u:&u v:&v];
  const bool precise = event.hasPreciseScrollingDeltas;
  tetopath::NavInputMap map(g_state->viewport.settings());
  const tetopath::NavAction action =
      map.wheel_action(nav_modifier_bits(event), precise);
  if (action == tetopath::NavAction::kWheelZoom) {
    if (g_state->viewport.wheel_zoom(event.scrollingDeltaY, u, v))
      mark_navigation_debounced(g_state);
    return;
  }
  if (action == tetopath::NavAction::kPan) {
    if (g_state->viewport.pan_by(event.scrollingDeltaX,
                                 event.scrollingDeltaY))
      mark_navigation_debounced(g_state);
    return;
  }
  [super scrollWheel:event];
}

- (void)magnifyWithEvent:(NSEvent*)event {
  if (!g_state) return;
  sync_navigation(g_state, false);
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  double u = 0.5, v = 0.5;
  [self uvForPoint:p u:&u v:&v];
  // Pinch-out is positive magnification and means zoom in.
  if (g_state->viewport.wheel_zoom(event.magnification * 24.0, u, v))
    mark_navigation_debounced(g_state);
}

// ── keys ──────────────────────────────────────────────────────────────────
- (void)keyDown:(NSEvent*)event {
  NSString* chars = event.charactersIgnoringModifiers;
  if (chars.length == 0) {
    [super keyDown:event];
    return;
  }
  if (g_state) {
    const NSEventModifierFlags flags = event.modifierFlags;
    const bool command = (flags & NSEventModifierFlagCommand) != 0;
    const bool option = (flags & NSEventModifierFlagOption) != 0;
    const bool control = (flags & NSEventModifierFlagControl) != 0;

    // ⌘R is the manual render. Plain R is the Scale tool (W/E/R), so the old
    // navigation-era binding moved to the command chord instead of colliding.
    if (command && !option && !control &&
        [chars.lowercaseString isEqualToString:@"r"]) {
      start_render(g_state, "manual");
      return;
    }

    // Escape cancels a transform before it leaves a modal navigation tool;
    // Return confirms the preview that is currently on screen.
    if (event.keyCode == 53 && g_state->transform.active()) {
      [self finishTransform:NO];
      return;
    }
    if ((event.keyCode == 36 || event.keyCode == 76) &&
        g_state->transform.active()) {
      [self finishTransform:YES];
      return;
    }

    // W/E/R tool shortcuts are configurable and never fire during a gesture or
    // with a navigation modifier held.
    if (!command && !option && !control && !g_state->transform.active()) {
      NSString* lower = chars.lowercaseString;
      const tetopath::TransformMode mode =
          lower.length && lower.UTF8String &&
                  g_state->modeling.move_key == lower.UTF8String
              ? tetopath::TransformMode::kMove
              : (lower.length && lower.UTF8String &&
                         g_state->modeling.rotate_key == lower.UTF8String
                     ? tetopath::TransformMode::kRotate
                     : (lower.length && lower.UTF8String &&
                                g_state->modeling.scale_key == lower.UTF8String
                            ? tetopath::TransformMode::kScale
                            : tetopath::TransformMode::kNone));
      if (mode != tetopath::TransformMode::kNone) {
        g_state->transform_mode =
            g_state->transform_mode == mode ? tetopath::TransformMode::kNone
                                            : mode;
        if (g_state->transform_mode != tetopath::TransformMode::kNone)
          g_state->surface_focus_tool = false;
        [self setNeedsDisplay:YES];
        return;
      }
    }

    // Escape leaves a modal Orbit/Pan/Zoom tool; it never steals a document
    // shortcut because plain Escape has no navigation binding.
    if (event.keyCode == 53 && g_state->nav_tool != kNavToolSelect) {
      g_state->nav_tool = kNavToolSelect;
      [self setNeedsDisplay:YES];
      return;
    }
    tetopath::NavInputMap map(g_state->viewport.settings());
    const tetopath::NavAction action =
        map.key_action(chars.UTF8String ?: "", nav_modifier_bits(event));
    if (action != tetopath::NavAction::kNone) {
      double u = 0.5, v = 0.5;
      const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
      [self uvForPoint:p u:&u v:&v];
      sync_navigation(g_state, false);
      std::string error;
      if (!perform_navigation_command(g_state, action, u, v, &error) &&
          !error.empty())
        show_alert(self.window, @"Viewport", ns(error));
      if (g_camera_panel) [g_camera_panel syncFromScene];
      [self setNeedsDisplay:YES];
      return;
    }
  }
  switch ([chars characterAtIndex:0]) {
    case '+':
    case '=':
      adjust_exposure(g_state, 1.25);
      break;
    case '-':
    case '_':
      adjust_exposure(g_state, 0.8);
      break;
    case '[':
      adjust_adaptive_strength(g_state, 0.8);
      break;
    case ']':
      adjust_adaptive_strength(g_state, 1.25);
      break;
    case 'd':
    case 'D':
      cycle_display(g_state);
      break;
    case ' ':
      toggle_pause(g_state);
      return;
    case 'l':
    case 'L':
      g_state->live = !g_state->live;
      break;
    default:
      [super keyDown:event];
      return;
  }
  // Numeric/string knobs changed: the live timer picks up the new fingerprint
  // within one tick and restarts through the same path. Keep the form in sync
  // so the keys and the pane never disagree.
  if (g_panel) [g_panel syncFromScene];
}
@end

// ── navigation preferences window ─────────────────────────────────────────
namespace {

NSWindow* g_nav_prefs_window = nil;
NSMutableArray<NSTextField*>* g_nav_number_fields = nil;
NSMutableArray<NSButton*>* g_nav_bool_buttons = nil;
NSMutableArray<NSDictionary*>* g_nav_binding_rows = nil;
NSTextField* g_nav_pref_status = nil;
NSTextField* g_nav_error = nil;

NSWindow* g_modeling_prefs_window = nil;
NSMutableArray<NSTextField*>* g_modeling_number_fields = nil;
NSMutableArray<NSButton*>* g_modeling_bool_buttons = nil;
NSMutableArray<NSTextField*>* g_modeling_key_fields = nil;
NSTextField* g_modeling_pref_status = nil;
NSTextField* g_modeling_error = nil;

NSTextField* nav_label(NSString* text, NSRect frame, CGFloat size,
                       NSColor* color) {
  NSTextField* label = [NSTextField labelWithString:text];
  label.frame = frame;
  label.font = [NSFont systemFontOfSize:size];
  label.textColor = color;
  return label;
}

const char* nav_number_name(int index) {
  static const char* const names[8] = {
      "Pan speed",     "Zoom speed",     "Trackball",    "Inertia",
      "Damping",       "Spin speed",     "Min distance", "Max distance"};
  return index >= 0 && index < 8 ? names[index] : "";
}

const char* nav_bool_name(int index) {
  static const char* const names[5] = {
      "Invert zoom", "Cursor-centred zoom", "Lock horizon",
      "Orbit around selection", "Trackball inertia"};
  return index >= 0 && index < 5 ? names[index] : "";
}

const char* nav_kind_title(int kind) {
  switch (kind) {
    case 0: return "Mouse drag";
    case 1: return "Wheel";
    case 2: return "Precise scroll";
    case 3: return "Key";
    default: return "Key";
  }
}

void refresh_navigation_preferences() {
  if (!g_state || !g_nav_prefs_window) return;
  const tetopath::NavigationSettings& s = g_state->viewport.settings();
  const double numbers[8] = {s.pan_speed,       s.zoom_speed,
                             s.trackball_sensitivity, s.inertia,
                             s.damping,        s.spin_speed,
                             s.min_distance,   s.max_distance};
  for (NSUInteger i = 0; i < g_nav_number_fields.count && i < 8; ++i)
    g_nav_number_fields[i].stringValue =
        [NSString stringWithFormat:@"%g", numbers[i]];
  const bool flags[5] = {s.inverted_zoom, s.cursor_centered_zoom,
                         s.horizon_lock, s.orbit_around_selection,
                         s.trackball_inertia};
  for (NSUInteger i = 0; i < g_nav_bool_buttons.count && i < 5; ++i)
    g_nav_bool_buttons[i].state =
        flags[i] ? NSControlStateValueOn : NSControlStateValueOff;

  for (NSUInteger i = 0; i < g_nav_binding_rows.count; ++i) {
    NSDictionary* row = g_nav_binding_rows[i];
    NSPopUpButton* kind = row[@"kind"];
    NSPopUpButton* button = row[@"button"];
    NSTextField* mods = row[@"mods"];
    NSTextField* key = row[@"key"];
    if (i >= s.bindings.size()) continue;
    const tetopath::NavBinding& b = s.bindings[i];
    [kind selectItemAtIndex:static_cast<NSInteger>(b.kind)];
    [button selectItemAtIndex:static_cast<NSInteger>(b.button)];
    mods.stringValue = ns(tetopath::nav_modifiers_text(b.modifiers));
    key.stringValue = ns(b.key);
    const bool is_key = b.kind == tetopath::NavInputKind::kKey;
    const bool is_mouse = b.kind == tetopath::NavInputKind::kMouseDrag;
    key.enabled = is_key;
    button.enabled = is_mouse;
    (void)mods;
  }
  if (g_nav_pref_status)
    g_nav_pref_status.stringValue =
        [NSString stringWithFormat:@"Saved to %s",
                                   g_state->navigation_path.c_str()];
}

bool commit_navigation_settings(AppState* state) {
  if (!state) return false;
  state->viewport.set_settings(state->viewport.settings());
  save_navigation_preferences(state);
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
  return true;
}

void refresh_modeling_preferences() {
  if (!g_state || !g_modeling_prefs_window) return;
  const tetopath::ModelingSettings& s = g_state->modeling;
  const double numbers[5] = {s.grid_size, s.angle_increment_deg,
                             s.scale_increment, s.focus_distance,
                             s.min_focus_distance};
  for (NSUInteger i = 0; i < g_modeling_number_fields.count && i < 5; ++i)
    g_modeling_number_fields[i].stringValue =
        [NSString stringWithFormat:@"%g", numbers[i]];
  const bool flags[5] = {s.snap_enabled, s.align_surface_normal,
                         s.snap_align_normal, s.show_pivot_marker,
                         s.pivot_persist};
  for (NSUInteger i = 0; i < g_modeling_bool_buttons.count && i < 5; ++i)
    g_modeling_bool_buttons[i].state =
        flags[i] ? NSControlStateValueOn : NSControlStateValueOff;
  const std::string keys[3] = {s.move_key, s.rotate_key, s.scale_key};
  for (NSUInteger i = 0; i < g_modeling_key_fields.count && i < 3; ++i)
    g_modeling_key_fields[i].stringValue = ns(keys[i]);
  if (g_modeling_pref_status)
    g_modeling_pref_status.stringValue =
        [NSString stringWithFormat:@"Saved to %s", g_state->modeling_path.c_str()];
}

void commit_modeling_settings(AppState* state) {
  if (!state) return;
  state->viewport.set_selection_mode(state->modeling.selection_mode);
  save_modeling_preferences(state);
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
}

}  // namespace

// ── Lighting workspace (docs/design/28-lighting-lab.md) ─────────────────────
// The panel is a view over the document, the lighting catalog, and the live
// supervisor. It never holds its own copy of a light: every edit goes through
// LightForm / EnvironmentForm, which means the standing fingerprint pass sees
// the change and restarts the render without a bake.
namespace {
NSString* format_number(double value, bool integer) {
  if (!std::isfinite(value)) return @"—";
  if (integer) return [NSString stringWithFormat:@"%lld", (long long)std::llround(value)];
  return [NSString stringWithFormat:@"%.4g", value];
}

tetopath::Channel channel_bool(bool value) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kBool;
  c.b = value;
  return c;
}
tetopath::Channel channel_int(int value) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kInt;
  c.i = value;
  return c;
}
tetopath::Channel channel_float(double value) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kFloat;
  c.f = value;
  return c;
}
tetopath::Channel channel_string(const std::string& value) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kString;
  c.s = value;
  return c;
}
tetopath::Channel channel_vec3(const tetopath::Vec3& value) {
  tetopath::Channel c;
  c.type = tetopath::Channel::kVec3;
  c.v = value;
  return c;
}

double channel_number(const tetopath::Channel& c) {
  if (c.type == tetopath::Channel::kInt) return double(c.i);
  if (c.type == tetopath::Channel::kFloat ||
      c.type == tetopath::Channel::kPercent)
    return c.f;
  if (c.type == tetopath::Channel::kBool) return c.b ? 1.0 : 0.0;
  return 0.0;
}

bool channel_equal(const tetopath::Channel& a, const tetopath::Channel& b) {
  if (a.type != b.type) return false;
  switch (a.type) {
    case tetopath::Channel::kNull: return true;
    case tetopath::Channel::kBool: return a.b == b.b;
    case tetopath::Channel::kInt: return a.i == b.i;
    case tetopath::Channel::kFloat:
    case tetopath::Channel::kPercent:
      return std::fabs(a.f - b.f) < 1e-9;
    case tetopath::Channel::kString: return a.s == b.s;
    case tetopath::Channel::kColor:
    case tetopath::Channel::kVec3:
      return std::fabs(a.v.x - b.v.x) < 1e-9 &&
             std::fabs(a.v.y - b.v.y) < 1e-9 &&
             std::fabs(a.v.z - b.v.z) < 1e-9;
  }
  return false;
}

double srgb_from_linear(double v) {
  v = std::max(0.0, std::min(1.0, v));
  return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
}

double linear_from_srgb(double v) {
  v = std::max(0.0, std::min(1.0, v));
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

NSColor* color_for_linear(const tetopath::Vec3& c) {
  return [NSColor colorWithSRGBRed:srgb_from_linear(c.x)
                             green:srgb_from_linear(c.y)
                              blue:srgb_from_linear(c.z)
                             alpha:1.0];
}

tetopath::Vec3 linear_for_color(NSColor* color) {
  NSColor* rgb = [color colorUsingColorSpace:[NSColorSpace sRGBColorSpace]];
  if (!rgb) return {1, 1, 1};
  return {linear_from_srgb(rgb.redComponent),
          linear_from_srgb(rgb.greenComponent),
          linear_from_srgb(rgb.blueComponent)};
}

NSColor* role_color(const std::string& role) {
  if (role == "Key") return [NSColor colorWithCalibratedRed:1.0 green:0.72 blue:0.32 alpha:1.0];
  if (role == "Fill") return [NSColor colorWithCalibratedRed:0.38 green:0.66 blue:1.0 alpha:1.0];
  if (role == "Rim") return [NSColor colorWithCalibratedRed:1.0 green:0.45 blue:0.85 alpha:1.0];
  if (role == "Practical") return [NSColor colorWithCalibratedRed:0.55 green:0.95 blue:0.55 alpha:1.0];
  if (role == "Sun") return [NSColor colorWithCalibratedRed:1.0 green:0.88 blue:0.45 alpha:1.0];
  return [NSColor colorWithCalibratedWhite:0.78 alpha:1.0];
}

NSString* light_badge(const std::string& type) {
  if (type == "PointLight") return @"P";
  if (type == "SpotLight") return @"S";
  if (type == "DirectionalLight") return @"D";
  if (type == "AreaLight") return @"A";
  if (type == "EmissiveObject") return @"E";
  if (type == "SunLight") return @"☀";
  if (type == "SkyLight") return @"◐";
  if (type == "LightBlocker") return @"▣";
  if (type == "LightGroup") return @"G";
  return @"?";
}

NSArray<NSString*>* link_targets(const tetopath::Scene& scene) {
  NSMutableOrderedSet* set = [NSMutableOrderedSet orderedSet];
  for (const tetopath::Item& item : scene.items) {
    if (item.type != "Sphere" && item.type != "Plane" &&
        item.type != "MeshRef")
      continue;
    if (!item.name.empty()) [set addObject:ns(item.name)];
    const std::string collection = scene.eval_string(item, "collection", "");
    if (!collection.empty()) [set addObject:ns(collection)];
  }
  return set.array;
}
}  // namespace

// A selected-row background for the explorer. Controls sit on top; the row
// itself owns the tint so selection stays visible across light types.
@interface LightingRowView : NSView
@property(nonatomic) BOOL selected;
@end

@implementation LightingRowView
- (BOOL)isFlipped { return YES; }
- (void)setSelected:(BOOL)selected {
  _selected = selected;
  [self setNeedsDisplay:YES];
}
- (void)drawRect:(NSRect)dirty {
  (void)dirty;
  if (!self.selected) return;
  [[NSColor colorWithCalibratedRed:0.18 green:0.36 blue:0.52 alpha:0.75] setFill];
  NSRectFill(self.bounds);
  [[NSColor colorWithCalibratedRed:0.35 green:0.85 blue:1.0 alpha:0.9] setFill];
  NSRectFill(NSMakeRect(0, 0, 2.5, self.bounds.size.height));
}
@end

@interface LightingPanel : NSScrollView <NSTextFieldDelegate, LightingPanelHost>
- (void)syncFromScene;
- (void)rebuild;
- (void)refreshStatus;
- (void)refreshValues;
@end

@implementation LightingPanel {
  FlippedView* document_;
  CGFloat cursor_;
  NSString* search_;

  NSMutableArray* propertyRows_;  // selected lights + sun rows
  NSMutableArray* envRows_;       // environment channels
  NSMutableArray* knobRows_;      // row dictionary per interactive knob
  NSMutableArray* explorerRows_;  // row views for state (not tags)
  NSMutableArray* debugButtons_;
  NSArray* linkTargets_;
  NSString* message_;             // last edit result, shown in the header

  NSSearchField* searchField_;
  NSScrollView* explorerScroll_;
  FlippedView* explorerDoc_;
  NSView* explorerEmpty_;
  NSTextField* status_;
  NSTextField* envSummary_;
  NSTextField* rigStatus_;
  NSPopUpButton* addPopup_;
  NSPopUpButton* presetPopup_;
  NSPopUpButton* rigPopup_;
  NSTextField* rigName_;
  NSTextField* hdriField_;
  NSTextField* ratioFill_;
  NSTextField* ratioRim_;
  NSButton* undoButton_;
  NSButton* redoButton_;
  NSButton* compareButton_;
  NSButton* freezeButton_;
  NSButton* bypassButton_;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (!self) return nil;
  self.drawsBackground = YES;
  self.backgroundColor = [NSColor colorWithCalibratedWhite:0.145 alpha:1.0];
  self.hasVerticalScroller = YES;
  self.autohidesScrollers = YES;
  self.borderType = NSNoBorder;
  document_ = [[FlippedView alloc]
      initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
  document_.autoresizingMask = NSViewWidthSizable;
  self.documentView = document_;
  search_ = @"";
  propertyRows_ = [NSMutableArray array];
  envRows_ = [NSMutableArray array];
  knobRows_ = [NSMutableArray array];
  explorerRows_ = [NSMutableArray array];
  debugButtons_ = [NSMutableArray array];
  linkTargets_ = @[];
  message_ = @"";
  g_lighting_panel = self;
  [self rebuild];
  return self;
}

- (BOOL)isFlipped { return YES; }

- (NSTextField*)label:(NSString*)text
                 frame:(NSRect)frame
                  bold:(BOOL)bold
                  size:(CGFloat)size {
  NSTextField* label = [[NSTextField alloc] initWithFrame:frame];
  label.bezeled = NO;
  label.drawsBackground = NO;
  label.editable = NO;
  label.selectable = NO;
  label.stringValue = text;
  label.font = bold ? [NSFont boldSystemFontOfSize:size]
                    : [NSFont systemFontOfSize:size];
  label.textColor = bold ? [NSColor colorWithCalibratedWhite:0.92 alpha:1.0]
                         : panel_text();
  [document_ addSubview:label];
  return label;
}

- (NSTextField*)wrappedLabel:(NSString*)text
                       frame:(NSRect)frame
                        size:(CGFloat)size
                       color:(NSColor*)color {
  NSTextField* label = [self label:text frame:frame bold:NO size:size];
  label.textColor = color;
  label.lineBreakMode = NSLineBreakByWordWrapping;
  label.maximumNumberOfLines = 0;
  return label;
}

- (void)section:(NSString*)title {
  cursor_ += 8.0;
  NSTextField* label = [self label:[title uppercaseString]
                              frame:NSMakeRect(12, cursor_, 240, 15)
                               bold:YES
                               size:9.5];
  label.textColor = [NSColor colorWithCalibratedRed:0.45 green:0.82 blue:0.95 alpha:1.0];
  NSBox* line = [[NSBox alloc] initWithFrame:NSMakeRect(12, cursor_ + 16, self.bounds.size.width - 24, 1)];
  line.boxType = NSBoxSeparator;
  [document_ addSubview:line];
  cursor_ += 23.0;
}

- (NSButton*)button:(NSString*)title
                tag:(NSInteger)tag
             action:(SEL)action
              frame:(NSRect)frame {
  NSButton* button = [NSButton buttonWithTitle:title target:self action:action];
  button.bezelStyle = NSBezelStyleRounded;
  button.font = [NSFont systemFontOfSize:10.5];
  button.frame = frame;
  button.tag = tag;
  [document_ addSubview:button];
  return button;
}

- (void)rebuild {
  if (!g_state) return;
  const NSPoint origin = self.contentView.bounds.origin;
  for (NSView* view in [document_.subviews copy]) [view removeFromSuperview];
  propertyRows_ = [NSMutableArray array];
  envRows_ = [NSMutableArray array];
  knobRows_ = [NSMutableArray array];
  explorerRows_ = [NSMutableArray array];
  debugButtons_ = [NSMutableArray array];
  searchField_ = nil;
  explorerScroll_ = nil;
  explorerDoc_ = nil;
  explorerEmpty_ = nil;
  status_ = nil;
  envSummary_ = nil;
  rigStatus_ = nil;
  addPopup_ = nil;
  presetPopup_ = nil;
  rigPopup_ = nil;
  rigName_ = nil;
  hdriField_ = nil;
  ratioFill_ = nil;
  ratioRim_ = nil;
  undoButton_ = redoButton_ = compareButton_ = freezeButton_ = bypassButton_ = nil;
  linkTargets_ = link_targets(g_state->scene);
  cursor_ = 10.0;

  [self buildHeader];
  [self buildExplorer];
  [self buildProperties];
  [self buildEnvironment];
  [self buildShadows];
  [self buildRigs];
  [self buildLinking];
  [self buildDebug];

  document_.frame = NSMakeRect(0, 0, self.bounds.size.width,
                               std::max(cursor_ + 16.0, self.bounds.size.height));
  [self.contentView scrollToPoint:origin];
  [self reflectScrolledClipView:self.contentView];
  [self refreshStatus];
}

- (void)buildHeader {
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  NSTextField* title = [self label:@"Lighting Lab"
                              frame:NSMakeRect(12, cursor_, width, 20)
                               bold:YES
                               size:14.0];
  title.textColor = [NSColor colorWithCalibratedWhite:0.96 alpha:1.0];
  cursor_ += 22.0;
  status_ = [self wrappedLabel:@""
                          frame:NSMakeRect(12, cursor_, width, 34)
                           size:10.0
                          color:panel_dim()];
  cursor_ += 38.0;

  addPopup_ = [[NSPopUpButton alloc]
      initWithFrame:NSMakeRect(12, cursor_, width - 66.0, 24)
          pullsDown:NO];
  addPopup_.font = [NSFont systemFontOfSize:10.5];
  NSArray<NSString*>* types = @[
    @"Point Light", @"Spot Light", @"Directional Light", @"Area Light",
    @"Softbox", @"Emissive Object", @"Sun", @"Light Blocker", @"Light Group"
  ];
  for (NSString* type in types) [addPopup_ addItemWithTitle:type];
  addPopup_.toolTip = @"Create a light or lighting helper; the new item is selected";
  [document_ addSubview:addPopup_];
  [self button:@"Add" tag:0 action:@selector(addClicked:)
         frame:NSMakeRect(12 + width - 60.0, cursor_, 60, 24)];
  cursor_ += 30.0;

  const CGFloat half = (width - 6.0) * 0.5;
  undoButton_ = [self button:@"Undo" tag:0 action:@selector(undoClicked:)
                        frame:NSMakeRect(12, cursor_, half, 23)];
  redoButton_ = [self button:@"Redo" tag:0 action:@selector(redoClicked:)
                        frame:NSMakeRect(18 + half, cursor_, half, 23)];
  cursor_ += 27.0;

  bypassButton_ = [self button:@"Before / After" tag:0
                        action:@selector(bypassClicked:)
                         frame:NSMakeRect(12, cursor_, half, 23)];
  bypassButton_.toolTip = @"Render with every light and the environment muted; the document is untouched";
  compareButton_ = [self button:@"Compare A / B" tag:0
                         action:@selector(compareClicked:)
                          frame:NSMakeRect(18 + half, cursor_, half, 23)];
  cursor_ += 27.0;

  [self button:@"Solo Selected" tag:0 action:@selector(soloClicked:)
         frame:NSMakeRect(12, cursor_, half, 23)].toolTip =
      @"Temporarily isolate the selected lights without destroying other settings";
  [self button:@"Clear Solo" tag:0 action:@selector(clearSoloClicked:)
         frame:NSMakeRect(18 + half, cursor_, half, 23)];
  cursor_ += 27.0;

  [self button:@"All On" tag:0 action:@selector(allOnClicked:)
         frame:NSMakeRect(12, cursor_, (width - 12.0) / 3.0, 23)];
  [self button:@"All Off" tag:0 action:@selector(allOffClicked:)
         frame:NSMakeRect(16 + (width - 12.0) / 3.0, cursor_,
                          (width - 12.0) / 3.0, 23)];
  [self button:@"Reset" tag:0 action:@selector(resetClicked:)
         frame:NSMakeRect(20 + 2.0 * (width - 12.0) / 3.0, cursor_,
                          (width - 12.0) / 3.0, 23)];
  cursor_ += 27.0;

  freezeButton_ = [self button:@"Lock Lighting" tag:0
                        action:@selector(freezeClicked:)
                         frame:NSMakeRect(12, cursor_, width, 23)];
  freezeButton_.toolTip =
      @"Freeze every light and environment control while objects are edited";
  cursor_ += 26.0;
}

- (void)buildExplorer {
  [self section:@"1 · Light Explorer"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  searchField_ = [[NSSearchField alloc]
      initWithFrame:NSMakeRect(12, cursor_, width, 24)];
  searchField_.font = [NSFont systemFontOfSize:11.0];
  searchField_.placeholderString = @"Search lights, roles, groups…";
  searchField_.stringValue = search_;
  searchField_.target = self;
  searchField_.action = @selector(searchChanged:);
  if ([searchField_ respondsToSelector:@selector(setSendsSearchStringImmediately:)])
    [searchField_ setSendsSearchStringImmediately:YES];
  [document_ addSubview:searchField_];
  cursor_ += 28.0;

  explorerScroll_ = [[NSScrollView alloc]
      initWithFrame:NSMakeRect(12, cursor_, width, 156)];
  explorerScroll_.drawsBackground = YES;
  explorerScroll_.backgroundColor = [NSColor colorWithCalibratedWhite:0.115 alpha:1.0];
  explorerScroll_.hasVerticalScroller = YES;
  explorerScroll_.autohidesScrollers = YES;
  explorerScroll_.borderType = NSBezelBorder;
  explorerDoc_ = [[FlippedView alloc]
      initWithFrame:NSMakeRect(0, 0, width - 18, 156)];
  explorerDoc_.autoresizingMask = NSViewWidthSizable;
  explorerScroll_.documentView = explorerDoc_;
  [document_ addSubview:explorerScroll_];
  cursor_ += 160.0;
  [self populateExplorer];
}

- (void)buildProperties {
  [self section:@"2 · Selected Light Properties"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  std::vector<tetopath::Item*> lights;
  std::vector<tetopath::Item*> others;
  for (uint64_t id : g_state->selected_lights) {
    if (tetopath::Item* item = tetopath::find_lighting_item(&g_state->scene, id)) {
      if (tetopath::is_light_type(item->type)) lights.push_back(item);
      else others.push_back(item);
    }
  }
  if (lights.empty() && others.empty()) {
    [self wrappedLabel:@"Select a light in the explorer or click its viewport "
                       @"marker. Multi-select with ⌘-click to edit shared values."
                  frame:NSMakeRect(12, cursor_, width, 34)
                   size:10.0
                  color:panel_dim()];
    cursor_ += 38.0;
    return;
  }

  if (!lights.empty()) {
    NSString* header = lights.size() == 1
        ? [NSString stringWithFormat:@"%s · %s", lights[0]->name.c_str(),
                                     lights[0]->type.c_str()]
        : [NSString stringWithFormat:@"%zu lights selected · shared values",
                                     lights.size()];
    NSTextField* name = [self wrappedLabel:header
                                     frame:NSMakeRect(12, cursor_, width, 30)
                                      size:10.5
                                     color:[NSColor colorWithCalibratedWhite:0.90 alpha:1.0]];
    name.font = [NSFont boldSystemFontOfSize:10.5];
    cursor_ += 26.0;

    // A multi-selection only offers a knob when every selected light accepts
    // it; this keeps point-only radius out of a mixed point/area edit.
    auto applies = [&](const tetopath::LightKnobDef& def) {
      for (const tetopath::Item* item : lights)
        if (!tetopath::light_knob_applies(def, *item)) return false;
      return true;
    };
    const char* order[] = {"Transform", "Emission", "Shape", "Contribution"};
    for (const char* section_name : order) {
      bool header_added = false;
      for (const tetopath::LightKnobDef& def : tetopath::light_knob_defs()) {
        if (def.section != section_name || !applies(def)) continue;
        if (!header_added) {
          [self sectionSub:[NSString stringWithUTF8String:section_name]];
          header_added = true;
        }
        [self addKnobRow:def env:NO ids:nil rows:propertyRows_ width:width];
      }
    }
  }

  for (tetopath::Item* item : others) {
    if (item->type == "LightBlocker") {
      [self sectionSub:@"Light Blocker"];
      [self addBlockerEditor:item width:width];
    } else if (item->type == "LightGroup") {
      [self sectionSub:@"Light Group"];
      [self addGroupEditor:item width:width];
    } else if (item->type == "SkyLight") {
      [self wrappedLabel:@"The environment is edited in section 3; it is the "
                         @"sky/HDRI term, not an analytic light."
                  frame:NSMakeRect(12, cursor_, width, 32)
                   size:10.0
                  color:panel_dim()];
      cursor_ += 36.0;
    }
  }
}

- (void)sectionSub:(NSString*)title {
  cursor_ += 5.0;
  NSTextField* label = [self label:title
                              frame:NSMakeRect(12, cursor_, 220, 14)
                               bold:YES
                               size:9.0];
  label.textColor = panel_dim();
  cursor_ += 17.0;
}

- (void)addBlockerEditor:(tetopath::Item*)item width:(CGFloat)width {
  auto value = [&](const char* channel, double def) {
    return g_state->scene.eval_float(*item, channel, def);
  };
  auto vec = [&](const char* channel, tetopath::Vec3 def) {
    return g_state->scene.eval_vec3(*item, channel, def);
  };
  [self addDirectVecRow:@"Center" channel:"position" x:vec("position", {0, 1, 0})
                    id:item->id width:width];
  [self addDirectVecRow:@"Normal" channel:"direction" x:vec("direction", {0, 0, 1})
                    id:item->id width:width];
  [self addDirectNumberRow:@"Width" channel:"width" value:value("width", 2.0)
                        id:item->id width:width min:0.01 max:1000 step:0.05];
  [self addDirectNumberRow:@"Height" channel:"height" value:value("height", 2.0)
                        id:item->id width:width min:0.01 max:1000 step:0.05];
  [self addDirectNumberRow:@"Opacity" channel:"opacity" value:value("opacity", 1.0)
                        id:item->id width:width min:0 max:1 step:0.01];
  NSTextField* note = [self wrappedLabel:
      @"The blocker is a shadow-only flag: it attenuates light visibility and "
      @"does not appear to camera rays."
                                    frame:NSMakeRect(12, cursor_, width, 30)
                                     size:9.5
                                    color:panel_dim()];
  (void)note;
  cursor_ += 34.0;
}

- (void)addGroupEditor:(tetopath::Item*)item width:(CGFloat)width {
  const bool enabled = g_state->scene.eval_bool(*item, "enabled", true);
  NSButton* check = [NSButton checkboxWithTitle:@"Group enabled"
                                         target:self
                                         action:@selector(groupEnabledChanged:)];
  check.frame = NSMakeRect(12, cursor_, width, 20);
  check.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
  check.tag = static_cast<NSInteger>(item->id);
  check.enabled = !g_state->lighting_frozen;
  [document_ addSubview:check];
  cursor_ += 24.0;
  [self addDirectNumberRow:@"Group intensity" channel:"intensity"
                     value:g_state->scene.eval_float(*item, "intensity", 1.0)
                        id:item->id width:width min:0 max:100 step:0.05];
  NSTextField* note = [self wrappedLabel:
      @"Lights whose Group channel names this group are scaled by its "
      @"intensity and turned off with the group."
                                    frame:NSMakeRect(12, cursor_, width, 30)
                                     size:9.5
                                    color:panel_dim()];
  (void)note;
  cursor_ += 34.0;
}

- (void)addDirectVecRow:(NSString*)label
                channel:(const char*)channel
                      x:(tetopath::Vec3)value
                     id:(uint64_t)id
                  width:(CGFloat)width {
  [self label:label frame:NSMakeRect(12, cursor_ + 3, 88, 17) bold:NO size:10.5];
  const CGFloat start = 104.0;
  const CGFloat field_width = std::max(42.0, (width - 92.0 - 8.0) / 3.0);
  for (int i = 0; i < 3; ++i) {
    NSTextField* field = [[NSTextField alloc]
        initWithFrame:NSMakeRect(12 + start + i * (field_width + 4), cursor_,
                                 field_width, 21)];
    field.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                  weight:NSFontWeightRegular];
    field.alignment = NSTextAlignmentRight;
    const double v = i == 0 ? value.x : (i == 1 ? value.y : value.z);
    field.stringValue = format_number(v, false);
    field.delegate = self;
    field.tag = 4000 + static_cast<NSInteger>(id) * 10 + i;
    field.identifier = [NSString stringWithUTF8String:channel];
    field.toolTip = label;
    [document_ addSubview:field];
  }
  cursor_ += 25.0;
}

- (void)addDirectNumberRow:(NSString*)label
                   channel:(const char*)channel
                     value:(double)value
                        id:(uint64_t)id
                     width:(CGFloat)width
                       min:(double)min_value
                       max:(double)max_value
                      step:(double)step {
  [self label:label frame:NSMakeRect(12, cursor_ + 3, 102, 17) bold:NO size:10.5];
  NSTextField* field = [[NSTextField alloc]
      initWithFrame:NSMakeRect(116, cursor_, 58, 21)];
  field.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                weight:NSFontWeightRegular];
  field.alignment = NSTextAlignmentRight;
  field.stringValue = format_number(value, false);
  field.delegate = self;
  field.tag = 5000 + static_cast<NSInteger>(id);
  field.toolTip = label;
  [document_ addSubview:field];
  NSSlider* slider = [[NSSlider alloc]
      initWithFrame:NSMakeRect(180, cursor_ + 1, std::max(40.0, width - 168.0), 19)];
  slider.minValue = min_value;
  slider.maxValue = max_value;
  slider.doubleValue = value;
  slider.target = self;
  slider.action = @selector(directSliderChanged:);
  slider.tag = 5000 + static_cast<NSInteger>(id);
  slider.toolTip = label;
  [document_ addSubview:slider];
  // The channel and range live in the slider's tool tip + tag; the action
  // resolves the item and uses the catalog name stored in identifier.
  slider.identifier = [NSString stringWithUTF8String:channel];
  cursor_ += 25.0;
}

- (void)buildEnvironment {
  [self section:@"3 · Environment Lighting"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  tetopath::Item* sky = tetopath::find_sky_light(&g_state->scene);
  if (!sky) {
    envSummary_ = [self wrappedLabel:@"No environment item. Add one to author "
                                     @"procedural sky, HDRI, background, sun."
                                frame:NSMakeRect(12, cursor_, width, 32)
                                 size:10.0
                                color:panel_dim()];
    cursor_ += 36.0;
    [self button:@"Add Environment" tag:0 action:@selector(addEnvironmentClicked:)
           frame:NSMakeRect(12, cursor_, width, 24)];
    cursor_ += 28.0;
  } else {
    envSummary_ = [self wrappedLabel:@""
                                frame:NSMakeRect(12, cursor_, width, 16)
                                 size:9.5
                                color:panel_dim()];
    cursor_ += 20.0;

    const char* order[] = {"Environment", "HDRI", "Background"};
    for (const char* section_name : order) {
      bool header_added = false;
      for (const tetopath::LightKnobDef& def : tetopath::environment_knob_defs()) {
        if (def.section != section_name) continue;
        if (def.channel == "environment") continue;  // custom path row below
        if (!header_added) {
          [self sectionSub:[NSString stringWithUTF8String:section_name]];
          header_added = true;
        }
        [self addKnobRow:def env:YES ids:nil rows:envRows_ width:width];
      }
    }

    [self sectionSub:@"HDRI"];
    [self label:@"HDRI file" frame:NSMakeRect(12, cursor_ + 3, 92, 17)
            bold:NO size:10.5];
    hdriField_ = [[NSTextField alloc]
        initWithFrame:NSMakeRect(104, cursor_, width - 92.0, 21)];
    hdriField_.font = [NSFont systemFontOfSize:10.0];
    hdriField_.stringValue = ns(g_state->scene.eval_string(*sky, "environment", ""));
    hdriField_.editable = NO;
    hdriField_.selectable = YES;
    hdriField_.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [document_ addSubview:hdriField_];
    cursor_ += 25.0;
    const CGFloat third = (width - 8.0) / 3.0;
    [self button:@"Load…" tag:0 action:@selector(loadHdriClicked:)
           frame:NSMakeRect(12, cursor_, third, 23)];
    [self button:@"Clear" tag:0 action:@selector(clearHdriClicked:)
           frame:NSMakeRect(16 + third, cursor_, third, 23)];
    [self button:@"Reload" tag:0 action:@selector(refreshClicked:)
           frame:NSMakeRect(20 + 2 * third, cursor_, third, 23)];
    cursor_ += 27.0;
  }

  [self sectionSub:@"Sun"];
  tetopath::Item* sun = tetopath::find_sun_light(&g_state->scene);
  if (!sun) {
    [self wrappedLabel:@"No sun item. The environment can still light the scene; "
                       @"add a sun for a directional key with full-visibility shadows."
                frame:NSMakeRect(12, cursor_, width, 30)
                 size:9.5
                color:panel_dim()];
    cursor_ += 34.0;
    [self button:@"Add Sun" tag:0 action:@selector(addSunClicked:)
           frame:NSMakeRect(12, cursor_, width, 23)];
    cursor_ += 27.0;
  } else {
    NSArray* sun_ids = @[[NSNumber numberWithUnsignedLongLong:sun->id]];
    for (const tetopath::LightKnobDef& def : tetopath::light_knob_defs()) {
      if (def.channel == "direction" || def.channel == "intensity" ||
          def.channel == "temperature" || def.channel == "enabled" ||
          def.channel == "shadows" || def.channel == "shadowSoftness")
        [self addKnobRow:def env:NO ids:sun_ids rows:propertyRows_ width:width];
    }
  }
}

- (void)buildShadows {
  [self section:@"4 · Shadows"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  std::vector<const tetopath::Item*> lights;
  for (uint64_t id : g_state->selected_lights)
    if (const tetopath::Item* item = tetopath::find_scene_light(&g_state->scene, id))
      lights.push_back(item);
  if (lights.empty()) {
    [self wrappedLabel:@"Shadows are per light. Select one or more lights to edit "
                       @"cast shadows, softness, samples, and bias."
                frame:NSMakeRect(12, cursor_, width, 30)
                 size:10.0
                color:panel_dim()];
    cursor_ += 34.0;
  } else {
    auto applies = [&](const tetopath::LightKnobDef& def) {
      for (const tetopath::Item* item : lights)
        if (!tetopath::light_knob_applies(def, *item)) return false;
      return true;
    };
    for (const tetopath::LightKnobDef& def : tetopath::light_knob_defs()) {
      if (def.section != "Shadows" || !applies(def)) continue;
      [self addKnobRow:def env:NO ids:nil rows:propertyRows_ width:width];
    }
    const CGFloat half = (width - 6.0) * 0.5;
    [self button:@"Soft Shadows" tag:0 action:@selector(softShadowsClicked:)
           frame:NSMakeRect(12, cursor_, half, 23)];
    [self button:@"Hard Shadows" tag:0 action:@selector(hardShadowsClicked:)
           frame:NSMakeRect(18 + half, cursor_, half, 23)];
    cursor_ += 27.0;
  }
  [self wrappedLabel:
      @"Ray-traced shadows: samples and softness are real controls. There is "
      @"no shadow map resolution, contact-shadow pass, or light-leak overlay "
      @"to expose; those are not faked here."
                frame:NSMakeRect(12, cursor_, width, 42)
                 size:9.5
                color:panel_dim()];
  cursor_ += 46.0;
}

// ── Row plumbing: one catalog row can target a fixed item (sun) or the
// current multi-light selection. The row dictionary owns the control views so
// a refresh can update values without rebuilding the panel.
- (std::vector<uint64_t>)rowIds:(NSDictionary*)row {
  std::vector<uint64_t> ids;
  NSArray* fixed = row[@"ids"];
  if (fixed.count) {
    for (NSNumber* number in fixed)
      ids.push_back(number.unsignedLongLongValue);
  } else if (g_state) {
    ids = g_state->selected_lights;
  }
  return ids;
}

- (BOOL)readRow:(NSDictionary*)row value:(tetopath::Channel*)out {
  if (!g_state) return NO;
  NSString* channel = row[@"channel"];
  if (!channel.length) return NO;
  if ([row[@"env"] boolValue]) {
    tetopath::EnvironmentForm form(&g_state->scene);
    return form.read(channel.UTF8String, out);
  }
  for (uint64_t id : [self rowIds:row]) {
    tetopath::LightForm form(&g_state->scene, id);
    if (form.read(channel.UTF8String, out)) return YES;
  }
  return NO;
}

- (void)writeRow:(NSDictionary*)row
           value:(const tetopath::Channel&)value
      continuous:(BOOL)continuous {
  if (!g_state) return;
  if (g_state->lighting_frozen) {
    NSBeep();
    message_ = @"Lighting is locked";
    [self refreshValues];
    [self refreshStatus];
    return;
  }
  NSString* channel = row[@"channel"];
  if (!channel.length) return;
  tetopath::KnobEdit edit = tetopath::KnobEdit::kOk;
  int written = 0;
  if ([row[@"env"] boolValue]) {
    tetopath::EnvironmentForm form(&g_state->scene);
    edit = form.write(*tetopath::find_environment_knob(channel.UTF8String),
                      value);
    written = edit == tetopath::KnobEdit::kOk ? 1 : 0;
  } else {
    std::vector<uint64_t> ids = [self rowIds:row];
    if (!ids.empty())
      written = tetopath::write_light_channel(&g_state->scene, ids,
                                              channel.UTF8String, value, &edit);
  }

  if (written <= 0) {
    NSBeep();
    switch (edit) {
      case tetopath::KnobEdit::kLocked:
        message_ = @"A selected light is locked";
        break;
      case tetopath::KnobEdit::kLinked:
        message_ = @"Channel is driven by a link";
        break;
      case tetopath::KnobEdit::kNoScene:
        message_ = @"No environment or selected light";
        break;
      default:
        message_ = @"Edit was not applied";
        break;
    }
    [self refreshValues];
    [self refreshStatus];
    return;
  }
  if (edit != tetopath::KnobEdit::kOk)
    message_ = edit == tetopath::KnobEdit::kLocked
                   ? @"Some lights are locked"
                   : @"Some lights rejected the value";
  else
    message_ = @"";
  g_state->lighting_pending_commit = !continuous;
  lighting_apply(g_state, "lighting edit", !continuous, false);
}

- (void)updateRowControls:(NSDictionary*)row {
  tetopath::Channel value;
  if (![self readRow:row value:&value]) return;
  id control = row[@"check"];
  if (control) {
    ((NSButton*)control).state =
        value.type == tetopath::Channel::kBool && value.b
            ? NSControlStateValueOn
            : NSControlStateValueOff;
  }
  NSTextField* field = row[@"field"];
  if (field) {
    NSText* editor = field.currentEditor;
    if (!editor) {
      const int kind = [row[@"kind"] intValue];
      field.stringValue =
          kind == static_cast<int>(tetopath::LightKnobKind::kInt)
              ? [NSString stringWithFormat:@"%lld",
                                           (long long)std::llround(
                                               channel_number(value))]
              : format_number(channel_number(value), false);
    }
  }
  NSSlider* slider = row[@"slider"];
  if (slider) slider.doubleValue = channel_number(value);
  NSPopUpButton* popup = row[@"popup"];
  if (popup && value.type == tetopath::Channel::kString) {
    NSString* text = ns(value.s);
    const NSInteger index = [popup indexOfItemWithTitle:text];
    if (index >= 0) [popup selectItemAtIndex:index];
  }
  NSColorWell* well = row[@"well"];
  if (well && (value.type == tetopath::Channel::kColor ||
               value.type == tetopath::Channel::kVec3))
    well.color = color_for_linear(value.v);
  NSArray<NSTextField*>* fields = row[@"vecFields"];
  if (fields) {
    const double components[3] = {value.v.x, value.v.y, value.v.z};
    for (NSUInteger i = 0; i < fields.count && i < 3; ++i)
      if (!fields[i].currentEditor)
        fields[i].stringValue = format_number(components[i], false);
  }
}

- (void)refreshValues {
  for (NSDictionary* row in [knobRows_ copy]) [self updateRowControls:row];
}

- (void)addKnobRow:(const tetopath::LightKnobDef&)def
              env:(BOOL)env
              ids:(NSArray*)ids
             rows:(NSMutableArray*)rows
            width:(CGFloat)width {
  if (!g_state) return;
  NSMutableDictionary* row = [NSMutableDictionary dictionary];
  row[@"channel"] = ns(def.channel);
  row[@"env"] = @(env);
  row[@"kind"] = @(static_cast<int>(def.kind));
  if (ids.count) row[@"ids"] = ids;
  const NSInteger index = knobRows_.count;
  const NSInteger tag = 61000 + index;
  [knobRows_ addObject:row];
  if (rows) [rows addObject:row];

  tetopath::Channel value = def.default_value;
  [self readRow:row value:&value];

  const CGFloat label_width = 98.0;
  [self label:ns(def.label)
        frame:NSMakeRect(12, cursor_ + 3, label_width, 17)
         bold:NO
         size:10.5];

  switch (def.kind) {
    case tetopath::LightKnobKind::kBool: {
      NSButton* check = [NSButton checkboxWithTitle:@""
                                             target:self
                                             action:@selector(knobBoolChanged:)];
      check.frame = NSMakeRect(112, cursor_ + 1, std::max(80.0, width - 100.0),
                               20);
      check.state = value.type == tetopath::Channel::kBool && value.b
                        ? NSControlStateValueOn
                        : NSControlStateValueOff;
      check.tag = tag;
      check.toolTip = ns(def.help);
      [document_ addSubview:check];
      row[@"check"] = check;
      cursor_ += 24.0;
      break;
    }
    case tetopath::LightKnobKind::kInt:
    case tetopath::LightKnobKind::kFloat:
    case tetopath::LightKnobKind::kPercent: {
      NSTextField* field = [[NSTextField alloc]
          initWithFrame:NSMakeRect(112, cursor_, 62, 21)];
      field.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                    weight:NSFontWeightRegular];
      field.alignment = NSTextAlignmentRight;
      const double number_value = channel_number(value);
      field.stringValue =
          def.kind == tetopath::LightKnobKind::kInt
              ? [NSString stringWithFormat:@"%lld",
                                           (long long)std::llround(number_value)]
              : format_number(number_value, false);
      field.delegate = self;
      field.tag = tag;
      field.toolTip = ns(def.help);
      [document_ addSubview:field];
      row[@"field"] = field;

      NSSlider* slider = [[NSSlider alloc]
          initWithFrame:NSMakeRect(180, cursor_ + 1,
                                   std::max(40.0, width - 168.0), 19)];
      slider.minValue = def.min;
      slider.maxValue = std::max(def.min + 1e-9, def.max);
      slider.doubleValue = number_value;
      slider.continuous = YES;
      slider.target = self;
      slider.action = @selector(knobSliderChanged:);
      slider.tag = tag;
      slider.toolTip = ns(def.help);
      [document_ addSubview:slider];
      row[@"slider"] = slider;
      cursor_ += 25.0;
      break;
    }
    case tetopath::LightKnobKind::kEnum: {
      NSPopUpButton* popup = [[NSPopUpButton alloc]
          initWithFrame:NSMakeRect(112, cursor_, std::max(80.0, width - 100.0),
                                   24)
              pullsDown:NO];
      popup.font = [NSFont systemFontOfSize:10.5];
      for (const std::string& option : def.options)
        [popup addItemWithTitle:ns(option)];
      if (value.type == tetopath::Channel::kString) {
        const NSInteger selected = [popup indexOfItemWithTitle:ns(value.s)];
        if (selected >= 0) [popup selectItemAtIndex:selected];
      }
      popup.target = self;
      popup.action = @selector(knobPopupChanged:);
      popup.tag = tag;
      popup.toolTip = ns(def.help);
      [document_ addSubview:popup];
      row[@"popup"] = popup;
      cursor_ += 28.0;
      break;
    }
    case tetopath::LightKnobKind::kString: {
      NSTextField* field = [[NSTextField alloc]
          initWithFrame:NSMakeRect(112, cursor_, std::max(80.0, width - 100.0),
                                   21)];
      field.font = [NSFont systemFontOfSize:10.5];
      field.stringValue =
          value.type == tetopath::Channel::kString ? ns(value.s) : @"";
      field.tag = tag;
      field.delegate = self;
      field.toolTip = ns(def.help);
      [document_ addSubview:field];
      row[@"field"] = field;
      cursor_ += 25.0;
      break;
    }
    case tetopath::LightKnobKind::kVec3: {
      if (def.color) {
        NSColorWell* well = [[NSColorWell alloc]
            initWithFrame:NSMakeRect(112, cursor_, 54, 24)];
        well.color = color_for_linear(value.v);
        well.tag = tag;
        well.target = self;
        well.action = @selector(knobColorChanged:);
        well.toolTip = ns(def.help);
        [document_ addSubview:well];
        row[@"well"] = well;
        cursor_ += 28.0;
      } else {
        const CGFloat field_width = std::max(44.0, (width - 108.0) / 3.0);
        NSMutableArray* fields = [NSMutableArray array];
        const double components[3] = {value.v.x, value.v.y, value.v.z};
        for (int i = 0; i < 3; ++i) {
          NSTextField* field = [[NSTextField alloc]
              initWithFrame:NSMakeRect(112 + i * (field_width + 4), cursor_,
                                       field_width, 21)];
          field.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                        weight:NSFontWeightRegular];
          field.alignment = NSTextAlignmentRight;
          field.stringValue = format_number(components[i], false);
          field.tag = tag;
          field.identifier =
              [NSString stringWithFormat:@"%@|%d", ns(def.channel), i];
          field.delegate = self;
          field.toolTip = ns(def.help);
          [document_ addSubview:field];
          [fields addObject:field];
        }
        row[@"vecFields"] = fields;
        cursor_ += 25.0;
      }
      break;
    }
  }
}

- (void)knobSliderChanged:(NSSlider*)slider {
  if (!g_state || slider.tag < 61000) return;
  const NSInteger index = slider.tag - 61000;
  if (index < 0 || index >= (NSInteger)knobRows_.count) return;
  NSDictionary* row = knobRows_[index];
  const int kind = [row[@"kind"] intValue];
  const double raw = kind == static_cast<int>(tetopath::LightKnobKind::kInt)
                         ? std::round(slider.doubleValue)
                         : slider.doubleValue;
  NSTextField* field = row[@"field"];
  if (field && !field.currentEditor)
    field.stringValue = kind == static_cast<int>(tetopath::LightKnobKind::kInt)
                            ? [NSString stringWithFormat:@"%lld",
                                                         (long long)raw]
                            : format_number(raw, false);
  if (kind == static_cast<int>(tetopath::LightKnobKind::kInt))
    [self writeRow:row value:channel_int(int(std::llround(raw)))
        continuous:YES];
  else
    [self writeRow:row value:channel_float(raw) continuous:YES];
}

- (void)knobBoolChanged:(NSButton*)button {
  if (!g_state || button.tag < 61000) return;
  const NSInteger index = button.tag - 61000;
  if (index < 0 || index >= (NSInteger)knobRows_.count) return;
  [self writeRow:knobRows_[index]
           value:channel_bool(button.state == NSControlStateValueOn)
      continuous:NO];
}

- (void)knobPopupChanged:(NSPopUpButton*)popup {
  if (!g_state || popup.tag < 61000) return;
  const NSInteger index = popup.tag - 61000;
  if (index < 0 || index >= (NSInteger)knobRows_.count) return;
  [self writeRow:knobRows_[index]
           value:channel_string(popup.titleOfSelectedItem.UTF8String ?: "")
      continuous:NO];
}

- (void)knobColorChanged:(NSColorWell*)well {
  if (!g_state || well.tag < 61000) return;
  const NSInteger index = well.tag - 61000;
  if (index < 0 || index >= (NSInteger)knobRows_.count) return;
  [self writeRow:knobRows_[index]
           value:channel_vec3(linear_for_color(well.color))
      continuous:YES];
}

- (void)controlTextDidEndEditing:(NSNotification*)note {
  if (!g_state) return;
  NSTextField* field = note.object;
  const NSInteger tag = field.tag;
  if (tag >= 61000) {
    const NSInteger index = tag - 61000;
    if (index < 0 || index >= (NSInteger)knobRows_.count) return;
    NSDictionary* row = knobRows_[index];
    const int kind = [row[@"kind"] intValue];
    if (kind == static_cast<int>(tetopath::LightKnobKind::kString) ||
        kind == static_cast<int>(tetopath::LightKnobKind::kEnum)) {
      [self writeRow:row value:channel_string(field.stringValue.UTF8String ?: "")
          continuous:NO];
      return;
    }
    if (kind == static_cast<int>(tetopath::LightKnobKind::kVec3)) {
      NSArray<NSTextField*>* fields = row[@"vecFields"];
      double components[3] = {0, 0, 0};
      for (NSUInteger i = 0; i < fields.count && i < 3; ++i)
        components[i] = std::strtod(fields[i].stringValue.UTF8String ?: "0",
                                    nullptr);
      [self writeRow:row
               value:channel_vec3({components[0], components[1],
                                      components[2]})
          continuous:NO];
      return;
    }
    double value = std::strtod(field.stringValue.UTF8String ?: "0", nullptr);
    if (kind == static_cast<int>(tetopath::LightKnobKind::kInt))
      [self writeRow:row value:channel_int(int(std::llround(value)))
          continuous:NO];
    else
      [self writeRow:row value:channel_float(value) continuous:NO];
    return;
  }
  if (tag >= 5000) {
    const uint64_t id = uint64_t(tag - 5000);
    tetopath::Item* item = tetopath::find_lighting_item(&g_state->scene, id);
    if (!item || !field.identifier.length) return;
    const double value = std::strtod(field.stringValue.UTF8String ?: "0", nullptr);
    tetopath::Channel& channel = item->channel(field.identifier.UTF8String);
    channel.type = tetopath::Channel::kFloat;
    channel.f = value;
    lighting_apply(g_state, "lighting edit", true, false);
    return;
  }
  if (tag >= 4000) {
    const uint64_t id = uint64_t((tag - 4000) / 10);
    const int axis = int((tag - 4000) % 10);
    if (axis < 0 || axis > 2) return;
    tetopath::Item* item = tetopath::find_lighting_item(&g_state->scene, id);
    if (!item) return;
    tetopath::Vec3 value = g_state->scene.eval_vec3(*item, "position",
                                                    {0, 0, 0});
    const double component =
        std::strtod(field.stringValue.UTF8String ?: "0", nullptr);
    if (axis == 0) value.x = component;
    if (axis == 1) value.y = component;
    if (axis == 2) value.z = component;
    const char* channel_name =
        field.identifier.length ? field.identifier.UTF8String : "position";
    tetopath::Channel& channel = item->channel(channel_name);
    channel.type = tetopath::Channel::kVec3;
    channel.v = value;
    lighting_apply(g_state, "lighting edit", true, false);
  }
}

- (void)buildRigs {
  [self section:@"5 · Rigs & Presets"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);

  presetPopup_ = [[NSPopUpButton alloc]
      initWithFrame:NSMakeRect(12, cursor_, width - 70.0, 24)
          pullsDown:NO];
  presetPopup_.font = [NSFont systemFontOfSize:10.5];
  for (const tetopath::LightPreset& preset : tetopath::light_presets())
    [presetPopup_ addItemWithTitle:ns(preset.name)];
  presetPopup_.toolTip =
      @"Presets replace only the lighting items; geometry, materials, and the camera stay";
  [document_ addSubview:presetPopup_];
  [self button:@"Apply" tag:0 action:@selector(applyPresetClicked:)
         frame:NSMakeRect(12 + width - 64.0, cursor_, 64, 24)];
  cursor_ += 29.0;

  [self label:@"Fill ratio" frame:NSMakeRect(12, cursor_ + 3, 88, 17)
          bold:NO size:10.5];
  ratioFill_ = [[NSTextField alloc]
      initWithFrame:NSMakeRect(104, cursor_, 60, 21)];
  ratioFill_.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                    weight:NSFontWeightRegular];
  ratioFill_.alignment = NSTextAlignmentRight;
  ratioFill_.stringValue = @"0.35";
  ratioFill_.delegate = self;
  ratioFill_.tag = 500;  // handled by the ratio action, not controlTextDidEndEditing
  [document_ addSubview:ratioFill_];
  cursor_ += 25.0;
  [self label:@"Rim ratio" frame:NSMakeRect(12, cursor_ + 3, 88, 17)
          bold:NO size:10.5];
  ratioRim_ = [[NSTextField alloc]
      initWithFrame:NSMakeRect(104, cursor_, 60, 21)];
  ratioRim_.font = [NSFont monospacedDigitSystemFontOfSize:10.5
                                                   weight:NSFontWeightRegular];
  ratioRim_.alignment = NSTextAlignmentRight;
  ratioRim_.stringValue = @"0.7";
  ratioRim_.tag = 500;
  [document_ addSubview:ratioRim_];
  cursor_ += 25.0;
  [self button:@"Apply Key / Fill / Rim Ratios" tag:0
         action:@selector(applyRatioClicked:)
          frame:NSMakeRect(12, cursor_, width, 23)];
  [self wrappedLabel:
      @"Ratios scale Fill and Rim lights against the strongest Key (exposure "
      @"folded in). They do not relabel lights; set Role per light under Linking."
            frame:NSMakeRect(12, cursor_ + 26.0, width, 30)
             size:9.0
            color:panel_dim()];
  cursor_ += 60.0;

  [self sectionSub:@"Rig library"];
  rigPopup_ = [[NSPopUpButton alloc]
      initWithFrame:NSMakeRect(12, cursor_, width, 24)
          pullsDown:NO];
  rigPopup_.font = [NSFont systemFontOfSize:10.5];
  for (const tetopath::LightRig& rig : g_state->light_rigs)
    [rigPopup_ addItemWithTitle:ns(rig.name)];
  if (g_state->light_rigs.empty()) {
    [rigPopup_ addItemWithTitle:@"No saved rigs"];
    rigPopup_.enabled = NO;
  }
  [document_ addSubview:rigPopup_];
  cursor_ += 29.0;

  rigName_ = [[NSTextField alloc]
      initWithFrame:NSMakeRect(12, cursor_, width, 21)];
  rigName_.font = [NSFont systemFontOfSize:10.5];
  rigName_.stringValue =
      ns(unique_rig_name(*g_state, "Lighting Rig"));
  rigName_.delegate = self;
  rigName_.tag = 501;
  rigName_.toolTip = @"Name used when saving or renaming a rig";
  [document_ addSubview:rigName_];
  cursor_ += 25.0;

  const CGFloat half = (width - 6.0) * 0.5;
  [self button:@"Save Rig" tag:0 action:@selector(saveRigClicked:)
         frame:NSMakeRect(12, cursor_, half, 23)];
  [self button:@"Apply Rig" tag:0 action:@selector(applyRigClicked:)
         frame:NSMakeRect(18 + half, cursor_, half, 23)];
  cursor_ += 27.0;
  [self button:@"Rename" tag:0 action:@selector(renameRigClicked:)
         frame:NSMakeRect(12, cursor_, half, 23)];
  [self button:@"Duplicate" tag:0 action:@selector(duplicateRigClicked:)
         frame:NSMakeRect(18 + half, cursor_, half, 23)];
  cursor_ += 27.0;
  [self button:@"Delete" tag:0 action:@selector(deleteRigClicked:)
         frame:NSMakeRect(12, cursor_, half, 23)];
  [self button:@"Export…" tag:0 action:@selector(exportRigClicked:)
         frame:NSMakeRect(18 + half, cursor_, half, 23)];
  cursor_ += 27.0;
  [self button:@"Import Rig…" tag:0 action:@selector(importRigClicked:)
         frame:NSMakeRect(12, cursor_, width, 23)];
  cursor_ += 27.0;

  rigStatus_ = [self wrappedLabel:@""
                            frame:NSMakeRect(12, cursor_, width, 32)
                             size:9.0
                            color:panel_dim()];
  cursor_ += 36.0;
}

- (void)buildLinking {
  [self section:@"6 · Linking & Groups"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  std::vector<tetopath::Item*> lights;
  for (uint64_t id : g_state->selected_lights)
    if (tetopath::Item* item = tetopath::find_scene_light(&g_state->scene, id))
      lights.push_back(item);
  if (lights.empty()) {
    [self wrappedLabel:@"Select one or more lights to label roles, join a group, "
                       @"or link them to objects and collections."
                frame:NSMakeRect(12, cursor_, width, 30)
                 size:10.0
                color:panel_dim()];
    cursor_ += 34.0;
    return;
  }

  auto applies = [&](const tetopath::LightKnobDef& def) {
    for (const tetopath::Item* item : lights)
      if (!tetopath::light_knob_applies(def, *item)) return false;
    return true;
  };
  for (const tetopath::LightKnobDef& def : tetopath::light_knob_defs()) {
    if (def.section != "Linking" || !applies(def)) continue;
    [self addKnobRow:def env:NO ids:nil rows:propertyRows_ width:width];
  }

  if (lights.size() == 1 && linkTargets_.count) {
    tetopath::Item* item = lights[0];
    const std::string id_text = std::to_string(item->id);
    const std::string include =
        g_state->scene.eval_string(*item, "include", "");
    const std::string exclude =
        g_state->scene.eval_string(*item, "exclude", "");
    auto has_token = [](const std::string& list, NSString* target) {
      NSString* wanted = [target lowercaseString];
      for (const std::string& token : tetopath::split_light_link_list(list))
        if ([[ns(token) lowercaseString] isEqualToString:wanted]) return true;
      return false;
    };
    [self sectionSub:@"Quick include / exclude"];
    NSUInteger shown = 0;
    for (NSString* target in linkTargets_) {
      if (shown >= 18) break;
      const bool in_include = has_token(include, target);
      const bool in_exclude = has_token(exclude, target);
      NSButton* check = [NSButton checkboxWithTitle:target target:self
                                            action:@selector(linkTargetToggled:)];
      check.frame = NSMakeRect(12, cursor_, width, 19);
      check.font = [NSFont systemFontOfSize:10.0];
      check.state = (in_include || in_exclude) ? NSControlStateValueOn
                                               : NSControlStateValueOff;
      check.tag = static_cast<NSInteger>(shown);
      check.identifier = [NSString
          stringWithFormat:@"%s|%s", in_exclude ? "exclude" : "include",
                           id_text.c_str()];
      check.toolTip = in_exclude
                          ? @"Excluded: light is removed from this object/collection"
                          : @"Included: light affects this object/collection";
      [document_ addSubview:check];
      ++shown;
      cursor_ += 21.0;
    }
    if (linkTargets_.count > shown) {
      [self wrappedLabel:[NSString stringWithFormat:
                                     @"%lu more names — use the Include/Exclude "
                                     @"fields above for the full list.",
                                     (unsigned long)(linkTargets_.count - shown)]
                    frame:NSMakeRect(12, cursor_, width, 28)
                     size:9.0
                    color:panel_dim()];
      cursor_ += 32.0;
    }
  }

  [self wrappedLabel:
      @"Linking is evaluated by the CPU transport. The Metal backend falls back "
      @"to CPU for linked lights instead of rendering a different image."
            frame:NSMakeRect(12, cursor_, width, 34)
             size:9.0
            color:panel_dim()];
  cursor_ += 38.0;
}

- (void)buildDebug {
  [self section:@"7 · Debug & Diagnostics"];
  const CGFloat width = std::max(220.0, self.bounds.size.width - 24.0);
  struct Toggle {
    const char* label;
    bool AppState::*field;
  };
  const Toggle toggles[8] = {
      {"Light positions", &AppState::dbg_light_positions},
      {"Directions / aim", &AppState::dbg_light_directions},
      {"Spot cones", &AppState::dbg_light_cones},
      {"Influence ranges", &AppState::dbg_light_ranges},
      {"Shadow coverage (analytic)", &AppState::dbg_shadow_coverage},
      {"Overexposure", &AppState::dbg_overexposure},
      {"Unlit objects", &AppState::dbg_unlit},
      {"Excluded / linked-out objects", &AppState::dbg_linked_out},
  };
  for (int i = 0; i < 8; ++i) {
    NSButton* check = [NSButton checkboxWithTitle:ns(toggles[i].label)
                                           target:self
                                           action:@selector(debugToggled:)];
    check.frame = NSMakeRect(12, cursor_, width, 20);
    check.font = [NSFont systemFontOfSize:10.0];
    check.state = g_state->*(toggles[i].field) ? NSControlStateValueOn
                                               : NSControlStateValueOff;
    check.tag = i;
    [document_ addSubview:check];
    [debugButtons_ addObject:check];
    cursor_ += 22.0;
  }
  cursor_ += 4.0;
  [self button:@"Solo Selected Lights" tag:0 action:@selector(soloClicked:)
         frame:NSMakeRect(12, cursor_, width, 23)];
  cursor_ += 27.0;
  [self wrappedLabel:
      @"Overlays are viewport diagnostics over the render, not extra passes. "
      @"Shadow coverage shows ray-traced visibility hints; there is no shadow "
      @"map or contact-shadow buffer to visualise."
            frame:NSMakeRect(12, cursor_, width, 40)
             size:9.0
            color:panel_dim()];
  cursor_ += 44.0;
}

- (void)populateExplorer {
  if (!g_state || !explorerDoc_) return;
  for (NSView* view in [explorerDoc_.subviews copy]) [view removeFromSuperview];
  [explorerRows_ removeAllObjects];
  const CGFloat width = std::max(150.0, explorerDoc_.bounds.size.width);
  std::vector<tetopath::Item*> rows;
  if (tetopath::Item* env = tetopath::find_sky_light(&g_state->scene))
    rows.push_back(env);
  for (tetopath::Item* light : tetopath::scene_lights(&g_state->scene))
    rows.push_back(light);
  for (tetopath::Item* group : tetopath::scene_light_groups(&g_state->scene))
    rows.push_back(group);
  for (tetopath::Item* blocker : tetopath::scene_blockers(&g_state->scene))
    rows.push_back(blocker);

  NSString* query = [search_ lowercaseString];
  CGFloat y = 2.0;
  for (tetopath::Item* item : rows) {
    NSString* haystack = [NSString
        stringWithFormat:@"%s %s %s %s", item->name.c_str(), item->type.c_str(),
                         g_state->scene.eval_string(*item, "role", "").c_str(),
                         g_state->scene.eval_string(*item, "group", "").c_str()];
    if (query.length &&
        [[haystack lowercaseString] rangeOfString:query].location == NSNotFound)
      continue;

    LightingRowView* row = [[LightingRowView alloc]
        initWithFrame:NSMakeRect(0, y, width, 26)];
    row.selected = std::find(g_state->selected_lights.begin(),
                             g_state->selected_lights.end(),
                             item->id) != g_state->selected_lights.end();

    NSTextField* badge = [NSTextField labelWithString:light_badge(item->type)];
    badge.frame = NSMakeRect(6, 5, 18, 16);
    badge.font = [NSFont boldSystemFontOfSize:11.0];
    badge.textColor = role_color(
        g_state->scene.eval_string(*item, "role", ""));
    badge.alignment = NSTextAlignmentCenter;
    [row addSubview:badge];

    NSButton* title = [NSButton buttonWithTitle:ns(item->name)
                                        target:self
                                        action:@selector(explorerRowClicked:)];
    title.bordered = NO;
    title.font = [NSFont systemFontOfSize:10.5];
    title.alignment = NSTextAlignmentLeft;
    title.frame = NSMakeRect(26, 1, std::max(60.0, width - 92.0), 24);
    title.tag = static_cast<NSInteger>(item->id);
    title.toolTip = [NSString stringWithFormat:@"%s · %s", item->name.c_str(),
                                               item->type.c_str()];
    [row addSubview:title];

    NSString* role = ns(g_state->scene.eval_string(*item, "role", "Other"));
    NSTextField* role_label = [NSTextField labelWithString:role];
    role_label.frame = NSMakeRect(width - 66.0, 5, 44, 16);
    role_label.font = [NSFont systemFontOfSize:8.5];
    role_label.textColor = panel_dim();
    role_label.alignment = NSTextAlignmentRight;
    [row addSubview:role_label];

    if (tetopath::is_light_type(item->type)) {
      NSButton* enabled = [NSButton checkboxWithTitle:@""
                                               target:self
                                               action:@selector(rowEnabledToggled:)];
      enabled.frame = NSMakeRect(width - 24.0, 4, 16, 17);
      enabled.state = g_state->scene.eval_bool(*item, "enabled", true)
                          ? NSControlStateValueOn
                          : NSControlStateValueOff;
      enabled.tag = static_cast<NSInteger>(item->id);
      enabled.toolTip = @"Enable / disable this light (visibility)";
      [row addSubview:enabled];

      NSButton* solo = [NSButton buttonWithTitle:@"S" target:self
                                         action:@selector(rowSoloClicked:)];
      [solo setButtonType:NSButtonTypeToggle];
      solo.bezelStyle = NSBezelStyleInline;
      solo.font = [NSFont boldSystemFontOfSize:8.5];
      solo.frame = NSMakeRect(width - 40.0, 4, 16, 17);
      solo.state = g_state->scene.eval_bool(*item, "solo", false)
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
      solo.tag = static_cast<NSInteger>(item->id);
      solo.toolTip = @"Solo: isolate this light without losing other settings";
      [row addSubview:solo];

      NSButton* lock = [NSButton buttonWithTitle:@"L" target:self
                                         action:@selector(rowLockClicked:)];
      [lock setButtonType:NSButtonTypeToggle];
      lock.bezelStyle = NSBezelStyleInline;
      lock.font = [NSFont boldSystemFontOfSize:8.5];
      lock.frame = NSMakeRect(width - 56.0, 4, 16, 17);
      lock.state = g_state->scene.eval_bool(*item, "locked", false)
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
      lock.tag = static_cast<NSInteger>(item->id);
      lock.toolTip = @"Lock this light's properties";
      [row addSubview:lock];
    }

    [explorerDoc_ addSubview:row];
    NSMutableDictionary* entry = [NSMutableDictionary dictionary];
    entry[@"view"] = row;
    entry[@"id"] = @(item->id);
    NSMutableArray<NSButton*>* row_buttons = [NSMutableArray array];
    for (NSView* view in row.subviews)
      if ([view isKindOfClass:[NSButton class]]) [row_buttons addObject:(NSButton*)view];
    entry[@"buttons"] = row_buttons;
    [explorerRows_ addObject:entry];
    y += 26.0;
  }

  if (explorerRows_.count == 0) {
    NSTextField* empty = [NSTextField labelWithString:
        query.length ? @"No light matches the search."
                     : @"No lighting items yet — add one above."];
    empty.frame = NSMakeRect(8, 8, width - 16, 18);
    empty.font = [NSFont systemFontOfSize:10.0];
    empty.textColor = panel_dim();
    [explorerDoc_ addSubview:empty];
    y = 34.0;
  }
  explorerDoc_.frame =
      NSMakeRect(0, 0, width, std::max(y + 2.0, explorerScroll_.contentSize.height));
}

- (void)searchChanged:(NSSearchField*)field {
  search_ = field.stringValue ?: @"";
  [self populateExplorer];
  [self refreshStatus];
}

- (void)explorerRowClicked:(NSButton*)button {
  if (!g_state) return;
  const uint64_t id = uint64_t(button.tag);
  if (!tetopath::find_lighting_item(&g_state->scene, id)) return;
  const NSEventModifierFlags flags =
      NSApp.currentEvent ? NSApp.currentEvent.modifierFlags : 0;
  const bool toggle = (flags & (NSEventModifierFlagCommand |
                                NSEventModifierFlagShift)) != 0;
  auto found = std::find(g_state->selected_lights.begin(),
                         g_state->selected_lights.end(), id);
  if (toggle) {
    if (found == g_state->selected_lights.end())
      g_state->selected_lights.push_back(id);
    else
      g_state->selected_lights.erase(found);
  } else {
    g_state->selected_lights = {id};
  }
  message_ = @"";
  [self rebuild];
}

- (void)rowEnabledToggled:(NSButton*)button {
  if (!g_state) return;
  if (g_state->lighting_frozen) {
    NSBeep();
    [self rebuild];
    return;
  }
  if (tetopath::set_light_enabled(&g_state->scene, uint64_t(button.tag),
                                  button.state == NSControlStateValueOn))
    lighting_commit(g_state, "lighting visibility", true);
}

- (void)rowSoloClicked:(NSButton*)button {
  if (!g_state) return;
  if (tetopath::set_light_solo(&g_state->scene, uint64_t(button.tag),
                               button.state == NSControlStateValueOn))
    lighting_commit(g_state, "lighting solo", true);
}

- (void)rowLockClicked:(NSButton*)button {
  if (!g_state) return;
  if (tetopath::set_light_locked(&g_state->scene, uint64_t(button.tag),
                                 button.state == NSControlStateValueOn))
    lighting_commit(g_state, "lighting lock", true);
}

- (void)linkTargetToggled:(NSButton*)button {
  if (!g_state || !button.identifier.length) return;
  NSArray* parts = [button.identifier componentsSeparatedByString:@"|"];
  if (parts.count != 2) return;
  const std::string channel = [parts[0] UTF8String];
  const uint64_t id = std::strtoull([parts[1] UTF8String], nullptr, 10);
  tetopath::Item* item = tetopath::find_scene_light(&g_state->scene, id);
  if (!item || button.tag < 0 || button.tag >= (NSInteger)linkTargets_.count)
    return;
  NSString* target = linkTargets_[button.tag];
  const std::string list = g_state->scene.eval_string(*item, channel, "");
  const std::string updated = tetopath::toggle_light_link_token(
      list, target.UTF8String ?: "",
      button.state == NSControlStateValueOn);
  tetopath::LightForm form(&g_state->scene, id);
  if (form.write_string(channel, updated) == tetopath::KnobEdit::kOk)
    lighting_apply(g_state, "lighting linking", true, true);
}

- (void)debugToggled:(NSButton*)button {
  if (!g_state) return;
  bool* values[8] = {
      &g_state->dbg_light_positions, &g_state->dbg_light_directions,
      &g_state->dbg_light_cones, &g_state->dbg_light_ranges,
      &g_state->dbg_shadow_coverage, &g_state->dbg_overexposure,
      &g_state->dbg_unlit, &g_state->dbg_linked_out};
  if (button.tag >= 0 && button.tag < 8)
    *values[button.tag] = button.state == NSControlStateValueOn;
  save_lighting_debug_prefs(g_state);
  if (g_view) [g_view setNeedsDisplay:YES];
}

- (void)addClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  const NSInteger index = addPopup_ ? addPopup_.indexOfSelectedItem : 0;
  std::string type;
  std::string name;
  switch (index) {
    case 0: type = "PointLight"; break;
    case 1: type = "SpotLight"; break;
    case 2: type = "DirectionalLight"; break;
    case 3: type = "AreaLight"; break;
    case 4: type = "AreaLight"; name = "Softbox"; break;
    case 5: type = "EmissiveObject"; break;
    default: break;
  }
  std::string error;
  tetopath::Item* created = nullptr;
  if (index == 6) {
    created = tetopath::ensure_sun_light(&g_state->scene, &error);
  } else if (index == 7) {
    created = tetopath::add_light_blocker(&g_state->scene, "Flag", {0, 1.5, 0},
                                          {0, 0, 1}, 2.0, 2.0, 1.0, &error);
  } else if (index == 8) {
    created = tetopath::add_light_group(&g_state->scene, "Light Group", &error);
  } else if (!type.empty()) {
    created = tetopath::add_scene_light(&g_state->scene, type, name, &error);
  }
  if (!created) {
    if (!error.empty()) show_alert(self.window, @"Lighting", ns(error));
    return;
  }
  g_state->selected_lights = {created->id};
  lighting_commit(g_state, "add light", true);
}

- (void)addEnvironmentClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  std::string error;
  tetopath::Item* item = tetopath::ensure_sky_light(&g_state->scene, &error);
  if (!item) {
    show_alert(self.window, @"Environment", ns(error));
    return;
  }
  g_state->selected_lights = {item->id};
  lighting_commit(g_state, "add environment", true);
}

- (void)addSunClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  std::string error;
  tetopath::Item* item = tetopath::ensure_sun_light(&g_state->scene, &error);
  if (!item) {
    show_alert(self.window, @"Sun", ns(error));
    return;
  }
  g_state->selected_lights = {item->id};
  lighting_commit(g_state, "add sun", true);
}

- (void)allOnClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  if (tetopath::set_all_lights_enabled(&g_state->scene, true) == 0) {
    NSBeep();
    return;
  }
  lighting_commit(g_state, "lights on", true);
}

- (void)allOffClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  if (tetopath::set_all_lights_enabled(&g_state->scene, false) == 0) {
    NSBeep();
    return;
  }
  lighting_commit(g_state, "lights off", true);
}

- (void)resetClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  tetopath::reset_scene_lighting(&g_state->scene);
  tetopath::reset_scene_environment(&g_state->scene);
  lighting_commit(g_state, "reset lighting", true);
}

- (void)soloClicked:(id)sender {
  (void)sender;
  if (!g_state || g_state->selected_lights.empty()) {
    NSBeep();
    message_ = @"Select a light to solo";
    [self refreshStatus];
    return;
  }
  tetopath::clear_light_solo(&g_state->scene);
  int soloed = 0;
  for (uint64_t id : g_state->selected_lights)
    if (tetopath::set_light_solo(&g_state->scene, id, true)) ++soloed;
  if (soloed == 0) {
    NSBeep();
    return;
  }
  lighting_commit(g_state, "lighting solo", true);
}

- (void)clearSoloClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  if (tetopath::clear_light_solo(&g_state->scene) == 0) {
    NSBeep();
    return;
  }
  lighting_commit(g_state, "clear solo", true);
}

- (void)freezeClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  lighting_set_frozen(g_state, !g_state->lighting_frozen);
  message_ = g_state->lighting_frozen ? @"Lighting controls locked" : @"";
  [self refreshStatus];
}

- (void)bypassClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  toggle_lighting_bypass(g_state);
  message_ = g_state->lighting_bypass ? @"Before: lights muted" : @"After: live lighting";
  [self refreshStatus];
}

- (void)compareClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  if (!g_state->has_preset_compare) {
    NSBeep();
    message_ = @"Apply a preset first to compare A/B";
    [self refreshStatus];
    return;
  }
  lighting_toggle_compare(g_state);
  message_ = g_state->compare_showing_b ? @"Showing preset B" : @"Showing original A";
  [self refreshStatus];
}

- (void)undoClicked:(id)sender {
  (void)sender;
  if (g_state) lighting_undo(g_state);
}

- (void)redoClicked:(id)sender {
  (void)sender;
  if (g_state) lighting_redo(g_state);
}

- (void)refreshClicked:(id)sender {
  (void)sender;
  if (g_state) start_render(g_state, "lighting refresh");
}

- (void)loadHdriClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.message = @"Choose a Radiance .hdr environment map";
  panel.allowedFileTypes = @[ @"hdr" ];
  __weak LightingPanel* weak_self = self;
  [panel beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse result) {
                 LightingPanel* strong_self = weak_self;
                 if (!strong_self || result != NSModalResponseOK || !panel.URL ||
                     !g_state)
                   return;
                 std::string error;
                 tetopath::Item* sky =
                     tetopath::ensure_sky_light(&g_state->scene, &error);
                 if (!sky) {
                   show_alert(strong_self.window, @"HDRI", ns(error));
                   return;
                 }
                 tetopath::EnvironmentForm form(&g_state->scene);
                 if (form.set_hdri(panel.URL.path.UTF8String ?: "") !=
                     tetopath::KnobEdit::kOk) {
                   show_alert(strong_self.window, @"HDRI",
                              @"The environment channel is linked and cannot be "
                              @"written from this panel.");
                   return;
                 }
                 lighting_apply(g_state, "lighting HDRI", true, true);
               }];
}

- (void)clearHdriClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  tetopath::EnvironmentForm form(&g_state->scene);
  if (!form.bound()) {
    NSBeep();
    return;
  }
  form.set_hdri("");
  lighting_apply(g_state, "lighting HDRI", true, true);
}

- (void)softShadowsClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  std::vector<uint64_t> ids = g_state->selected_lights;
  if (ids.empty())
    for (tetopath::Item* item : tetopath::scene_lights(&g_state->scene))
      ids.push_back(item->id);
  int written = 0;
  for (uint64_t id : ids) {
    tetopath::LightForm form(&g_state->scene, id);
    if (form.write_number("shadowSoftness", 0.8) == tetopath::KnobEdit::kOk)
      ++written;
    form.write_number("shadowSamples", 8);
  }
  if (written == 0) {
    NSBeep();
    return;
  }
  lighting_apply(g_state, "soft shadows", true, true);
}

- (void)hardShadowsClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  std::vector<uint64_t> ids = g_state->selected_lights;
  if (ids.empty())
    for (tetopath::Item* item : tetopath::scene_lights(&g_state->scene))
      ids.push_back(item->id);
  int written = 0;
  for (uint64_t id : ids) {
    tetopath::LightForm form(&g_state->scene, id);
    if (form.write_number("shadowSoftness", 0.0) == tetopath::KnobEdit::kOk)
      ++written;
    form.write_number("shadowSamples", 1);
  }
  if (written == 0) {
    NSBeep();
    return;
  }
  lighting_apply(g_state, "hard shadows", true, true);
}

- (void)groupEnabledChanged:(NSButton*)button {
  if (!g_state) return;
  tetopath::Item* item =
      tetopath::find_lighting_item(&g_state->scene, uint64_t(button.tag));
  if (!item || item->type != "LightGroup") return;
  tetopath::Channel& channel = item->channel("enabled");
  channel.type = tetopath::Channel::kBool;
  channel.b = button.state == NSControlStateValueOn;
  lighting_apply(g_state, "light group", true, false);
}

- (void)directSliderChanged:(NSSlider*)slider {
  if (!g_state || slider.tag < 5000) return;
  tetopath::Item* item =
      tetopath::find_lighting_item(&g_state->scene, uint64_t(slider.tag - 5000));
  if (!item || !slider.identifier.length) return;
  tetopath::Channel& channel = item->channel(slider.identifier.UTF8String);
  channel.type = tetopath::Channel::kFloat;
  channel.f = slider.doubleValue;
  lighting_apply(g_state, "lighting edit", false, false);
}

- (void)applyPresetClicked:(id)sender {
  (void)sender;
  if (!g_state || !presetPopup_) return;
  const NSInteger index = presetPopup_.indexOfSelectedItem;
  const auto& presets = tetopath::light_presets();
  if (index < 0 || index >= (NSInteger)presets.size()) return;
  std::string error;
  if (!lighting_apply_preset(g_state, presets[index].id, &error)) {
    show_alert(self.window, @"Lighting preset", ns(error));
    return;
  }
  message_ = [NSString stringWithFormat:@"Applied %@", ns(presets[index].name)];
  [self refreshStatus];
}

- (void)applyRatioClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  const double fill =
      std::strtod(ratioFill_.stringValue.UTF8String ?: "0", nullptr);
  const double rim =
      std::strtod(ratioRim_.stringValue.UTF8String ?: "0", nullptr);
  if (tetopath::apply_light_role_ratios(&g_state->scene, fill, rim) == 0) {
    NSBeep();
    message_ = @"No enabled Key/Fill/Rim lights to balance";
    [self refreshStatus];
    return;
  }
  lighting_commit(g_state, "lighting ratios", true);
}

- (void)saveRigClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  std::string path;
  std::string error;
  NSString* name = rigName_.stringValue;
  if (!save_lighting_rig_to_library(
          g_state, name.UTF8String ?: "Lighting Rig", &path, &error)) {
    show_alert(self.window, @"Save rig", ns(error));
    return;
  }
  message_ = @"Rig saved";
  [self rebuild];
}

- (void)applyRigClicked:(id)sender {
  (void)sender;
  if (!g_state || !rigPopup_ || g_state->light_rigs.empty()) {
    NSBeep();
    return;
  }
  const NSInteger index = rigPopup_.indexOfSelectedItem;
  if (index < 0 || index >= (NSInteger)g_state->light_rigs.size()) return;
  std::string error;
  if (!tetopath::apply_light_rig(&g_state->scene,
                                 g_state->light_rigs[index], &error)) {
    show_alert(self.window, @"Apply rig", ns(error));
    return;
  }
  g_state->selected_lights.clear();
  lighting_commit(g_state, "lighting rig", true);
}

- (void)renameRigClicked:(id)sender {
  (void)sender;
  if (!g_state || !rigPopup_ || g_state->light_rigs.empty()) {
    NSBeep();
    return;
  }
  const NSInteger index = rigPopup_.indexOfSelectedItem;
  if (index < 0 || index >= (NSInteger)g_state->light_rigs.size()) return;
  NSString* name = rigName_.stringValue;
  if (!name.length) {
    NSBeep();
    return;
  }
  const std::string desired = name.UTF8String;
  for (size_t i = 0; i < g_state->light_rigs.size(); ++i)
    if (i != size_t(index) && g_state->light_rigs[i].name == desired) {
      show_alert(self.window, @"Rename rig", @"That rig name is already used.");
      return;
    }
  g_state->light_rigs[index].name = desired;
  std::string error;
  if (index < (NSInteger)g_state->light_rig_files.size()) {
    if (!tetopath::save_light_rig(g_state->light_rigs[index],
                                  g_state->light_rig_files[index], &error)) {
      show_alert(self.window, @"Rename rig", ns(error));
      return;
    }
  }
  message_ = @"Rig renamed";
  [self rebuild];
}

- (void)duplicateRigClicked:(id)sender {
  (void)sender;
  if (!g_state || !rigPopup_ || g_state->light_rigs.empty()) {
    NSBeep();
    return;
  }
  const NSInteger index = rigPopup_.indexOfSelectedItem;
  if (index < 0 || index >= (NSInteger)g_state->light_rigs.size()) return;
  tetopath::LightRig copy = g_state->light_rigs[index];
  copy.name = unique_rig_name(*g_state, copy.name + " Copy");
  std::string path = lighting_rig_directory() + "/" +
                     safe_file_stem(copy.name) + ".json";
  for (int i = 2; i < 10000; ++i) {
    std::ifstream probe(path);
    if (!probe.good()) break;
    path = lighting_rig_directory() + "/" + safe_file_stem(copy.name) + "-" +
           std::to_string(i) + ".json";
  }
  std::string error;
  if (!tetopath::save_light_rig(copy, path, &error)) {
    show_alert(self.window, @"Duplicate rig", ns(error));
    return;
  }
  g_state->light_rigs.push_back(std::move(copy));
  g_state->light_rig_files.push_back(path);
  message_ = @"Rig duplicated";
  [self rebuild];
}

- (void)deleteRigClicked:(id)sender {
  (void)sender;
  if (!g_state || !rigPopup_ || g_state->light_rigs.empty()) {
    NSBeep();
    return;
  }
  const NSInteger index = rigPopup_.indexOfSelectedItem;
  if (index < 0 || index >= (NSInteger)g_state->light_rigs.size()) return;
  std::string error;
  if (!delete_lighting_rig(g_state, size_t(index), &error)) {
    show_alert(self.window, @"Delete rig", ns(error));
    return;
  }
  message_ = @"Rig deleted";
  [self rebuild];
}

- (void)importRigClicked:(id)sender {
  (void)sender;
  if (!g_state) return;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.message = @"Import a tetopath light rig (.json)";
  panel.allowedFileTypes = @[ @"json" ];
  __weak LightingPanel* weak_self = self;
  [panel beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse result) {
                 LightingPanel* strong_self = weak_self;
                 if (!strong_self || result != NSModalResponseOK || !panel.URL ||
                     !g_state)
                   return;
                 NSError* read_error = nil;
                 NSString* text = [NSString
                     stringWithContentsOfURL:panel.URL
                                    encoding:NSUTF8StringEncoding
                                       error:&read_error];
                 if (!text) {
                   show_alert(strong_self.window, @"Import rig",
                              read_error.localizedDescription ?: @"Could not read file.");
                   return;
                 }
                 tetopath::LightRig rig;
                 std::string error;
                 if (!tetopath::rig_parse_text(text.UTF8String ?: "", &rig,
                                               &error)) {
                   show_alert(strong_self.window, @"Import rig", ns(error));
                   return;
                 }
                 rig.name = unique_rig_name(*g_state, rig.name);
                 std::string path = lighting_rig_directory() + "/" +
                                    safe_file_stem(rig.name) + ".json";
                 for (int i = 2; i < 10000; ++i) {
                   std::ifstream probe(path);
                   if (!probe.good()) break;
                   path = lighting_rig_directory() + "/" +
                          safe_file_stem(rig.name) + "-" + std::to_string(i) +
                          ".json";
                 }
                 if (!tetopath::save_light_rig(rig, path, &error)) {
                   show_alert(strong_self.window, @"Import rig", ns(error));
                   return;
                 }
                 g_state->light_rigs.push_back(std::move(rig));
                 g_state->light_rig_files.push_back(path);
                 message_ = @"Rig imported";
                 [strong_self rebuild];
               }];
}

- (void)exportRigClicked:(id)sender {
  (void)sender;
  if (!g_state || !rigPopup_ || g_state->light_rigs.empty()) {
    NSBeep();
    return;
  }
  const NSInteger index = rigPopup_.indexOfSelectedItem;
  if (index < 0 || index >= (NSInteger)g_state->light_rigs.size()) return;
  NSSavePanel* panel = [NSSavePanel savePanel];
  panel.allowedFileTypes = @[ @"json" ];
  panel.nameFieldStringValue =
      [ns(g_state->light_rigs[index].name) stringByAppendingString:@".json"];
  __weak LightingPanel* weak_self = self;
  [panel beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse result) {
                 LightingPanel* strong_self = weak_self;
                 if (!strong_self || result != NSModalResponseOK || !panel.URL ||
                     !g_state)
                   return;
                 const NSInteger i = rigPopup_.indexOfSelectedItem;
                 if (i < 0 || i >= (NSInteger)g_state->light_rigs.size()) return;
                 std::string error;
                 if (!export_lighting_rig(g_state->light_rigs[i],
                                          panel.URL.path.UTF8String ?: "",
                                          &error))
                   show_alert(strong_self.window, @"Export rig", ns(error));
                 else
                   message_ = @"Rig exported";
               }];
}

- (void)syncFromScene {
  [self rebuild];
}

- (void)refreshStatus {
  if (!g_state || !status_) return;
  const tetopath::LightingReport report =
      tetopath::inspect_lighting(g_state->scene, false);
  NSMutableString* text = [NSMutableString
      stringWithFormat:@"%d lights · %d enabled · %d solo · %s", report.light_items,
                       report.enabled, report.solo,
                       report.has_environment
                           ? (report.has_hdri ? "HDRI" : "procedural sky")
                           : "no environment"];
  if (g_state->lighting_frozen) [text appendString:@" · LOCKED"];
  if (g_state->lighting_bypass) [text appendString:@" · BEFORE"];
  if (message_.length) [text appendFormat:@" · %@", message_];
  status_.stringValue = text;
  status_.textColor = g_state->lighting_frozen
                          ? [NSColor colorWithCalibratedRed:1.0 green:0.75 blue:0.35 alpha:1.0]
                          : panel_dim();

  undoButton_.enabled = g_state->lighting_history.can_undo();
  redoButton_.enabled = g_state->lighting_history.can_redo();
  freezeButton_.title =
      g_state->lighting_frozen ? @"Unlock Lighting" : @"Lock Lighting";
  freezeButton_.contentTintColor =
      g_state->lighting_frozen
          ? [NSColor colorWithCalibratedRed:1.0 green:0.75 blue:0.35 alpha:1.0]
          : nil;
  bypassButton_.title =
      g_state->lighting_bypass ? @"Show After (Live)" : @"Before / After";
  compareButton_.enabled = g_state->has_preset_compare;
  compareButton_.title = g_state->has_preset_compare
                             ? (g_state->compare_showing_b ? @"Show A / B"
                                                           : @"Show B / A")
                             : @"Compare A / B";

  if (envSummary_) {
    tetopath::Item* sky = tetopath::find_sky_light(&g_state->scene);
    if (!sky) {
      envSummary_.stringValue = @"No environment item yet.";
    } else {
      const std::string hdri =
          g_state->scene.eval_string(*sky, "environment", "");
      const bool background =
          g_state->scene.eval_bool(*sky, "backgroundVisible", true);
      envSummary_.stringValue =
          [NSString stringWithFormat:@"%@ · background %@",
                                     hdri.empty()
                                         ? @"Procedural sky"
                                         : ns(hdri.substr(
                                               hdri.find_last_of('/') ==
                                                       std::string::npos
                                                   ? 0
                                                   : hdri.find_last_of('/') + 1)),
                                     background ? @"shown" : @"hidden"];
    }
  }
  if (rigStatus_) {
    rigStatus_.stringValue =
        [NSString stringWithFormat:@"%zu rig(s) · %s", g_state->light_rigs.size(),
                                   lighting_rig_directory().c_str()];
  }

  if (g_lighting_panel == self) {
    // Repainting the explorer selection here keeps quick queries (search,
    // multi-select, solo) from rebuilding every property control.
    for (NSDictionary* entry in explorerRows_) {
      const uint64_t id = [entry[@"id"] unsignedLongLongValue];
      tetopath::Item* item = tetopath::find_lighting_item(&g_state->scene, id);
      LightingRowView* row = entry[@"view"];
      if (!item) continue;
      row.selected = std::find(g_state->selected_lights.begin(),
                               g_state->selected_lights.end(),
                               id) != g_state->selected_lights.end();
      for (NSButton* button in entry[@"buttons"]) {
        if (button.action == @selector(rowEnabledToggled:))
          button.state = g_state->scene.eval_bool(*item, "enabled", true)
                             ? NSControlStateValueOn
                             : NSControlStateValueOff;
        if (button.action == @selector(rowSoloClicked:))
          button.state = g_state->scene.eval_bool(*item, "solo", false)
                             ? NSControlStateValueOn
                             : NSControlStateValueOff;
        if (button.action == @selector(rowLockClicked:))
          button.state = g_state->scene.eval_bool(*item, "locked", false)
                             ? NSControlStateValueOn
                             : NSControlStateValueOff;
      }
    }
  }
}

@end

@interface AppDelegate : NSObject <NSApplicationDelegate, NSTabViewDelegate,
                                   NSTextFieldDelegate, NSSplitViewDelegate>
@property(strong) NSWindow* window;
// Shared by File → Import Scene… and the viewport file drop (docs/design/32 §4).
- (void)importURL:(NSURL*)url;
- (void)toggleNodeEditor:(id)sender;
- (void)toggleInspector:(id)sender;
- (void)resetWorkspaceLayout:(id)sender;
@end

@implementation AppDelegate
- (void)applicationWillFinishLaunching:(NSNotification*)n {
  (void)n;
  [self installMenu];
}

// Only the actions that exist are in the menu bar. The earlier File/Render
// sketch was dropped because its Render actions had no implementations; this
// menu is File → Import/Export plus the standard AppKit items.
- (void)installMenu {
  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@"MainMenu"];

  NSMenuItem* app_item = [[NSMenuItem alloc] initWithTitle:@"tetopath" action:nil keyEquivalent:@""];
  NSMenu* app_menu = [[NSMenu alloc] initWithTitle:@"tetopath"];
  [app_menu addItemWithTitle:@"About tetopath"
                      action:@selector(orderFrontStandardAboutPanel:)
               keyEquivalent:@""];
  [app_menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* prefs = [[NSMenuItem alloc]
      initWithTitle:@"Navigation Preferences…"
             action:@selector(showNavigationPreferences:)
      keyEquivalent:@","];
  prefs.target = self;
  prefs.toolTip = @"Navigation speed, feel, and the complete Option-based "
                  "mouse/key binding map";
  [app_menu addItem:prefs];
  NSMenuItem* model_prefs = [[NSMenuItem alloc]
      initWithTitle:@"Modeling Preferences…"
             action:@selector(showModelingPreferences:)
      keyEquivalent:@"m"];
  model_prefs.keyEquivalentModifierMask =
      NSEventModifierFlagCommand | NSEventModifierFlagOption;
  model_prefs.target = self;
  model_prefs.toolTip = @"Snapping increments, focus distances, pivot marker, "
                        "and the W/E/R shortcuts";
  [app_menu addItem:model_prefs];
  [app_menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:@"Quit tetopath"
                                               action:@selector(terminate:)
                                        keyEquivalent:@"q"];
  quit.target = NSApp;
  [app_menu addItem:quit];
  app_item.submenu = app_menu;
  [main_menu addItem:app_item];

  NSMenuItem* file_item = [[NSMenuItem alloc] initWithTitle:@"File" action:nil keyEquivalent:@""];
  NSMenu* file_menu = [[NSMenu alloc] initWithTitle:@"File"];
  NSMenuItem* import = [[NSMenuItem alloc] initWithTitle:@"Import Scene…"
                                                 action:@selector(importScene:)
                                          keyEquivalent:@"o"];
  import.target = self;
  import.toolTip = @"Host .lxo and Spectral .orbx go through the bundled Python "
                    "translator; .mrx opens directly";
  [file_menu addItem:import];
  NSMenuItem* import_library = [[NSMenuItem alloc] initWithTitle:@"Import Shader Library…"
                                                          action:@selector(importShaderLibrary:)
                                                   keyEquivalent:@"L"];
  import_library.target = self;
  import_library.toolTip = @"Import MaterialX .mtlx documents or Spectral .orbx "
                            "material libraries; materials appear in the Library tab";
  [file_menu addItem:import_library];
  NSMenuItem* export_item = [[NSMenuItem alloc] initWithTitle:@"Export Scene…"
                                                      action:@selector(exportScene:)
                                               keyEquivalent:@"s"];
  export_item.target = self;
  export_item.toolTip = @"Write the current document as a native .mrx scene";
  [file_menu addItem:export_item];
  [file_menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* close = [[NSMenuItem alloc] initWithTitle:@"Close Window"
                                                action:@selector(performClose:)
                                         keyEquivalent:@"w"];
  close.target = nil;  // responder chain → the window
  [file_menu addItem:close];
  file_item.submenu = file_menu;
  [main_menu addItem:file_item];

  NSMenuItem* edit_item = [[NSMenuItem alloc] initWithTitle:@"Edit" action:nil keyEquivalent:@""];
  NSMenu* edit_menu = [[NSMenu alloc] initWithTitle:@"Edit"];
  [edit_menu addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
  [edit_menu addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
  [edit_menu addItem:[NSMenuItem separatorItem]];
  [edit_menu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
  [edit_menu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
  [edit_menu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
  [edit_menu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
  edit_item.submenu = edit_menu;
  [main_menu addItem:edit_item];

  // Navigation commands live in a View menu for discovery. They deliberately
  // carry no key equivalents: the view's key map owns A/Shift+A/P/0 and the
  // exact Option bindings documented in docs/design/27.
  NSMenuItem* view_item =
      [[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""];
  NSMenu* view_menu = [[NSMenu alloc] initWithTitle:@"View"];
  auto add_view = [&](NSString* title, NSInteger tag, NSString* tip) {
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                 action:@selector(viewMenuCommand:)
                                          keyEquivalent:@""];
    item.target = self;
    item.tag = tag;
    item.toolTip = tip;
    [view_menu addItem:item];
  };
  add_view(@"Frame All", NSInteger(tetopath::NavAction::kFrameAll),
           @"A — fit every renderable item");
  add_view(@"Frame Selected", NSInteger(tetopath::NavAction::kFrameSelected),
           @"Shift+A — fit the selected item bounds");
  add_view(@"Center on Cursor", NSInteger(tetopath::NavAction::kCenterCursor),
           @"G — move the pivot to the point under the cursor");
  add_view(@"Zoom In", NSInteger(tetopath::NavAction::kZoomIn), @".");
  add_view(@"Zoom Out", NSInteger(tetopath::NavAction::kZoomOut), @",");
  [view_menu addItem:[NSMenuItem separatorItem]];
  add_view(@"Toggle Projection", NSInteger(tetopath::NavAction::kToggleProjection),
           @"P — perspective / orthographic");
  add_view(@"Restore Horizon", NSInteger(tetopath::NavAction::kRestoreHorizon),
           @"Shift+/ — level the view without changing direction");
  add_view(@"Toggle Continuous Spin",
           NSInteger(tetopath::NavAction::kToggleSpin), @"/");
  [view_menu addItem:[NSMenuItem separatorItem]];
  add_view(@"Reset View to Render Camera",
           NSInteger(tetopath::NavAction::kResetView), @"0");
  add_view(@"Apply View to Render Camera",
           NSInteger(tetopath::NavAction::kApplyView),
           @"Write the transient view into the document Camera item");
  [view_menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* standards = [[NSMenuItem alloc] initWithTitle:@"Standard View"
                                                   action:nil
                                            keyEquivalent:@""];
  NSMenu* standard_menu = [[NSMenu alloc] initWithTitle:@"Standard View"];
  const char* const standard_names[7] = {"Front", "Back", "Left", "Right",
                                         "Top", "Bottom", "Isometric"};
  for (int i = 0; i < 7; ++i) {
    NSMenuItem* item =
        [[NSMenuItem alloc] initWithTitle:ns(standard_names[i])
                                  action:@selector(viewMenuCommand:)
                           keyEquivalent:@""];
    item.target = self;
    item.tag = 1000 + i;
    [standard_menu addItem:item];
  }
  standards.submenu = standard_menu;
  [view_menu addItem:standards];
  [view_menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* toggle_graph = [[NSMenuItem alloc]
      initWithTitle:@"Toggle Node Editor"
             action:@selector(toggleNodeEditor:)
      keyEquivalent:@""];
  toggle_graph.target = self;
  toggle_graph.toolTip = @"Collapse or restore the node graph without losing the document";
  [view_menu addItem:toggle_graph];
  NSMenuItem* toggle_inspector = [[NSMenuItem alloc]
      initWithTitle:@"Toggle Inspector"
             action:@selector(toggleInspector:)
      keyEquivalent:@""];
  toggle_inspector.target = self;
  toggle_inspector.toolTip = @"Collapse or restore the Kernel/Camera/Library/Lighting pane";
  [view_menu addItem:toggle_inspector];
  NSMenuItem* reset_layout = [[NSMenuItem alloc]
      initWithTitle:@"Reset Workspace Layout"
             action:@selector(resetWorkspaceLayout:)
      keyEquivalent:@""];
  reset_layout.target = self;
  reset_layout.toolTip = @"Restore the default viewport, node graph, and inspector proportions";
  [view_menu addItem:reset_layout];
  view_item.submenu = view_menu;
  [main_menu addItem:view_item];

  // Modeling commands mirror the toolbar. The transform modes intentionally
  // carry no key equivalents: the view's W/E/R handler owns them so Shift can
  // remain a transient snapping modifier while dragging.
  NSMenuItem* modeling_item =
      [[NSMenuItem alloc] initWithTitle:@"Modeling" action:nil keyEquivalent:@""];
  NSMenu* modeling_menu = [[NSMenu alloc] initWithTitle:@"Modeling"];
  auto add_model = [&](NSString* title, NSInteger tag, NSString* tip) {
    NSMenuItem* entry =
        [[NSMenuItem alloc] initWithTitle:title
                                  action:@selector(modelingMenuCommand:)
                           keyEquivalent:@""];
    entry.target = self;
    entry.tag = tag;
    entry.toolTip = tip;
    [modeling_menu addItem:entry];
    return entry;
  };
  add_model(@"Move", kModelCmdMove, @"W — move the selection with the XYZ gizmo");
  add_model(@"Rotate", kModelCmdRotate, @"E — rotate around the active pivot");
  add_model(@"Scale", kModelCmdScale, @"R — uniform or axis scale");
  [modeling_menu addItem:[NSMenuItem separatorItem]];
  add_model(@"Selection: Object", kModelCmdObject, @"Select whole objects");
  add_model(@"Selection: Vertex", kModelCmdVertex,
            @"Weld exact baked positions; pick individual vertices");
  add_model(@"Selection: Edge", kModelCmdEdge,
            @"Pick unique undirected shared triangle edges");
  add_model(@"Selection: Face", kModelCmdFace,
            @"Pick baked triangle faces (no fake polygon mode)");
  [modeling_menu addItem:[NSMenuItem separatorItem]];
  add_model(@"Set Pivot to Cursor Hit", kModelCmdSetPivot,
            @"Strict surface hit; a miss leaves the pivot unchanged");
  add_model(@"Focus Selection (Pivot Only)", kModelCmdFocusSelection,
            @"Move the pivot to the selection bounds without moving the camera");
  add_model(@"Move Closer to Pivot", kModelCmdApproach,
            @"Approach by the configured focus distance, respecting the safe minimum");
  add_model(@"Align View to Surface", kModelCmdAlignSurface,
            @"Explicit command: face the surface normal under the cursor");
  add_model(@"Reset Pivot", kModelCmdResetPivot,
            @"Return the pivot to the view target");
  [modeling_menu addItem:[NSMenuItem separatorItem]];
  add_model(@"Toggle Snapping", kModelCmdToggleSnap,
            @"Shift during a transform snaps; this is the persistent toggle");
  add_model(@"Show Pivot Marker", kModelCmdToggleMarker,
            @"Draw the pivot marker in the viewport");
  add_model(@"Surface Focus Tool", kModelCmdSurfaceFocus,
            @"Click-only pivot tool; never selects or starts a transform");
  [modeling_menu addItem:[NSMenuItem separatorItem]];
  add_model(@"Modeling Preferences…", kModelCmdPreferences,
            @"Snapping increments, focus distance, shortcuts");
  modeling_item.submenu = modeling_menu;
  [main_menu addItem:modeling_item];

  // Lighting is a first-class workspace, not a modal dialog. The menu mirrors
  // the panel's workspace actions and gives the lab keyboard discoverability.
  NSMenuItem* lighting_item =
      [[NSMenuItem alloc] initWithTitle:@"Lighting" action:nil keyEquivalent:@""];
  NSMenu* lighting_menu = [[NSMenu alloc] initWithTitle:@"Lighting"];
  auto add_lighting = [&](NSString* title, NSInteger tag, NSString* key,
                          NSEventModifierFlags mask, NSString* tip) {
    NSMenuItem* entry = [[NSMenuItem alloc] initWithTitle:title
                                                   action:@selector(lightingMenuCommand:)
                                            keyEquivalent:key ?: @""];
    entry.target = self;
    entry.tag = tag;
    if (key.length) entry.keyEquivalentModifierMask = mask;
    entry.toolTip = tip;
    [lighting_menu addItem:entry];
    return entry;
  };
  add_lighting(@"Show Lighting Lab", 1, @"l",
               NSEventModifierFlagCommand | NSEventModifierFlagOption,
               @"Open the Lighting tab in the right pane");
  [lighting_menu addItem:[NSMenuItem separatorItem]];
  add_lighting(@"Before / After", 2, @"b", NSEventModifierFlagOption,
               @"Render once with all lights and the environment muted");
  add_lighting(@"Solo Selected Lights", 3, @"s", NSEventModifierFlagOption,
               @"Isolate the selected lights");
  add_lighting(@"Clear Solo", 4, @"", 0, @"Restore every light's solo state");
  [lighting_menu addItem:[NSMenuItem separatorItem]];
  add_lighting(@"All Lights On", 5, @"", 0, @"Enable every light");
  add_lighting(@"All Lights Off", 6, @"", 0, @"Disable every light");
  add_lighting(@"Reset Lighting", 7, @"", 0,
               @"Restore catalog defaults on every lighting item");
  add_lighting(@"Lock Lighting", 8, @"l", NSEventModifierFlagOption,
               @"Freeze every light and environment control");
  [lighting_menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* add_light_menu =
      [[NSMenuItem alloc] initWithTitle:@"Add Light" action:nil keyEquivalent:@""];
  NSMenu* add_light_sub = [[NSMenu alloc] initWithTitle:@"Add Light"];
  const struct {
    const char* title;
    NSInteger tag;
  } add_kinds[] = {{"Point Light", 9},     {"Spot Light", 10},
                   {"Directional Light", 11}, {"Area Light", 12},
                   {"Sun", 13},            {"Environment", 14},
                   {"Light Blocker", 15},  {"Light Group", 16}};
  for (const auto& kind : add_kinds) {
    NSMenuItem* entry =
        [[NSMenuItem alloc] initWithTitle:ns(kind.title)
                                  action:@selector(lightingMenuCommand:)
                           keyEquivalent:@""];
    entry.target = self;
    entry.tag = kind.tag;
    [add_light_sub addItem:entry];
  }
  add_light_menu.submenu = add_light_sub;
  [lighting_menu addItem:add_light_menu];

  NSMenuItem* preset_menu_item =
      [[NSMenuItem alloc] initWithTitle:@"Apply Preset" action:nil keyEquivalent:@""];
  NSMenu* preset_menu = [[NSMenu alloc] initWithTitle:@"Apply Preset"];
  const auto& lighting_presets = tetopath::light_presets();
  for (size_t i = 0; i < lighting_presets.size(); ++i) {
    NSMenuItem* entry =
        [[NSMenuItem alloc] initWithTitle:ns(lighting_presets[i].name)
                                  action:@selector(lightingMenuCommand:)
                           keyEquivalent:@""];
    entry.target = self;
    entry.tag = 100 + static_cast<NSInteger>(i);
    entry.toolTip = ns(lighting_presets[i].description);
    [preset_menu addItem:entry];
  }
  preset_menu_item.submenu = preset_menu;
  [lighting_menu addItem:preset_menu_item];
  lighting_item.submenu = lighting_menu;
  [main_menu addItem:lighting_item];

  NSApp.mainMenu = main_menu;
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
  if (item.action == @selector(exportScene:))
    return g_state && !g_state->scene.items.empty();
  if (item.action == @selector(undo:))
    return g_state && (g_state->modeling_history.can_undo() ||
                       g_state->lighting_history.can_undo());
  if (item.action == @selector(redo:))
    return g_state && (g_state->modeling_history.can_redo() ||
                       g_state->lighting_history.can_redo());
  if (item.action == @selector(importScene:) ||
      item.action == @selector(importShaderLibrary:) ||
      item.action == @selector(showNavigationPreferences:) ||
      item.action == @selector(showModelingPreferences:))
    return g_state != nullptr;
  if (item.action == @selector(modelingMenuCommand:)) {
    if (item.tag == kModelCmdFocusSelection)
      return g_state && !g_state->viewport.selection().empty();
    if (item.tag == kModelCmdSetPivot || item.tag == kModelCmdAlignSurface)
      return g_state != nullptr;
    if (item.tag == kModelCmdToggleMarker) {
      item.state = g_state && g_state->modeling.show_pivot_marker
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
    }
    if (item.tag == kModelCmdToggleSnap) {
      item.state = g_state && g_state->modeling.snap_enabled
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
    }
    if (item.tag == kModelCmdSurfaceFocus) {
      item.state = g_state && g_state->surface_focus_tool
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
    }
    if (item.tag >= kModelCmdMove && item.tag <= kModelCmdScale) {
      const tetopath::TransformMode mode =
          item.tag == kModelCmdMove
              ? tetopath::TransformMode::kMove
              : (item.tag == kModelCmdRotate ? tetopath::TransformMode::kRotate
                                             : tetopath::TransformMode::kScale);
      item.state = g_state && g_state->transform_mode == mode
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
    }
    if (item.tag >= kModelCmdObject && item.tag <= kModelCmdFace) {
      const tetopath::SelectionMode mode =
          item.tag == kModelCmdObject
              ? tetopath::SelectionMode::kObject
              : (item.tag == kModelCmdVertex
                     ? tetopath::SelectionMode::kVertex
                     : (item.tag == kModelCmdEdge ? tetopath::SelectionMode::kEdge
                                                  : tetopath::SelectionMode::kFace));
      item.state = g_state && g_state->viewport.selection_mode() == mode
                       ? NSControlStateValueOn
                       : NSControlStateValueOff;
    }
    return g_state != nullptr;
  }
  if (item.action == @selector(viewMenuCommand:)) {
    const tetopath::NavAction action =
        static_cast<tetopath::NavAction>(item.tag);
    if (action == tetopath::NavAction::kFrameSelected)
      return g_state && !g_state->viewport.selection().empty();
    if (action == tetopath::NavAction::kApplyView)
      return g_state && g_state->viewport.free_view();
  }
  return YES;
}

// ── View menu and navigation preferences ──────────────────────────────────
- (void)viewMenuCommand:(NSMenuItem*)item {
  if (!g_state) return;
  sync_navigation(g_state, false);
  std::string error;
  bool ok = false;
  if (item.tag >= 1000) {
    const int index = static_cast<int>(item.tag) - 1000;
    if (index >= 0 && index <= 6) {
      g_state->viewport.set_standard_view(
          static_cast<tetopath::StandardView>(index));
      mark_navigation(g_state, true);
      ok = true;
    }
  } else {
    ok = perform_navigation_command(
        g_state, static_cast<tetopath::NavAction>(item.tag), 0.5, 0.5, &error);
  }
  if (!ok && !error.empty()) show_alert(self.window, @"View", ns(error));
  if (g_camera_panel) [g_camera_panel syncFromScene];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
}

- (void)modelingMenuCommand:(NSMenuItem*)item {
  if (!g_state) return;
  if (item.tag == kModelCmdPreferences) {
    [self showModelingPreferences:item];
    return;
  }
  if (g_view)
    [(RenderView*)g_view performModelingCommand:item.tag];
  if (g_camera_panel) [g_camera_panel syncFromScene];
  if (g_view) [(NSView*)g_view setNeedsDisplay:YES];
}

// Edit ▸ Undo/Redo route to the family that made the last edit and fall back
// to the other family when that stack has no step left.
- (void)undo:(id)sender {
  (void)sender;
  if (g_state) document_undo(g_state);
}

- (void)redo:(id)sender {
  (void)sender;
  if (g_state) document_redo(g_state);
}

- (void)lightingMenuCommand:(NSMenuItem*)item {
  if (!g_state) return;
  const NSInteger tag = item.tag;
  if (tag >= 100) {
    const auto& presets = tetopath::light_presets();
    const size_t index = size_t(tag - 100);
    if (index < presets.size()) {
      std::string error;
      if (!lighting_apply_preset(g_state, presets[index].id, &error) &&
          !error.empty())
        show_alert(self.window, @"Lighting preset", ns(error));
      [self selectSettingsTab:@"lighting"];
    }
    return;
  }
  switch (tag) {
    case 1:
      [self selectSettingsTab:@"lighting"];
      if (g_lighting_panel) [g_lighting_panel rebuild];
      return;
    case 2:
      toggle_lighting_bypass(g_state);
      break;
    case 3: {
      if (g_state->selected_lights.empty()) {
        NSBeep();
        return;
      }
      tetopath::clear_light_solo(&g_state->scene);
      for (uint64_t id : g_state->selected_lights)
        tetopath::set_light_solo(&g_state->scene, id, true);
      lighting_commit(g_state, "lighting solo", true);
      break;
    }
    case 4:
      tetopath::clear_light_solo(&g_state->scene);
      lighting_commit(g_state, "clear solo", true);
      break;
    case 5:
      tetopath::set_all_lights_enabled(&g_state->scene, true);
      lighting_commit(g_state, "lights on", true);
      break;
    case 6:
      tetopath::set_all_lights_enabled(&g_state->scene, false);
      lighting_commit(g_state, "lights off", true);
      break;
    case 7:
      tetopath::reset_scene_lighting(&g_state->scene);
      tetopath::reset_scene_environment(&g_state->scene);
      lighting_commit(g_state, "reset lighting", true);
      break;
    case 8:
      lighting_set_frozen(g_state, !g_state->lighting_frozen);
      break;
    case 9:
    case 10:
    case 11:
    case 12: {
      const char* types[] = {"PointLight", "SpotLight", "DirectionalLight",
                             "AreaLight"};
      const char* names[] = {"Point", "Spot", "Directional", "Area"};
      const int index = int(tag) - 9;
      std::string error;
      tetopath::Item* created = tetopath::add_scene_light(
          &g_state->scene, types[index], names[index], &error);
      if (!created) {
        show_alert(self.window, @"Add light", ns(error));
        return;
      }
      g_state->selected_lights = {created->id};
      lighting_commit(g_state, "add light", true);
      break;
    }
    case 13: {
      std::string error;
      tetopath::Item* created =
          tetopath::ensure_sun_light(&g_state->scene, &error);
      if (!created) {
        show_alert(self.window, @"Add sun", ns(error));
        return;
      }
      g_state->selected_lights = {created->id};
      lighting_commit(g_state, "add sun", true);
      break;
    }
    case 14: {
      std::string error;
      tetopath::Item* created =
          tetopath::ensure_sky_light(&g_state->scene, &error);
      if (!created) {
        show_alert(self.window, @"Environment", ns(error));
        return;
      }
      g_state->selected_lights = {created->id};
      lighting_commit(g_state, "add environment", true);
      break;
    }
    case 15: {
      std::string error;
      tetopath::Item* created = tetopath::add_light_blocker(
          &g_state->scene, "Flag", {0, 1.5, 0}, {0, 0, 1}, 2.0, 2.0, 1.0,
          &error);
      if (!created) {
        show_alert(self.window, @"Add blocker", ns(error));
        return;
      }
      g_state->selected_lights = {created->id};
      lighting_commit(g_state, "add blocker", true);
      break;
    }
    case 16: {
      std::string error;
      tetopath::Item* created =
          tetopath::add_light_group(&g_state->scene, "Light Group", &error);
      if (!created) {
        show_alert(self.window, @"Add group", ns(error));
        return;
      }
      g_state->selected_lights = {created->id};
      lighting_commit(g_state, "add light group", true);
      break;
    }
    default:
      break;
  }
  [self selectSettingsTab:@"lighting"];
  if (g_lighting_panel) [g_lighting_panel refreshStatus];
}

- (void)showNavigationPreferences:(id)sender {
  (void)sender;
  if (!g_state) return;
  if (!g_nav_prefs_window) {
    g_nav_prefs_window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 560, 660)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    g_nav_prefs_window.title = @"Navigation Preferences";
    g_nav_prefs_window.releasedWhenClosed = NO;
    [g_nav_prefs_window center];

    FlippedView* content =
        [[FlippedView alloc] initWithFrame:NSMakeRect(0, 0, 560, 660)];
    g_nav_prefs_window.contentView = content;

    [content addSubview:nav_label(@"Viewport Navigation", NSMakeRect(16, 12, 300, 22),
                                  15, panel_text())];
    [content addSubview:nav_label(
        @"Sensitivity is a multiplier around 1.0. Bindings match modifiers exactly; "
        @"Option is the navigation modifier.",
        NSMakeRect(16, 36, 528, 18), 10, panel_dim())];

    g_nav_number_fields = [NSMutableArray array];
    const double defaults[8] = {1.0, 1.0, 1.0, 0.35, 6.0, 0.55, 0.05, 10000.0};
    (void)defaults;
    for (int i = 0; i < 8; ++i) {
      const int col = i / 4;
      const int row = i % 4;
      const CGFloat y = 62.0 + row * 26.0;
      const CGFloat x = 16.0 + col * 280.0;
      [content addSubview:nav_label(ns(nav_number_name(i)),
                                    NSMakeRect(x, y + 2, 128, 18), 11,
                                    panel_text())];
      NSTextField* field =
          [[NSTextField alloc] initWithFrame:NSMakeRect(x + 130, y, 74, 22)];
      field.font = [NSFont monospacedDigitSystemFontOfSize:11
                                                    weight:NSFontWeightRegular];
      field.tag = i;
      field.target = self;
      field.action = @selector(navPrefNumberChanged:);
      field.delegate = self;
      [content addSubview:field];
      [g_nav_number_fields addObject:field];
    }

    g_nav_bool_buttons = [NSMutableArray array];
    for (int i = 0; i < 5; ++i) {
      const int col = i < 3 ? 0 : 1;
      const int row = i < 3 ? i : i - 3;
      NSButton* box = [NSButton
          checkboxWithTitle:ns(nav_bool_name(i))
                     target:self
                     action:@selector(navPrefBoolChanged:)];
      box.frame = NSMakeRect(16.0 + col * 280.0, 176.0 + row * 24.0, 258, 20);
      box.font = [NSFont systemFontOfSize:11];
      box.tag = 100 + i;
      [content addSubview:box];
      [g_nav_bool_buttons addObject:box];
    }

    [content addSubview:nav_label(@"Bindings", NSMakeRect(16, 258, 200, 20), 12,
                                  panel_text())];
    [content addSubview:nav_label(
        @"action · input · button · modifiers · key",
        NSMakeRect(300, 260, 300, 16), 10, panel_dim())];

    NSScrollView* scroll =
        [[NSScrollView alloc] initWithFrame:NSMakeRect(16, 282, 528, 290)];
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;
    scroll.autohidesScrollers = YES;
    scroll.drawsBackground = YES;
    scroll.backgroundColor = [NSColor colorWithCalibratedWhite:0.12 alpha:1.0];

    const tetopath::NavigationSettings defaults_settings =
        tetopath::NavigationSettings::defaults();
    const NSUInteger rows = defaults_settings.bindings.size();
    FlippedView* doc = [[FlippedView alloc]
        initWithFrame:NSMakeRect(0, 0, 504, rows * 27.0 + 4.0)];
    g_nav_binding_rows = [NSMutableArray array];
    for (NSUInteger i = 0; i < rows; ++i) {
      const tetopath::NavBinding& b = defaults_settings.bindings[i];
      const CGFloat y = i * 27.0 + 3.0;
      [doc addSubview:nav_label(ns(tetopath::nav_action_label(b.action)),
                                NSMakeRect(4, y + 2, 130, 18), 10, panel_text())];

      NSPopUpButton* kind =
          [[NSPopUpButton alloc] initWithFrame:NSMakeRect(136, y, 96, 22)
                                     pullsDown:NO];
      for (int k = 0; k < 4; ++k)
        [kind addItemWithTitle:ns(nav_kind_title(k))];
      kind.tag = 200 + static_cast<NSInteger>(i);
      kind.target = self;
      kind.action = @selector(navPrefBindingChanged:);
      [doc addSubview:kind];

      NSPopUpButton* button =
          [[NSPopUpButton alloc] initWithFrame:NSMakeRect(234, y, 78, 22)
                                     pullsDown:NO];
      for (int k = 0; k < 4; ++k)
        [button addItemWithTitle:ns(tetopath::nav_button_id(
                                   static_cast<tetopath::NavMouseButton>(k)))];
      button.tag = 300 + static_cast<NSInteger>(i);
      button.target = self;
      button.action = @selector(navPrefBindingChanged:);
      [doc addSubview:button];

      NSTextField* mods =
          [[NSTextField alloc] initWithFrame:NSMakeRect(316, y, 112, 22)];
      mods.font = [NSFont systemFontOfSize:10];
      mods.tag = 400 + static_cast<NSInteger>(i);
      mods.target = self;
      mods.action = @selector(navPrefBindingChanged:);
      mods.delegate = self;
      [doc addSubview:mods];

      NSTextField* key =
          [[NSTextField alloc] initWithFrame:NSMakeRect(432, y, 54, 22)];
      key.font = [NSFont monospacedDigitSystemFontOfSize:10
                                                  weight:NSFontWeightRegular];
      key.tag = 500 + static_cast<NSInteger>(i);
      key.target = self;
      key.action = @selector(navPrefBindingChanged:);
      key.delegate = self;
      [doc addSubview:key];

      [g_nav_binding_rows
          addObject:@{@"kind" : kind, @"button" : button, @"mods" : mods,
                      @"key" : key}];
    }
    scroll.documentView = doc;
    [content addSubview:scroll];

    NSButton* reset = [NSButton buttonWithTitle:@"Reset to Defaults"
                                         target:self
                                         action:@selector(navPrefReset:)];
    reset.frame = NSMakeRect(16, 590, 152, 30);
    [content addSubview:reset];
    NSButton* done = [NSButton buttonWithTitle:@"Done"
                                        target:self
                                        action:@selector(navPrefClose:)];
    done.frame = NSMakeRect(444, 590, 100, 30);
    done.keyEquivalent = @"\r";
    [content addSubview:done];

    g_nav_pref_status =
        nav_label(@"", NSMakeRect(180, 596, 256, 16), 10, panel_dim());
    [content addSubview:g_nav_pref_status];
    g_nav_error = nav_label(@"", NSMakeRect(16, 628, 528, 16), 10,
                            [NSColor colorWithCalibratedRed:0.95 green:0.42
                                                      blue:0.36 alpha:1.0]);
    [content addSubview:g_nav_error];
  }
  refresh_navigation_preferences();
  [g_nav_prefs_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}

- (void)navPrefNumberChanged:(id)sender {
  if (!g_state) return;
  NSTextField* field = (NSTextField*)sender;
  double value = 0.0;
  if (!parse_field_number(field.stringValue, &value)) {
    NSBeep();
    refresh_navigation_preferences();
    return;
  }
  static const double lo[8] = {0.05, 0.05, 0.05, 0.0, 0.1,
                               0.01, 1e-4, 1e-3};
  static const double hi[8] = {50.0, 50.0, 10.0, 1.0, 60.0,
                               10.0, 1e9, 1e12};
  const int i = static_cast<int>(field.tag);
  if (i < 0 || i >= 8) return;
  value = std::max(lo[i], std::min(hi[i], value));
  tetopath::NavigationSettings s = g_state->viewport.settings();
  switch (i) {
    case 0: s.pan_speed = value; break;
    case 1: s.zoom_speed = value; break;
    case 2: s.trackball_sensitivity = value; break;
    case 3: s.inertia = value; break;
    case 4: s.damping = value; break;
    case 5: s.spin_speed = value; break;
    case 6: s.min_distance = value; break;
    case 7: s.max_distance = value; break;
  }
  g_state->viewport.set_settings(s);
  commit_navigation_settings(g_state);
  refresh_navigation_preferences();
  if (g_nav_error) g_nav_error.stringValue = @"";
}

- (void)navPrefBoolChanged:(NSButton*)sender {
  if (!g_state) return;
  const int i = static_cast<int>(sender.tag) - 100;
  if (i < 0 || i >= 5) return;
  const bool on = sender.state == NSControlStateValueOn;
  tetopath::NavigationSettings s = g_state->viewport.settings();
  switch (i) {
    case 0: s.inverted_zoom = on; break;
    case 1: s.cursor_centered_zoom = on; break;
    case 2: s.horizon_lock = on; break;
    case 3: s.orbit_around_selection = on; break;
    case 4: s.trackball_inertia = on; break;
  }
  g_state->viewport.set_settings(s);
  commit_navigation_settings(g_state);
  refresh_navigation_preferences();
}

- (void)navPrefBindingChanged:(id)sender {
  if (!g_state) return;
  const NSInteger tag = (NSInteger)[sender tag];
  static const NSInteger bases[4] = {200, 300, 400, 500};
  int slot = -1;
  for (int i = 0; i < 4; ++i) {
    if (tag >= bases[i] && tag < bases[i] + 64) {
      slot = i;
      break;
    }
  }
  if (slot < 0) return;
  const size_t index = static_cast<size_t>(tag - bases[slot]);
  tetopath::NavigationSettings s = g_state->viewport.settings();
  if (index >= s.bindings.size()) return;
  tetopath::NavBinding& b = s.bindings[index];
  bool ok = true;
  if (slot == 0) {
    const NSInteger kind = [(NSPopUpButton*)sender indexOfSelectedItem];
    if (kind >= 0 && kind < 4)
      b.kind = static_cast<tetopath::NavInputKind>(kind);
  } else if (slot == 1) {
    const NSInteger button = [(NSPopUpButton*)sender indexOfSelectedItem];
    if (button >= 0 && button < 4)
      b.button = static_cast<tetopath::NavMouseButton>(button);
  } else if (slot == 2) {
    NSTextField* field = (NSTextField*)sender;
    std::string text = field.stringValue.UTF8String ?: "";
    if (!tetopath::nav_modifiers_parse(text, &b.modifiers)) ok = false;
  } else {
    NSTextField* field = (NSTextField*)sender;
    std::string key = field.stringValue.UTF8String ?: "";
    for (char& c : key)
      if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    b.key = key;
  }
  if (!ok) {
    NSBeep();
    if (g_nav_error)
      g_nav_error.stringValue =
          @"Modifiers must be None, Shift, Option, Control, Command or a + combination.";
    refresh_navigation_preferences();
    return;
  }
  if (g_nav_error) g_nav_error.stringValue = @"";
  g_state->viewport.set_settings(s);
  commit_navigation_settings(g_state);
  refresh_navigation_preferences();
}

- (void)navPrefReset:(id)sender {
  (void)sender;
  if (!g_state) return;
  g_state->viewport.set_settings(tetopath::NavigationSettings::defaults());
  commit_navigation_settings(g_state);
  if (g_nav_error) g_nav_error.stringValue = @"";
  refresh_navigation_preferences();
}

- (void)navPrefClose:(id)sender {
  (void)sender;
  if (g_nav_prefs_window) [g_nav_prefs_window orderOut:nil];
}

// ── modeling preferences ──────────────────────────────────────────────────
- (void)showModelingPreferences:(id)sender {
  (void)sender;
  if (!g_state) return;
  if (!g_modeling_prefs_window) {
    g_modeling_prefs_window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 560, 430)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    g_modeling_prefs_window.title = @"Modeling Preferences";
    g_modeling_prefs_window.releasedWhenClosed = NO;
    [g_modeling_prefs_window center];

    FlippedView* content =
        [[FlippedView alloc] initWithFrame:NSMakeRect(0, 0, 560, 430)];
    g_modeling_prefs_window.contentView = content;

    [content addSubview:nav_label(@"Modeling Tools", NSMakeRect(16, 12, 300, 22),
                                  15, panel_text())];
    [content addSubview:nav_label(
        @"Snapping applies only while Shift is held during a transform; the "
        @"snapped value drives the actual edit.",
        NSMakeRect(16, 36, 528, 18), 10, panel_dim())];

    static const char* const number_names[5] = {
        "Grid size", "Rotation step (°)", "Scale step", "Focus distance",
        "Safe min focus"};
    g_modeling_number_fields = [NSMutableArray array];
    for (int i = 0; i < 5; ++i) {
      const int col = i / 3;
      const int row = i % 3;
      const CGFloat y = 64.0 + row * 26.0;
      const CGFloat x = 16.0 + col * 280.0;
      [content addSubview:nav_label(ns(number_names[i]),
                                    NSMakeRect(x, y + 2, 148, 18), 11,
                                    panel_text())];
      NSTextField* field =
          [[NSTextField alloc] initWithFrame:NSMakeRect(x + 150, y, 74, 22)];
      field.font = [NSFont monospacedDigitSystemFontOfSize:11
                                                    weight:NSFontWeightRegular];
      field.tag = 600 + i;
      field.target = self;
      field.action = @selector(modelingPrefNumberChanged:);
      field.delegate = self;
      [content addSubview:field];
      [g_modeling_number_fields addObject:field];
    }

    static const char* const bool_names[5] = {
        "Shift snapping", "Align view to surface normal",
        "Snap rotation to surface normal", "Show pivot marker",
        "Persist pivot across selection"};
    g_modeling_bool_buttons = [NSMutableArray array];
    for (int i = 0; i < 5; ++i) {
      NSButton* box =
          [NSButton checkboxWithTitle:ns(bool_names[i])
                               target:self
                               action:@selector(modelingPrefBoolChanged:)];
      box.frame = NSMakeRect(16.0, 154.0 + i * 24.0, 500, 20);
      box.font = [NSFont systemFontOfSize:11];
      box.tag = 700 + i;
      [content addSubview:box];
      [g_modeling_bool_buttons addObject:box];
    }

    [content addSubview:nav_label(@"Shortcuts", NSMakeRect(16, 284, 200, 20),
                                  12, panel_text())];
    static const char* const key_names[3] = {"Move", "Rotate", "Scale"};
    g_modeling_key_fields = [NSMutableArray array];
    for (int i = 0; i < 3; ++i) {
      const CGFloat x = 16.0 + i * 174.0;
      [content addSubview:nav_label(ns(key_names[i]),
                                    NSMakeRect(x, 308, 92, 18), 11,
                                    panel_text())];
      NSTextField* field =
          [[NSTextField alloc] initWithFrame:NSMakeRect(x + 94, 304, 44, 22)];
      field.font = [NSFont monospacedDigitSystemFontOfSize:11
                                                    weight:NSFontWeightRegular];
      field.tag = 800 + i;
      field.target = self;
      field.action = @selector(modelingPrefKeyChanged:);
      field.delegate = self;
      [content addSubview:field];
      [g_modeling_key_fields addObject:field];
    }
    [content addSubview:nav_label(
        @"Empty disables a shortcut. ⌘R is always the manual render.",
        NSMakeRect(16, 330, 528, 18), 10, panel_dim())];

    NSButton* reset = [NSButton buttonWithTitle:@"Reset to Defaults"
                                         target:self
                                         action:@selector(modelingPrefReset:)];
    reset.frame = NSMakeRect(16, 380, 152, 30);
    [content addSubview:reset];
    NSButton* done = [NSButton buttonWithTitle:@"Done"
                                        target:self
                                        action:@selector(modelingPrefClose:)];
    done.frame = NSMakeRect(444, 380, 100, 30);
    done.keyEquivalent = @"\r";
    [content addSubview:done];

    g_modeling_pref_status =
        nav_label(@"", NSMakeRect(180, 386, 256, 16), 10, panel_dim());
    [content addSubview:g_modeling_pref_status];
    g_modeling_error = nav_label(@"", NSMakeRect(16, 414, 528, 16), 10,
                                 [NSColor colorWithCalibratedRed:0.95
                                                           green:0.42
                                                            blue:0.36
                                                           alpha:1.0]);
    [content addSubview:g_modeling_error];
  }
  refresh_modeling_preferences();
  [g_modeling_prefs_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}

- (void)modelingPrefNumberChanged:(id)sender {
  if (!g_state) return;
  NSTextField* field = (NSTextField*)sender;
  double value = 0.0;
  if (!parse_field_number(field.stringValue, &value)) {
    NSBeep();
    refresh_modeling_preferences();
    return;
  }
  const int i = static_cast<int>(field.tag) - 600;
  if (i < 0 || i >= 5) return;
  static const double lo[5] = {1e-4, 0.1, 1e-4, 1e-4, 1e-5};
  static const double hi[5] = {1e6, 360.0, 1e4, 1e9, 1e9};
  value = std::max(lo[i], std::min(hi[i], value));
  switch (i) {
    case 0: g_state->modeling.grid_size = value; break;
    case 1: g_state->modeling.angle_increment_deg = value; break;
    case 2: g_state->modeling.scale_increment = value; break;
    case 3: g_state->modeling.focus_distance = value; break;
    case 4: g_state->modeling.min_focus_distance = value; break;
  }
  commit_modeling_settings(g_state);
  refresh_modeling_preferences();
  if (g_modeling_error) g_modeling_error.stringValue = @"";
}

- (void)modelingPrefBoolChanged:(NSButton*)sender {
  if (!g_state) return;
  const int i = static_cast<int>(sender.tag) - 700;
  if (i < 0 || i >= 5) return;
  const bool on = sender.state == NSControlStateValueOn;
  switch (i) {
    case 0: g_state->modeling.snap_enabled = on; break;
    case 1: g_state->modeling.align_surface_normal = on; break;
    case 2: g_state->modeling.snap_align_normal = on; break;
    case 3: g_state->modeling.show_pivot_marker = on; break;
    case 4: g_state->modeling.pivot_persist = on; break;
  }
  commit_modeling_settings(g_state);
  refresh_modeling_preferences();
}

- (void)modelingPrefKeyChanged:(id)sender {
  if (!g_state) return;
  NSTextField* field = (NSTextField*)sender;
  const int i = static_cast<int>(field.tag) - 800;
  if (i < 0 || i >= 3) return;
  std::string key = field.stringValue.UTF8String ?: "";
  for (char& c : key)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  if (key.size() > 1) key = key.substr(0, 1);
  if (i == 0) g_state->modeling.move_key = key;
  if (i == 1) g_state->modeling.rotate_key = key;
  if (i == 2) g_state->modeling.scale_key = key;
  commit_modeling_settings(g_state);
  refresh_modeling_preferences();
  if (g_modeling_error) g_modeling_error.stringValue = @"";
}

- (void)modelingPrefReset:(id)sender {
  (void)sender;
  if (!g_state) return;
  g_state->modeling = tetopath::ModelingSettings::defaults();
  commit_modeling_settings(g_state);
  if (g_modeling_error) g_modeling_error.stringValue = @"";
  refresh_modeling_preferences();
}

- (void)modelingPrefClose:(id)sender {
  (void)sender;
  if (g_modeling_prefs_window) [g_modeling_prefs_window orderOut:nil];
}

- (void)controlTextDidEndEditing:(NSNotification*)note {
  id object = note.object;
  if (![object isKindOfClass:[NSTextField class]]) return;
  NSTextField* field = (NSTextField*)object;
  if (field.tag >= 600 && field.tag < 700) {
    [self modelingPrefNumberChanged:field];
  } else if (field.tag >= 800 && field.tag < 900) {
    [self modelingPrefKeyChanged:field];
  } else if (field.tag >= 0 && field.tag < 8) {
    [self navPrefNumberChanged:field];
  } else if (field.tag >= 400 && field.tag < 600) {
    [self navPrefBindingChanged:field];
  }
}

- (void)importScene:(id)sender {
  (void)sender;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.allowedContentTypes = import_content_types();
  panel.message = @"Import a Host .lxo / Spectral .orbx scene through the bundled "
                   "Python translator, or open a native .mrx";
  __weak AppDelegate* weak_self = self;
  [panel beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse result) {
                 AppDelegate* strong_self = weak_self;
                 if (!strong_self || result != NSModalResponseOK || !panel.URL) return;
                 [strong_self importURL:panel.URL];
               }];
}

- (void)importURL:(NSURL*)url {
  const std::string extension = url.pathExtension.lowercaseString.UTF8String ?: "";
  if (extension == "mrx") {
    const std::string text = read_file_text(url.path);
    if (text.empty()) {
      show_alert(self.window, @"Import failed",
                 [NSString stringWithFormat:@"Could not read %@", url.path]);
      return;
    }
    [self loadSceneText:[NSString stringWithUTF8String:text.c_str()]
                 source:url.path
                  label:url.lastPathComponent
                summary:nil];
    return;
  }

  NSString* stem = extension == "lxo" ? @"import_lxo" : extension == "orbx" ? @"import_orbx" : nil;
  if (!stem) {
    show_alert(self.window, @"Unsupported file",
               [NSString stringWithFormat:@"tetopath imports .lxo, .orbx, or .mrx.\n\n%@",
                                          url.lastPathComponent]);
    return;
  }
  NSString* script = script_path(stem);
  if (!script) {
    show_alert(self.window, @"Importer missing",
               [NSString stringWithFormat:@"The bundled translator (tools/%@.py) was not found. "
                                          @"Rebuild with build.sh.",
                                          stem]);
    return;
  }

  NSString* destination = import_staging_path(url.path);
  NSString* report =
      extension == "lxo"
          ? [[destination stringByDeletingPathExtension]
                stringByAppendingPathExtension:@"import.json"]
          : nil;
  if (g_canvas)
    [g_canvas setStatusText:[NSString stringWithFormat:@"importing %@…", url.lastPathComponent]];

  __weak AppDelegate* weak_self = self;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    @autoreleasepool {
      std::string log, error;
      const bool ok =
          run_python(script, @[ url.path, destination ], &log, &error);
      NSString* text = nil;
      if (ok) {
        const std::string contents = read_file_text(destination);
        if (!contents.empty())
          text = [[NSString alloc] initWithBytes:contents.data()
                                          length:contents.size()
                                        encoding:NSUTF8StringEncoding];
      }
      NSString* summary = import_summary(report, log);
      NSString* failure = error.empty() ? nil : [NSString stringWithUTF8String:error.c_str()];
      dispatch_async(dispatch_get_main_queue(), ^{
        AppDelegate* strong_self = weak_self;
        if (!strong_self) return;
        if (!ok || !text) {
          NSString* info = failure.length ? failure
                                          : @"The translator did not produce a scene.";
          show_alert(strong_self.window, @"Import failed", info);
          if (g_canvas) [g_canvas setStatusText:kGraphHint];
          return;
        }
        // The staged .mrx is the document the app now owns; the source .lxo
        // stays the label and report reference.
        [strong_self loadSceneText:text
                            source:destination
                             label:url.lastPathComponent
                           summary:summary];
      });
    }
  });
}

- (void)importShaderLibrary:(id)sender {
  (void)sender;
  NSOpenPanel* panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.allowedContentTypes = library_content_types();
  panel.message = @"Import a MaterialX .mtlx document or an Spectral .orbx "
                   "shader library, or open a tetopath library .json";
  __weak AppDelegate* weak_self = self;
  [panel beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse result) {
                 AppDelegate* strong_self = weak_self;
                 if (!strong_self || result != NSModalResponseOK || !panel.URL) return;
                 [strong_self importShaderLibraryURL:panel.URL];
               }];
}

- (BOOL)loadLibraryText:(const std::string&)text
                 source:(NSString*)source
                  label:(NSString*)label
                  quiet:(BOOL)quiet {
  if (!g_state) return NO;
  tetopath::MaterialLibrary incoming;
  std::string error;
  if (!incoming.parse_from_text(text, &error)) {
    if (!quiet)
      show_alert(self.window, @"Library import failed",
                 [NSString stringWithFormat:@"Library parse error: %s", error.c_str()]);
    return NO;
  }
  tetopath::merge_library(&g_state->library, incoming);
  g_state->library_path = source.UTF8String ?: "";
  g_state->library_thumb_dir = library_thumb_directory(g_state->library_path);
  if (!quiet) {
    // The catalog is session state; the path is the only thing that survives a
    // relaunch (docs/design/26 §4.2).
    [[NSUserDefaults standardUserDefaults] setObject:(source ?: @"")
                                              forKey:@"tetopath.lastLibraryPath"];
    [self selectSettingsTab:@"library"];
  }
  if (g_library_panel) [g_library_panel reloadFromLibrary];
  if (g_library_popover_grid) [g_library_popover_grid reload];
  [self startLibraryThumbnails];
  if (!quiet && g_canvas)
    [g_canvas setStatusText:[NSString stringWithFormat:
        @"library %@: %zu materials · %zu approximations · %zu unsupported",
        label, g_state->library.entries.size(),
        g_state->library.approximation_count(),
        g_state->library.unsupported_count()]];
  return YES;
}

- (void)mergeLibraryText:(const std::string&)text
                  source:(NSString*)source
                   label:(NSString*)label {
  [self loadLibraryText:text source:source label:label quiet:NO];
}

- (void)importShaderLibraryURL:(NSURL*)url {
  const std::string extension = url.pathExtension.lowercaseString.UTF8String ?: "";
  if (extension == "json") {
    const std::string text = read_file_text(url.path);
    if (text.empty()) {
      show_alert(self.window, @"Library import failed",
                 [NSString stringWithFormat:@"Could not read %@", url.path]);
      return;
    }
    [self mergeLibraryText:text source:url.path label:url.lastPathComponent];
    return;
  }
  if (extension == "mtlx") {
    if (g_canvas)
      [g_canvas setStatusText:[NSString stringWithFormat:@"importing materialx %@…",
                                                                 url.lastPathComponent]];
    __weak AppDelegate* weak_self = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        tetopath::MaterialLibrary incoming;
        std::string error;
        const bool ok = tetopath::import_materialx_file(
            url.path.UTF8String ?: "", &incoming, &error);
        const std::string text = ok ? incoming.dump_to_text() : std::string();
        NSString* detail =
            error.empty() ? nil : [NSString stringWithUTF8String:error.c_str()];
        dispatch_async(dispatch_get_main_queue(), ^{
          AppDelegate* strong_self = weak_self;
          if (!strong_self || !g_state) return;
          if (!ok || text.empty()) {
            if (g_canvas) [g_canvas setStatusText:@"library import failed"];
            show_alert(strong_self.window, @"Library import failed",
                       detail.length ? detail
                                     : @"The MaterialX document produced no materials.");
            return;
          }
          [strong_self mergeLibraryText:text source:url.path
                                  label:url.lastPathComponent];
        });
      }
    });
    return;
  }
  if (extension != "orbx") {
    show_alert(self.window, @"Unsupported file",
               [NSString stringWithFormat:@"tetopath material libraries come from .mtlx "
                                          @"documents, .orbx packages, or library .json files."
                                          @"\n\n%@",
                                          url.lastPathComponent]);
    return;
  }
  NSString* script = script_path(@"import_shader_library");
  if (!script) {
    show_alert(self.window, @"Importer missing",
               @"The bundled shader-library translator "
               @"(tools/import_shader_library.py) was not found. Rebuild with build.sh.");
    return;
  }
  NSString* destination = library_staging_path(url.path);
  if (g_canvas)
    [g_canvas setStatusText:[NSString stringWithFormat:@"importing library %@…",
                                                               url.lastPathComponent]];

  __weak AppDelegate* weak_self = self;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    @autoreleasepool {
      std::string log, error;
      const bool ok = run_python(script,
                                 @[ url.path, @"-o", destination,
                                    @"--assets", @"constant" ],
                                 &log, &error);
      const std::string text = ok ? read_file_text(destination) : std::string();
      dispatch_async(dispatch_get_main_queue(), ^{
        AppDelegate* strong_self = weak_self;
        if (!strong_self || !g_state) return;
        if (!ok) {
          NSString* detail = error.empty()
                                 ? [NSString stringWithFormat:@"The translator exited with "
                                                            @"status %d", 1]
                                 : [NSString stringWithUTF8String:error.c_str()];
          if (g_canvas) [g_canvas setStatusText:@"library import failed"];
          show_alert(strong_self.window, @"Library import failed", detail);
          return;
        }
        if (text.empty()) {
          if (g_canvas) [g_canvas setStatusText:@"library import failed"];
          show_alert(strong_self.window, @"Library import failed",
                     [NSString stringWithFormat:@"The translator wrote no library for %@.",
                                                url.lastPathComponent]);
          return;
        }
        [strong_self mergeLibraryText:text source:destination
                                label:url.lastPathComponent];
      });
    }
  });
}

- (void)libraryDidChangeScene {
  if (g_canvas) [g_canvas reloadGraph];
  if (g_panel) [g_panel syncFromScene];
  if (g_camera_panel) [g_camera_panel syncFromScene];
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_library_panel) [g_library_panel reloadFromLibrary];
  if (g_library_popover_grid) [g_library_popover_grid reload];
  [self refreshBar];
  // Add/Assign are document edits: restart now instead of waiting for the
  // fingerprint poll. Add all missing still gets one restart for the batch.
  if (g_state->live) start_render(g_state, "library");
}

- (void)addLibraryEntry:(NSString*)entry_id {
  if (!g_state || !entry_id) return;
  const std::string id = entry_id.UTF8String ?: "";
  const tetopath::LibraryEntry* entry = g_state->library.find(id);
  if (!entry) {
    show_alert(self.window, @"Library entry missing",
               [NSString stringWithFormat:@"The catalog no longer contains %@.", entry_id]);
    return;
  }

  // One selected shape is the target. Add and Assign share this path: Add
  // instantiates on first use, Assign reuses the live Material root and
  // replaces the shape's material link (docs/design/32 §3).
  uint64_t target = 0;
  const std::vector<uint64_t>& selection = g_state->viewport.selection();
  if (selection.size() == 1) {
    const tetopath::Item* item = g_state->scene.get(selection.front());
    if (item && (item->type == "Sphere" || item->type == "Plane" ||
                 item->type == "MeshRef"))
      target = item->id;
  }

  if (target != 0) {
    tetopath::LibraryAssignment assignment;
    std::string error;
    if (!tetopath::assign_library_entry_to_shape(&g_state->scene, g_state->library, id,
                                                 target, &assignment, &error)) {
      show_alert(self.window, @"Assign material failed",
                 [NSString stringWithFormat:@"%s", error.c_str()]);
      return;
    }
    [self libraryDidChangeScene];
    const tetopath::Item* shape = g_state->scene.get(target);
    if (g_canvas)
      [g_canvas setStatusText:live_note(*g_state,
          [NSString stringWithFormat:@"%@ %@ on %@",
                                     assignment.replaced ? @"reassigned" : @"assigned",
                                     entry_id,
                                     ns(shape ? shape->name : std::string("shape"))])];
    return;
  }

  // No single shape selected. An existing entry needs a target to be usable;
  // report that instead of leaving the row as a dead "Added" button.
  if (tetopath::library_entry_present(g_state->scene, id)) {
    if (g_canvas)
      [g_canvas setStatusText:
          @"Select one shape in the 3D view, then click Assign (or drag the row onto it)"];
    return;
  }

  tetopath::LibraryInstance instance;
  std::string error;
  if (!tetopath::instantiate_library_entry(&g_state->scene, *entry, &instance, &error)) {
    show_alert(self.window, @"Add material failed",
               [NSString stringWithFormat:@"%s", error.c_str()]);
    return;
  }
  [self libraryDidChangeScene];
  if (g_canvas)
    [g_canvas setStatusText:live_note(*g_state,
        [NSString stringWithFormat:@"added %@ · select one shape and click Assign",
                                   entry_id])];
}

- (void)applyLibraryEntry:(NSString*)entry_id {
  if (!g_state || !entry_id) return;
  const std::string id = entry_id.UTF8String ?: "";
  if (!g_state->library.find(id)) {
    show_alert(self.window, @"Library entry missing",
               [NSString stringWithFormat:@"The catalog no longer contains %@.", entry_id]);
    return;
  }

  // Apply to every selected shape; the material browser is the fast path for
  // "try this on the thing I picked". No selection is a hint, never a guess.
  std::vector<uint64_t> targets;
  for (uint64_t selected : g_state->viewport.selection()) {
    const tetopath::Item* item = g_state->scene.get(selected);
    if (item && (item->type == "Sphere" || item->type == "Plane" ||
                 item->type == "MeshRef"))
      targets.push_back(selected);
  }
  if (targets.empty()) {
    if (g_canvas)
      [g_canvas setStatusText:
          @"Select a mesh in the 3D view, then click a material"];
    return;
  }

  size_t applied = 0;
  bool replaced = false;
  std::string first_error;
  for (uint64_t target : targets) {
    tetopath::LibraryAssignment assignment;
    std::string error;
    if (tetopath::assign_library_entry_to_shape(&g_state->scene, g_state->library,
                                                id, target, &assignment, &error)) {
      ++applied;
      replaced = replaced || assignment.replaced;
    } else if (first_error.empty()) {
      first_error = error;
    }
  }
  if (applied == 0) {
    show_alert(self.window, @"Assign material failed",
               [NSString stringWithFormat:@"%s", first_error.c_str()]);
    return;
  }
  [self libraryDidChangeScene];
  if (g_canvas) {
    NSString* verb = replaced ? @"reassigned" : @"applied";
    NSString* note =
        applied == 1
            ? [NSString stringWithFormat:@"%@ %@ on 1 mesh", verb, entry_id]
            : [NSString stringWithFormat:@"%@ %@ on %zu meshes", verb, entry_id,
                                         applied];
    [g_canvas setStatusText:live_note(*g_state, note)];
  }
}

- (void)startLibraryThumbnails {
  if (!g_state || g_state->library.entries.empty()) return;
  if (g_state->library_thumb_dir.empty())
    g_state->library_thumb_dir = library_thumb_directory(g_state->library_path);
  if (g_state->library_thumbs_running.exchange(true)) return;

  std::vector<tetopath::LibraryEntry> pending;
  for (const tetopath::LibraryEntry& entry : g_state->library.entries) {
    if (!entry.icon.empty()) continue;  // document-supplied icon wins
    const std::string path =
        library_thumb_path(g_state->library_thumb_dir, entry.id);
    if (path.empty()) continue;
    if (![[NSFileManager defaultManager] fileExistsAtPath:ns(path)])
      pending.push_back(entry);
  }
  if (pending.empty()) {
    g_state->library_thumbs_running = false;
    return;
  }

  // One background pass, one entry at a time. The document supervisor is never
  // touched: a preview is a second RenderSupervisor with its own generation
  // (docs/design/26 §4.1). PNG encoding and the tile update happen on main.
  const std::string directory = g_state->library_thumb_dir;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    @autoreleasepool {
      for (const tetopath::LibraryEntry& entry : pending) {
        tetopath::Scene scene;
        std::string error;
        if (!tetopath::build_library_preview_scene(entry, &scene, &error))
          continue;

        std::vector<unsigned char> rgb;
        int width = 0;
        int height = 0;
        {
          tetopath::RenderSupervisor supervisor(
              [&](const unsigned char* bytes, int w, int h,
                  tetopath::SupervisorStatus) {
                rgb.assign(bytes, bytes + static_cast<size_t>(w) *
                                             static_cast<size_t>(h) * 3);
                width = w;
                height = h;
              },
              [](tetopath::SupervisorStatus) {});
          tetopath::SupervisorConfig config;
          config.spp = 16;
          config.resolution = "128x128";
          config.backend = tetopath::SupervisorBackend::kMetal;
          config.allow_cpu_fallback = false;
          config.label = "library thumbnail";
          supervisor.start(scene, config);
          supervisor.wait();
        }
        if (width <= 0 || height <= 0 || rgb.empty()) continue;

        const std::string path = library_thumb_path(directory, entry.id);
        NSString* entry_id = ns(entry.id);
        dispatch_async(dispatch_get_main_queue(), ^{
          if (!write_png(path, rgb, width, height)) return;
          // A library imported while this pass was running owns a new
          // directory; do not paint an old preview into the new grid.
          if (!g_state || g_state->library_thumb_dir != directory) return;
          // Both catalog views consume the same PNG: the Library tab's rows
          // and the transient Materials palette. Updating only one left the
          // other on its neutral placeholder until the next reload.
          if (g_library_panel)
            [g_library_panel setThumbnailPath:ns(path) forEntry:entry_id];
          if (g_library_popover_grid)
            [g_library_popover_grid setThumbnailPath:ns(path) forEntry:entry_id];
        });
      }
      dispatch_async(dispatch_get_main_queue(), ^{
        if (g_state) g_state->library_thumbs_running = false;
        // A row built while this pass was running could have missed its
        // per-entry update, so reconcile the visible list once at the end.
        if (g_library_panel) [g_library_panel reloadFromLibrary];
      });
    }
  });
}

- (void)toggleMaterialsPopover {
  if (!g_bar || !g_state) return;
  if (g_library_popover.isShown) {
    [g_library_popover close];
    return;
  }
  if (g_state->library.entries.empty()) {
    if (g_canvas)
      [g_canvas setStatusText:
          @"No library loaded: File → Import Shader Library…"];
    return;
  }

  if (!g_library_popover) {
    g_library_popover = [[NSPopover alloc] init];
    g_library_popover.behavior = NSPopoverBehaviorTransient;
    g_library_popover.animates = YES;

    NSScrollView* scroll =
        [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 460, 420)];
    scroll.drawsBackground = YES;
    scroll.backgroundColor = [NSColor colorWithCalibratedWhite:0.145 alpha:1.0];
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.borderType = NSNoBorder;

    LibraryGridView* grid =
        [[LibraryGridView alloc] initWithFrame:NSMakeRect(0, 0, 444, 420)];
    __weak AppDelegate* weak_self = self;
    grid.applyHandler = ^(NSString* entry_id) {
      [weak_self applyLibraryEntry:entry_id];
    };
    grid.addHandler = ^(NSString* entry_id) {
      [weak_self addLibraryEntry:entry_id];
    };
    scroll.documentView = grid;

    NSViewController* controller = [[NSViewController alloc] init];
    controller.view = scroll;
    g_library_popover.contentViewController = controller;
    g_library_popover.contentSize = NSMakeSize(460, 420);
    g_library_popover_grid = grid;
  }

  [g_library_popover_grid reload];
  [self startLibraryThumbnails];
  [g_library_popover
      showRelativeToRect:[g_bar frameForAction:tetopath::BarAction::kMaterials]
                  ofView:g_bar
           preferredEdge:NSRectEdgeMaxY];
}

- (void)loadInitialLibrary {
  if (!g_state) return;
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  NSString* last = [defaults stringForKey:@"tetopath.lastLibraryPath"];
  if (last.length && [[NSFileManager defaultManager] fileExistsAtPath:last]) {
    const std::string text = read_file_text(last);
    if (!text.empty() &&
        [self loadLibraryText:text source:last label:last.lastPathComponent
                        quiet:YES])
      return;
  }

  // The committed catalog is the out-of-the-box library. It is copied into the
  // app bundle by build.sh; running from a plain build directory falls back to
  // the repository copy.
  NSString* bundled =
      [[NSBundle mainBundle] pathForResource:@"example2" ofType:@"json"];
  if (!bundled) {
    NSString* repo = [[[NSBundle mainBundle].bundlePath
        stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
    bundled = [repo stringByAppendingPathComponent:@"library/example2.json"];
  }
  if (!bundled || ![[NSFileManager defaultManager] fileExistsAtPath:bundled])
    return;
  const std::string text = read_file_text(bundled);
  if (text.empty()) return;
  [self loadLibraryText:text source:bundled label:@"example2.json" quiet:YES];
}

- (void)addAllLibraryEntries {
  if (!g_state) return;
  size_t added = 0, skipped = 0;
  std::string first_error;
  for (const tetopath::LibraryEntry& entry : g_state->library.entries) {
    if (tetopath::library_entry_present(g_state->scene, entry.id)) {
      ++skipped;
      continue;
    }
    tetopath::LibraryInstance instance;
    std::string error;
    if (!tetopath::instantiate_library_entry(&g_state->scene, entry, &instance, &error)) {
      if (first_error.empty()) first_error = error;
      continue;
    }
    ++added;
  }
  if (added > 0) [self libraryDidChangeScene];
  if (!first_error.empty()) {
    show_alert(self.window, @"Some materials were not added",
               [NSString stringWithFormat:@"%zu added, %zu skipped, %zu failed.\n\n%s",
                                          added, skipped,
                                          g_state->library.entries.size() - added - skipped,
                                          first_error.c_str()]);
    return;
  }
  if (g_canvas)
    [g_canvas setStatusText:live_note(*g_state,
        [NSString stringWithFormat:@"added %zu materials (%zu already present)",
                                   added, skipped])];
}

- (void)loadSceneText:(NSString*)text
               source:(NSString*)source
                label:(NSString*)label
              summary:(NSString*)summary {
  if (!g_state) return;
  tetopath::Scene parsed;
  std::string error;
  if (!parsed.parse_from_text(text.UTF8String ?: "", &error)) {
    show_alert(self.window, @"Import failed",
               [NSString stringWithFormat:@"Scene parse error: %s", error.c_str()]);
    return;
  }

  // Scene::by_id holds raw item pointers, so rebuild after the swap (doc 15
  // §6). The live watch resets its baseline, then one supervised start renders
  // the imported document through the normal path.
  g_state->scene = std::move(parsed);
  g_state->scene.rebuild_index();
  g_state->watch.reset(g_state->scene);
  g_state->lighting_history.reset(g_state->scene);
  g_state->modeling_history.reset(g_state->scene);
  g_state->transform = tetopath::TransformSession{};
  g_state->transform_mode = tetopath::TransformMode::kNone;
  g_state->surface_focus_tool = false;
  g_state->viewport.clear_component_selection();
  g_state->viewport.clear_pivot();
  g_state->last_edit_family = 0;
  g_state->selected_lights.clear();
  g_state->has_preset_compare = false;
  g_state->lighting_bypass = false;
  g_state->lighting_pending_commit = false;
  g_state->document_path = source.UTF8String ?: "";
  // A new document owns a new render camera: drop the transient free view and
  // rebuild picks/bounds from the imported plan.
  sync_navigation(g_state, true);
  g_state->viewport.reset_view(g_state->scene);
  g_state->nav_dirty = false;
  g_state->nav_final = false;

  if (g_panel) [g_panel syncFromScene];
  if (g_camera_panel) [g_camera_panel syncFromScene];
  if (g_lighting_panel) [g_lighting_panel rebuild];
  if (g_library_panel) [g_library_panel reloadFromLibrary];
  [self refreshBar];
  if (g_canvas) {
    [g_canvas reloadGraph];
    [g_canvas setStatusText:[NSString stringWithFormat:@"imported %@", label]];
  }

  start_render(g_state, std::string("import ") + (label.UTF8String ?: ""));

  NSString* info = summary;
  if (!info.length)
    info = [NSString stringWithFormat:@"%zu items · %zu links",
                                      g_state->scene.items.size(),
                                      g_state->scene.links.size()];
  if (!scene_has_shapes(g_state->scene)) {
    if (info.length) info = [info stringByAppendingString:@"\n\n"];
    info = [info stringByAppendingString:
                     @"No renderable shapes in this scene; the renderer will report the gap "
                     @"instead of drawing an empty frame."];
  }
  show_alert(self.window, [NSString stringWithFormat:@"Imported %@", label], info);
}

- (NSString*)copyMeshSidecarsTo:(NSURL*)destination {
  if (!g_state || g_state->document_path.empty()) return nil;
  NSString* source_dir = [[NSString stringWithUTF8String:g_state->document_path.c_str()]
      stringByDeletingLastPathComponent];
  NSString* dest_dir = [destination.path stringByDeletingLastPathComponent];
  NSFileManager* fm = [NSFileManager defaultManager];
  NSMutableArray<NSString*>* failures = [NSMutableArray array];
  for (const tetopath::Item& item : g_state->scene.items) {
    if (item.type != "MeshRef") continue;
    const tetopath::Channel* c = item.find("meshFile");
    if (!c || c->type != tetopath::Channel::kString || c->s.empty()) continue;
    NSString* relative = [NSString stringWithUTF8String:c->s.c_str()];
    if (!relative || relative.isAbsolutePath) continue;
    NSString* src = [source_dir stringByAppendingPathComponent:relative];
    NSString* dst = [dest_dir stringByAppendingPathComponent:relative];
    if ([src isEqualToString:dst] || ![fm fileExistsAtPath:src]) continue;
    [fm createDirectoryAtPath:[dst stringByDeletingLastPathComponent]
        withIntermediateDirectories:YES
                         attributes:nil
                              error:nil];
    if ([fm fileExistsAtPath:dst]) [fm removeItemAtPath:dst error:nil];
    NSError* copy_error = nil;
    if (![fm copyItemAtPath:src toPath:dst error:&copy_error])
      [failures addObject:[NSString stringWithFormat:@"%@ (%@)", relative,
          copy_error.localizedDescription ?: @"copy failed"]];
  }
  return failures.count ? [failures componentsJoinedByString:@", "] : nil;
}

- (void)exportScene:(id)sender {
  (void)sender;
  if (!g_state) return;
  NSSavePanel* panel = [NSSavePanel savePanel];
  panel.allowedContentTypes = @[ [UTType typeWithFilenameExtension:@"mrx"] ];
  panel.canCreateDirectories = YES;
  NSString* name = @"scene.mrx";
  if (!g_state->document_path.empty()) {
    NSString* document =
        [NSString stringWithUTF8String:g_state->document_path.c_str()];
    NSString* stem = [document.lastPathComponent stringByDeletingPathExtension];
    name = [stem stringByAppendingPathExtension:@"mrx"];
    panel.directoryURL =
        [NSURL fileURLWithPath:[document stringByDeletingLastPathComponent] isDirectory:YES];
  }
  panel.nameFieldStringValue = name;
  panel.message = @"Export the current document as a native tetopath scene";

  __weak AppDelegate* weak_self = self;
  [panel beginSheetModalForWindow:self.window
               completionHandler:^(NSModalResponse result) {
                 AppDelegate* strong_self = weak_self;
                 if (!strong_self || result != NSModalResponseOK || !panel.URL || !g_state) return;
                 NSString* text =
                     [NSString stringWithUTF8String:g_state->scene.dump_to_text().c_str()];
                 NSError* error = nil;
                 const BOOL ok = [[text dataUsingEncoding:NSUTF8StringEncoding]
                     writeToURL:panel.URL
                       options:NSDataWritingAtomic
                         error:&error];
                 if (!ok) {
                   show_alert(strong_self.window, @"Export failed",
                              error.localizedDescription ?: @"Could not write the scene.");
                   return;
                 }
                 NSString* sidecar_warning =
                     [strong_self copyMeshSidecarsTo:panel.URL];
                 g_state->document_path = panel.URL.path.UTF8String ?: "";
                 if (g_canvas)
                   [g_canvas setStatusText:[NSString stringWithFormat:@"exported %@",
                                                                      panel.URL.path]];
                 if (sidecar_warning)
                   show_alert(strong_self.window, @"Export warning",
                              [NSString stringWithFormat:
                                            @"The scene was written, but these mesh sidecars "
                                            @"could not be copied: %@",
                                            sidecar_warning]);
               }];
}

- (void)refreshBar {
  if (!g_bar || !g_state) return;
  tetopath::BarContext ctx;
  ctx.has_kernel_item = g_state->scene.find_first("KernelSettings") != nullptr;
  ctx.has_render = g_state->supervisor != nullptr;
  ctx.has_log = true;
  ctx.pass_count = g_state->scene.outputs.size();
  [g_bar setContext:ctx];
}

- (void)handleBarAction:(tetopath::BarAction)action {
  if (!g_bar) return;
  switch (action) {
    case tetopath::BarAction::kBeauty:
      [g_bar setActiveAction:action];
      [g_bar setStatusText:@""];
      if (g_view) [self.window makeFirstResponder:g_view];
      break;
    case tetopath::BarAction::kKernel:
      [g_bar setActiveAction:action];
      [self selectSettingsTab:@"kernel"];
      if (g_panel) [g_panel revealSection:@"Kernel settings"];
      break;
    case tetopath::BarAction::kCamera:
      [g_bar setActiveAction:action];
      [self selectSettingsTab:@"camera"];
      if (g_camera_panel) [g_camera_panel syncFromScene];
      break;
    case tetopath::BarAction::kPasses:
      [g_bar setActiveAction:action];
      [self selectSettingsTab:@"kernel"];
      if (g_panel) [g_panel revealSection:@"Kernel settings"];
      [g_bar setStatusText:@"Passes: AOV display arrives in P2"];
      break;
    case tetopath::BarAction::kMaterials:
      // A transient palette, not a settings section: the active highlight and
      // the selected tab stay where they were (docs/design/24 §2.1).
      [self toggleMaterialsPopover];
      break;
    case tetopath::BarAction::kLog:
      [g_bar setActiveAction:action];
      [g_bar setStatusText:self.window.title];
      break;
  }
}

- (NSTabViewItem*)settingsTab:(NSString*)identifier {
  for (NSTabViewItem* item in g_settings_tabs.tabViewItems)
    if ([item.identifier isEqual:identifier]) return item;
  return nil;
}

- (void)selectSettingsTab:(NSString*)identifier {
  NSTabViewItem* item = [self settingsTab:identifier];
  if (item) [g_settings_tabs selectTabViewItem:item];
}

- (void)tabView:(NSTabView*)tabView didSelectTabViewItem:(NSTabViewItem*)item {
  if (tabView != g_settings_tabs || !g_bar) return;
  if ([item.identifier isEqual:@"library"]) {
    if (g_library_panel) [g_library_panel reloadFromLibrary];
    return;
  }
  if ([item.identifier isEqual:@"lighting"]) {
    if (g_lighting_panel) [g_lighting_panel rebuild];
    [g_bar setActiveAction:tetopath::BarAction::kKernel];
    return;
  }
  if ([item.identifier isEqual:@"camera"]) {
    if (g_camera_panel) [g_camera_panel syncFromScene];
    [g_bar setActiveAction:tetopath::BarAction::kCamera];
  } else {
    [g_bar setActiveAction:tetopath::BarAction::kKernel];
  }
}

// ── workspace proportions ──────────────────────────────────────────────────
// The viewport is allowed to consume surplus window width/height; the node
// graph and inspector keep their useful working size. Divider positions are
// clamped so no pane can be dragged away, and the last two panes can be
// collapsed with a divider double-click or the View menu.
- (CGFloat)splitView:(NSSplitView*)splitView
    constrainSplitPosition:(CGFloat)proposed
               ofSubviewAt:(NSInteger)dividerIndex {
  (void)dividerIndex;
  const CGFloat divider = splitView.dividerThickness;
  if (splitView == g_workspace_split) {
    const CGFloat axis = splitView.bounds.size.width - divider;
    const CGFloat minimum = std::min(kMinWorkspaceWidth, axis);
    const CGFloat maximum = std::max(minimum, axis - kMinInspectorWidth);
    return std::max(minimum, std::min(proposed, maximum));
  }
  if (splitView == g_editor_split) {
    // The first subview is the viewport on top; the divider coordinate is the
    // graph height measured from the bottom of the split view.
    const CGFloat axis = splitView.bounds.size.height - divider;
    const CGFloat minimum = std::min(kMinEditorHeight, axis);
    const CGFloat maximum = std::max(minimum, axis - kMinViewportHeight);
    return std::max(minimum, std::min(proposed, maximum));
  }
  return proposed;
}

- (BOOL)splitView:(NSSplitView*)splitView canCollapseSubview:(NSView*)subview {
  if (splitView == g_workspace_split) return subview == g_inspector_pane;
  if (splitView == g_editor_split) return subview == g_node_pane;
  return NO;
}

- (BOOL)splitView:(NSSplitView*)splitView
    shouldCollapseSubview:(NSView*)subview
    forDoubleClickOnDividerAtIndex:(NSInteger)dividerIndex {
  (void)dividerIndex;
  return [self splitView:splitView canCollapseSubview:subview];
}

- (void)splitViewDidResizeSubviews:(NSNotification*)note {
  (void)note;
  if (g_restoring_layout) return;
  NSSplitView* splitView = note.object;
  if (splitView == g_workspace_split && g_inspector_pane &&
      !g_inspector_pane.hidden) {
    g_saved_inspector_width = std::max(kMinInspectorWidth,
                                       g_inspector_pane.frame.size.width);
  }
  if (splitView == g_editor_split && g_node_pane && !g_node_pane.hidden) {
    g_saved_editor_height = std::max(kMinEditorHeight,
                                     g_node_pane.frame.size.height);
  }
  [self saveWorkspaceLayout];
}

- (void)saveWorkspaceLayout {
  if (g_restoring_layout) return;
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  [defaults setDouble:g_saved_inspector_width
               forKey:@"tetopath.workspace.inspectorWidth"];
  [defaults setDouble:g_saved_editor_height
               forKey:@"tetopath.workspace.editorHeight"];
  [defaults setBool:(g_node_pane ? g_node_pane.hidden : NO)
             forKey:@"tetopath.workspace.nodeCollapsed"];
  [defaults setBool:(g_inspector_pane ? g_inspector_pane.hidden : NO)
             forKey:@"tetopath.workspace.inspectorCollapsed"];
}

- (void)toggleNodeEditor:(id)sender {
  (void)sender;
  if (!g_editor_split || !g_node_pane) return;
  g_restoring_layout = YES;
  if (g_node_pane.hidden) {
    g_node_pane.hidden = NO;
    const CGFloat axis = g_editor_split.bounds.size.height -
                         g_editor_split.dividerThickness;
    const CGFloat position = std::max(kMinEditorHeight,
                                      std::min(g_saved_editor_height,
                                               axis - kMinViewportHeight));
    [g_editor_split setPosition:position ofDividerAtIndex:0];
  } else {
    g_saved_editor_height = std::max(kMinEditorHeight,
                                     g_node_pane.frame.size.height);
    g_node_pane.hidden = YES;
  }
  [g_editor_split adjustSubviews];
  g_restoring_layout = NO;
  [self saveWorkspaceLayout];
  if (g_view) [g_view setNeedsDisplay:YES];
}

- (void)toggleInspector:(id)sender {
  (void)sender;
  if (!g_workspace_split || !g_inspector_pane) return;
  g_restoring_layout = YES;
  if (g_inspector_pane.hidden) {
    g_inspector_pane.hidden = NO;
    const CGFloat axis =
        g_workspace_split.bounds.size.width - g_workspace_split.dividerThickness;
    const CGFloat position =
        std::max(kMinWorkspaceWidth,
                 std::min(axis - g_saved_inspector_width, axis - kMinInspectorWidth));
    [g_workspace_split setPosition:position ofDividerAtIndex:0];
  } else {
    g_saved_inspector_width = std::max(kMinInspectorWidth,
                                       g_inspector_pane.frame.size.width);
    g_inspector_pane.hidden = YES;
  }
  [g_workspace_split adjustSubviews];
  g_restoring_layout = NO;
  [self saveWorkspaceLayout];
  if (g_view) [g_view setNeedsDisplay:YES];
}

- (void)resetWorkspaceLayout:(id)sender {
  (void)sender;
  if (!g_workspace_split || !g_editor_split) return;
  g_restoring_layout = YES;
  g_saved_inspector_width = kDefaultInspectorWidth;
  g_saved_editor_height = kDefaultEditorHeight;
  if (g_node_pane) g_node_pane.hidden = NO;
  if (g_inspector_pane) g_inspector_pane.hidden = NO;
  [g_workspace_split adjustSubviews];
  [g_editor_split adjustSubviews];
  const CGFloat workspace_axis =
      g_workspace_split.bounds.size.width - g_workspace_split.dividerThickness;
  const CGFloat editor_axis =
      g_editor_split.bounds.size.height - g_editor_split.dividerThickness;
  [g_workspace_split
      setPosition:std::max(kMinWorkspaceWidth,
                           workspace_axis - kDefaultInspectorWidth)
      ofDividerAtIndex:0];
  [g_editor_split
      setPosition:std::max(kMinEditorHeight,
                           std::min(kDefaultEditorHeight,
                                    editor_axis - kMinViewportHeight))
      ofDividerAtIndex:0];
  g_restoring_layout = NO;
  [self saveWorkspaceLayout];
  if (g_view) [g_view setNeedsDisplay:YES];
}

- (void)applicationDidFinishLaunching:(NSNotification*)n {
  (void)n;

  NSRect frame = NSMakeRect(0, 0, 1120, 740);
  NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable;
  self.window = [[NSWindow alloc] initWithContentRect:frame
                                            styleMask:style
                                              backing:NSBackingStoreBuffered
                                                defer:NO];
  [self.window setTitle:@"tetopath"];
  [self.window setBackingType:NSBackingStoreBuffered];
  self.window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  self.window.minSize = NSMakeSize(960.0, 600.0);
  [self.window center];

  // Three panes, two real dividers: the progressive render and node graph
  // share the workspace, while the inspector keeps a compact fixed-width
  // surface. Both dividers are draggable and double-click collapsible; the
  // rendered viewport holds the growth when the window changes size.
  NSView* container = [[NSView alloc] initWithFrame:frame];
  container.autoresizesSubviews = YES;
  container.wantsLayer = YES;
  container.layer.backgroundColor = Theme::window().CGColor;

  const CGFloat bar_height = 34.0;
  const CGFloat content_height = frame.size.height - bar_height;
  NSUserDefaults* layout_defaults = [NSUserDefaults standardUserDefaults];
  g_saved_inspector_width =
      [layout_defaults objectForKey:@"tetopath.workspace.inspectorWidth"]
          ? [layout_defaults doubleForKey:@"tetopath.workspace.inspectorWidth"]
          : kDefaultInspectorWidth;
  g_saved_editor_height =
      [layout_defaults objectForKey:@"tetopath.workspace.editorHeight"]
          ? [layout_defaults doubleForKey:@"tetopath.workspace.editorHeight"]
          : kDefaultEditorHeight;
  g_saved_inspector_width =
      std::max(kMinInspectorWidth,
               std::min(g_saved_inspector_width,
                        frame.size.width - kMinWorkspaceWidth));
  g_saved_editor_height =
      std::max(kMinEditorHeight,
               std::min(g_saved_editor_height,
                        content_height - kMinViewportHeight));
  const CGFloat left_width = frame.size.width - g_saved_inspector_width;
  const CGFloat viewport_height = content_height - g_saved_editor_height;

  RenderView* view = [[RenderView alloc]
      initWithFrame:NSMakeRect(0, g_saved_editor_height, left_width,
                               viewport_height)];
  view.autoresizingMask = NSViewNotSizable;
  g_view = view;

  // File drops reuse the exact File → Import Scene path (docs/design/32 §4):
  // one file, same replace policy, same report.
  __weak AppDelegate* weak_drop_self = self;
  view.sceneDropHandler = ^(NSURL* url) {
    AppDelegate* strong_self = weak_drop_self;
    if (strong_self) [strong_self importURL:url];
  };

  NodeEditorPane* graph =
      [[NodeEditorPane alloc] initWithFrame:NSMakeRect(0, 0, left_width,
                                                       g_saved_editor_height)];
  graph.autoresizingMask = NSViewNotSizable;
  g_node_pane = graph;

  NSSplitView* editor_split =
      [[NSSplitView alloc] initWithFrame:NSMakeRect(0, 0, left_width,
                                                    content_height)];
  editor_split.autoresizingMask = NSViewNotSizable;
  editor_split.vertical = NO;
  editor_split.dividerStyle = NSSplitViewDividerStyleThin;
  editor_split.delegate = self;
  editor_split.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  [editor_split addSubview:view];
  [editor_split addSubview:graph];
  [editor_split setHoldingPriority:250 forSubviewAtIndex:0];
  [editor_split setHoldingPriority:260 forSubviewAtIndex:1];
  g_editor_split = editor_split;

  SettingsPanel* panel = [[SettingsPanel alloc]
      initWithFrame:NSMakeRect(0, 0, g_saved_inspector_width, content_height)];
  panel.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  g_panel = panel;

  CameraPanel* camera = [[CameraPanel alloc]
      initWithFrame:NSMakeRect(0, 0, g_saved_inspector_width, content_height)];
  camera.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  g_camera_panel = camera;

  LibraryPanel* library = [[LibraryPanel alloc]
      initWithFrame:NSMakeRect(0, 0, g_saved_inspector_width, content_height)];
  library.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  library.importHandler = ^{
    [self importShaderLibrary:nil];
  };
  library.applyHandler = ^(NSString* entry_id) {
    [self applyLibraryEntry:entry_id];
  };
  library.addHandler = ^(NSString* entry_id) {
    [self addLibraryEntry:entry_id];
  };
  library.addAllHandler = ^{
    [self addAllLibraryEntries];
  };
  g_library_panel = library;

  // Lighting lab state is host state: the rig library and debug prefs are
  // app-level, while the lighting history baseline belongs to this document.
  load_lighting_debug_prefs(g_state);
  load_lighting_rig_library(g_state);
  g_state->lighting_history.reset(g_state->scene);
  load_modeling_preferences(g_state);
  g_state->modeling_history.reset(g_state->scene);

  LightingPanel* lighting = [[LightingPanel alloc]
      initWithFrame:NSMakeRect(0, 0, g_saved_inspector_width, content_height)];
  lighting.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

  // The right pane is one surface with four document tabs: Kernel settings,
  // the render camera, the imported material catalog, and the lighting lab.
  // The first two write the scene and share the live restart; the Library tab
  // only appends to it through the same document edit path (docs/design/25
  // §3.7, 26).
  NSTabView* tabs = [[NSTabView alloc]
      initWithFrame:NSMakeRect(0, 0, g_saved_inspector_width, content_height)];
  tabs.autoresizingMask = NSViewNotSizable;
  tabs.tabViewType = NSTopTabsBezelBorder;
  tabs.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  tabs.delegate = self;
  g_inspector_pane = tabs;

  NSTabViewItem* kernel_tab = [[NSTabViewItem alloc] initWithIdentifier:@"kernel"];
  kernel_tab.label = @"Kernel";
  kernel_tab.view = panel;
  [tabs addTabViewItem:kernel_tab];

  NSTabViewItem* camera_tab = [[NSTabViewItem alloc] initWithIdentifier:@"camera"];
  camera_tab.label = @"Camera";
  camera_tab.view = camera;
  [tabs addTabViewItem:camera_tab];

  NSTabViewItem* library_tab = [[NSTabViewItem alloc] initWithIdentifier:@"library"];
  library_tab.label = @"Library";
  library_tab.view = library;
  [tabs addTabViewItem:library_tab];

  NSTabViewItem* lighting_tab = [[NSTabViewItem alloc] initWithIdentifier:@"lighting"];
  lighting_tab.label = @"Lighting";
  lighting_tab.view = lighting;
  [tabs addTabViewItem:lighting_tab];

  NSSplitView* workspace_split =
      [[NSSplitView alloc] initWithFrame:NSMakeRect(0, bar_height,
                                                    frame.size.width,
                                                    content_height)];
  workspace_split.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  workspace_split.vertical = YES;
  workspace_split.dividerStyle = NSSplitViewDividerStyleThin;
  workspace_split.delegate = self;
  workspace_split.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  [workspace_split addSubview:editor_split];
  [workspace_split addSubview:tabs];
  [workspace_split setHoldingPriority:250 forSubviewAtIndex:0];
  [workspace_split setHoldingPriority:260 forSubviewAtIndex:1];
  g_workspace_split = workspace_split;

  g_restoring_layout = YES;
  [workspace_split adjustSubviews];
  [editor_split adjustSubviews];
  [workspace_split setPosition:(frame.size.width - g_saved_inspector_width)
              ofDividerAtIndex:0];
  [editor_split setPosition:g_saved_editor_height ofDividerAtIndex:0];
  const BOOL node_collapsed =
      [layout_defaults boolForKey:@"tetopath.workspace.nodeCollapsed"];
  const BOOL inspector_collapsed =
      [layout_defaults boolForKey:@"tetopath.workspace.inspectorCollapsed"];
  if (node_collapsed) graph.hidden = YES;
  if (inspector_collapsed) tabs.hidden = YES;
  [workspace_split adjustSubviews];
  [editor_split adjustSubviews];
  g_restoring_layout = NO;

  [container addSubview:workspace_split];
  g_settings_tabs = tabs;

  BottomBarView* bar = [[BottomBarView alloc]
      initWithFrame:NSMakeRect(0, 0, frame.size.width, bar_height)];
  bar.autoresizingMask = NSViewWidthSizable;
  bar.handler = ^(tetopath::BarAction action) {
    [self handleBarAction:action];
  };
  [container addSubview:bar];
  g_bar = bar;

  [self.window setContentView:container];
  [self.window makeKeyAndOrderFront:nil];
  view.nextResponder = nil;
  [self.window makeFirstResponder:view];

  g_state->supervisor = std::make_unique<tetopath::RenderSupervisor>(
      [view](const unsigned char* rgb, int w, int h,
             tetopath::SupervisorStatus st) {
        AppState* state = g_state;
        if (!state || state->display_token.load() != st.token) return;
        {
          std::lock_guard<std::mutex> lock(state->mu);
          state->rgb.assign(rgb, rgb + size_t(w) * size_t(h) * 3);
          state->w = w;
          state->h = h;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          AppState* s = g_state;
          if (!s || s->display_token.load() != st.token) return;
          view.window.title = status_title(st);
          if (g_panel) [g_panel updateCausticStatus:st.stats];
          [view setNeedsDisplay:YES];
        });
      },
      [view](tetopath::SupervisorStatus st) {
        AppState* state = g_state;
        if (!state || state->display_token.load() != st.token) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          AppState* s = g_state;
          if (!s || s->display_token.load() != st.token) return;
          view.window.title = status_title(st);
          if (g_panel) [g_panel updateCausticStatus:st.stats];
          [view setNeedsDisplay:YES];
        });
      });

  // Navigation defaults are documented in code; a persisted JSON file overrides
  // them. The first reset locks the transient view to the document camera.
  load_navigation_preferences(g_state);
  sync_navigation(g_state, true);
  g_state->viewport.reset_view(g_state->scene);
  g_state->nav_last_tick = [NSDate timeIntervalSinceReferenceDate];

  g_state->watch.reset(g_state->scene);
  [self refreshBar];
  [self loadInitialLibrary];
  start_render(g_state, "");

  // Standing live pass: the reference's idle visitor, as a throttled timer.
  // A change cancels the in-flight generation and starts a new one.
  [NSTimer scheduledTimerWithTimeInterval:0.1
                                   repeats:YES
                                     block:^(NSTimer* timer) {
    (void)timer;
    AppState* state = g_state;
    if (!state) return;
    const double now = [NSDate timeIntervalSinceReferenceDate];
    if (state->lighting_pending_commit &&
        now >= state->lighting_edit_deadline) {
      state->lighting_pending_commit = false;
      state->lighting_history.record(state->scene);
      if (g_lighting_panel) [g_lighting_panel refreshStatus];
    }
    if (!state->live) return;
    tetopath::LiveDiff diff = state->watch.poll(state->scene);
    if (!diff.changed) return;
    if (g_panel) [g_panel syncFromScene];
    if (g_camera_panel) [g_camera_panel syncFromScene];
    if (g_lighting_panel) [g_lighting_panel refreshStatus];
    if (g_canvas) [g_canvas reloadGraph];
    [self refreshBar];
    sync_navigation(state, false);
    start_render(state, diff.summary());
  }];

  // Navigation clock: inertia, continuous spin, and the preview/refine cadence.
  // Camera changes never enter the live-scene fingerprint, so this timer owns
  // their restarts instead of the document watcher.
  [NSTimer scheduledTimerWithTimeInterval:1.0 / 60.0
                                   repeats:YES
                                     block:^(NSTimer* timer) {
    (void)timer;
    AppState* state = g_state;
    if (!state) return;
    const double now = [NSDate timeIntervalSinceReferenceDate];
    double dt = now - state->nav_last_tick;
    state->nav_last_tick = now;
    if (!(dt > 0.0) || dt > 0.25) dt = 1.0 / 60.0;
    const bool moving = state->viewport.advance(dt);
    if (moving) {
      state->nav_dirty = true;
      state->nav_final = true;  // refine once momentum/spin stops
      if (g_view) [g_view setNeedsDisplay:YES];
    }
    const bool settled = state->nav_settle_deadline <= 0.0 ||
                         now >= state->nav_settle_deadline;
    if (!moving && !state->viewport.navigating() && state->nav_final &&
        settled) {
      state->nav_final = false;
      state->nav_dirty = false;
      state->nav_settle_deadline = 0.0;
      state->nav_last_preview = now;
      start_render(state, "navigate", false);
    } else if (state->nav_dirty && now - state->nav_last_preview >= 0.09) {
      state->nav_dirty = false;
      state->nav_last_preview = now;
      start_render(state, "navigate", true);
    }
  }];
}

- (void)applicationWillTerminate:(NSNotification*)n {
  (void)n;
  if (g_state) {
    save_navigation_preferences(g_state);
    save_modeling_preferences(g_state);
    if (g_state->supervisor) g_state->supervisor->stop();
  }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)a { (void)a; return YES; }
@end

namespace {
void start_render(AppState* state, std::string reason, bool preview) {
  tetopath::SupervisorConfig cfg;
  // A navigation preview trades samples for latency; the release restart goes
  // back to the full progressive budget. Resolution is unchanged so the image
  // does not jump between the preview and the refined frame.
  cfg.spp = preview ? 1 : 64;
  cfg.resolution = "320x240";
  cfg.base_dir = directory_with_slash(state->document_path);
  // Metal is the only backend (docs/design/29 §0). A missing device or a
  // transport failure is reported as an error in the title/status, never
  // silently replaced by the CPU oracle.
  cfg.backend = tetopath::SupervisorBackend::kMetal;
  cfg.allow_cpu_fallback = false;
  cfg.caustics = state->caustics;
  cfg.caustic_photons = state->caustic_photons;
  cfg.caustic_radius_scale = state->caustic_radius_scale;
  cfg.caustic_max_bounces = state->caustic_max_bounces;
  cfg.caustic_vote_strength = state->caustic_vote_strength;
  cfg.caustic_vote_cap = state->caustic_vote_cap;
  // Viewport cadence is wall-clock, not per sample batch (external observation 07
  // VP-01/VP-09; docs/design/23). The CLI and tests keep the 0 default.
  cfg.publish_interval_ms = preview ? 12 : 30;
  // The transient navigation camera rides to both backends; the document
  // Camera item is untouched. A locked view uses the document camera.
  if (state->viewport.free_view())
    cfg.camera_override = state->viewport.camera().override();
  cfg.label = preview ? std::move(reason) + " preview" : std::move(reason);
  cfg.token = state->display_token.fetch_add(1) + 1;
  state->nav_previewing = preview;
  // Before/after: the bypass copy is submitted to the supervisor, never
  // written back to the document, so the next start restores the real rig.
  if (state->lighting_bypass) {
    tetopath::Scene bypass = lighting_bypass_scene(state->scene);
    state->supervisor->start(bypass, cfg);
  } else {
    state->supervisor->start(state->scene, cfg);
  }
}
}  // namespace

int main(int argc, const char** argv) {
  (void)argc;
  (void)argv;
  static AppState state;
  state.scene = tetopath::make_material_scene();
  g_state = &state;
  @autoreleasepool {
    [NSApplication sharedApplication];
    AppDelegate* ad = [AppDelegate new];
    [NSApp setDelegate:ad];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp run];
  }
  return 0;
}
