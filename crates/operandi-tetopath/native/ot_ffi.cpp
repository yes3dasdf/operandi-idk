// Operandi's tetopath C-ABI shim: ot.h over tetopath::RenderSupervisor.
//
// Everything here is plain C++ except the tetopath includes; no tetopath
// type crosses the boundary. Callbacks trampoline straight through: the
// SupervisorStatus's strings stay alive for the duration of the callback
// (tetopath passes it by value), which is exactly the ot.h contract.

#include "ot.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "tetopath/log.h"
#include "tetopath/supervisor.h"

namespace {

// The real object behind the opaque OtHandle.
struct OtSession {
  OtCallbacks cb{};
  tetopath::Scene scene;
  std::string base_dir;  // payload paths resolve relative to this
  bool have_scene = false;
  // The last denoise line and sample pass forwarded from a publish, so the
  // per-publish frame callback only sends a status when one of them changes
  // (the Rust side already dedupes, but this keeps the channel from filling
  // at the publish rate). Pass counts are what the Render window's progress
  // bar and "sample N of M" read.
  std::string last_denoise;
  bool have_denoise = false;
  std::string last_fog;
  bool have_fog = false;
  std::string last_light_votes;
  bool have_light_votes = false;
  // Buffer behind OtStatus.light_votes (the formatted summary cannot
  // point into the by-value status like the other fields).
  std::string light_votes_text;
  int last_pass = 0;
  int last_passes = 0;
  bool have_pass = false;
  std::unique_ptr<tetopath::RenderSupervisor> supervisor;
  // Worker and control threads both write/read the error string.
  std::mutex error_mu;
  std::string last_error;

  void set_error(const std::string& text) {
    std::lock_guard<std::mutex> lock(error_mu);
    last_error = text;
  }
};

OtSession* as_session(OtHandle* handle) {
  // OtHandle is an opaque tag; the session object is created as one.
  return reinterpret_cast<OtSession*>(handle);
}

// The renderer log sink is process-global (device.mm's pipeline singleton
// has no session), so one session at a time owns it: the latest ot_create
// that asked for on_log wins, and ot_destroy clears the sink only when the
// dying session owns it. The sink itself runs on the emitting thread and
// only forwards the line (the Rust side copies it into its log buffer).
std::mutex g_log_mu;
OtSession* g_log_owner = nullptr;

void install_log_sink(OtSession* session) {
  std::lock_guard<std::mutex> lock(g_log_mu);
  g_log_owner = session;
  tetopath::set_log_sink([session](const std::string& line) {
    if (session->cb.on_log) {
      session->cb.on_log(session->cb.user, line.c_str());
    }
  });
}

void uninstall_log_sink(OtSession* session) {
  std::lock_guard<std::mutex> lock(g_log_mu);
  if (g_log_owner == session) {
    tetopath::set_log_sink(nullptr);
    g_log_owner = nullptr;
  }
}

int map_state(tetopath::SupervisorState state) {
  switch (state) {
    case tetopath::SupervisorState::kIdle: return OT_STATE_IDLE;
    case tetopath::SupervisorState::kRendering: return OT_STATE_RENDERING;
    case tetopath::SupervisorState::kPaused: return OT_STATE_PAUSED;
    case tetopath::SupervisorState::kDone: return OT_STATE_DONE;
    case tetopath::SupervisorState::kFailed: return OT_STATE_FAILED;
  }
  return OT_STATE_IDLE;
}

OtStatus map_status(OtSession* session,
                    const tetopath::SupervisorStatus& status) {
  OtStatus out{};
  out.state = map_state(status.state);
  out.generation = status.generation;
  out.pass = status.pass;
  out.passes = status.passes;
  out.backend = status.backend.c_str();
  out.error = status.error.c_str();
  out.scene_reused = status.scene_reused ? 1 : 0;
  out.plan_reused = status.plan_reused ? 1 : 0;
  out.denoise = status.denoise.c_str();
  out.fog = status.fog.c_str();
  // S1 light votes (v6): stats are filled on kDone; uniform sampling
  // (or a generation too small for votes) stays empty so the host
  // shows nothing. Formatted into the session buffer because the
  // other fields point into the by-value status.
  const tetopath::RenderStats& stats = status.stats;
  if (stats.light_sampling == "ai" && stats.light_vote_updates > 0) {
    session->light_votes_text =
        "ai: " + std::to_string(stats.light_vote_updates) +
        " updates, " + std::to_string(stats.light_vote_observations) +
        " observations";
    if (stats.light_vote_dropped > 0) {
      session->light_votes_text +=
          ", " + std::to_string(stats.light_vote_dropped) + " dropped";
    }
  } else {
    session->light_votes_text.clear();
  }
  out.light_votes = session->light_votes_text.c_str();
  return out;
}

tetopath::SupervisorConfig map_config(const OtConfig& config,
                                      const std::string& base_dir) {
  tetopath::SupervisorConfig out;
  out.spp = config.spp;
  out.resolution = std::to_string(config.width) + "x" +
                   std::to_string(config.height);
  out.film_scale = config.film_scale;
  out.base_dir = base_dir;
  out.aov_mask = config.aov_mask;
  out.publish_interval_ms = config.publish_interval_ms;
  out.min_display_samples = config.min_display_samples;
  // The Preview tone-maps the film itself (EV/ACES/LUT), so ask for the post
  // stack's linear output: the Denoise layer then reaches the picture instead
  // of only the engine's display bytes. AOVs and the display encode are
  // unaffected.
  out.post_linear_film = true;
  out.backend = config.backend == OT_BACKEND_CPU
                    ? tetopath::SupervisorBackend::kCpu
                    : tetopath::SupervisorBackend::kMetal;
  out.start_paused = config.start_paused != 0;
  out.plan_key = config.plan_key;
  out.retain_plan = config.retain_plan != 0;
  out.navigation = config.navigation != 0;
  out.label = config.label ? config.label : "";
  return out;
}

}  // namespace

extern "C" {

OT_API int ot_abi_version(void) { return OT_ABI_VERSION; }

OT_API int ot_struct_size(int id) {
  switch (id) {
    case OT_STRUCT_CONFIG: return static_cast<int>(sizeof(OtConfig));
    case OT_STRUCT_STATUS: return static_cast<int>(sizeof(OtStatus));
    case OT_STRUCT_CALLBACKS: return static_cast<int>(sizeof(OtCallbacks));
    case OT_STRUCT_AOV: return static_cast<int>(sizeof(OtAov));
    default: return 0;
  }
}

OT_API OtHandle* ot_create(const OtCallbacks* callbacks) {
  if (!callbacks || !callbacks->on_status) return nullptr;
  try {
    auto* session = new OtSession();
    session->cb = *callbacks;
    session->supervisor = std::make_unique<tetopath::RenderSupervisor>(
        // FrameFn: the display bytes are ignored for now (the linear film
        // arrives through on_result / ot_snapshot_film), but the publish
        // status carries the live denoise line, so forward it. Status
        // callbacks are cheap by contract (the Rust side copies into a
        // channel), so an extra one per publish is safe.
        [session](const unsigned char*, int, int,
                  tetopath::SupervisorStatus status) {
          const bool denoise_changed =
              !session->have_denoise ||
              session->last_denoise != status.denoise;
          const bool fog_changed =
              !session->have_fog || session->last_fog != status.fog;
          const bool pass_changed =
              !session->have_pass || session->last_pass != status.pass ||
              session->last_passes != status.passes;
          const OtStatus mapped = map_status(session, status);
          const bool light_changed =
              !session->have_light_votes ||
              session->last_light_votes != session->light_votes_text;
          if (denoise_changed || fog_changed || light_changed || pass_changed) {
            session->have_denoise = true;
            session->last_denoise = status.denoise;
            session->have_fog = true;
            session->last_fog = status.fog;
            session->have_light_votes = true;
            session->last_light_votes = session->light_votes_text;
            session->have_pass = true;
            session->last_pass = status.pass;
            session->last_passes = status.passes;
            session->cb.on_status(session->cb.user, &mapped);
          }
        },
        [session](tetopath::SupervisorStatus status) {
          const OtStatus mapped = map_status(session, status);
          session->cb.on_status(session->cb.user, &mapped);
        },
        [session](const tetopath::RenderResult& result) {
          if (session->cb.on_result && result.linear) {
            session->cb.on_result(session->cb.user, result.linear,
                                  result.width, result.height);
          }
          // v4: each requested data pass, after the beauty film. The
          // AovBuffers vectors are borrowed for this callback only, like
          // the film. `wants` gates on the requested mask; an empty plane
          // means the backend wrote nothing for it.
          const tetopath::AovBuffers* aovs = result.aovs;
          if (!aovs || !session->cb.on_aov) return;
          struct Plane {
            int channel;
            const std::vector<float>* data;
            int components;
          };
          const Plane planes[] = {
              {tetopath::kAovNormal, &aovs->normal, 3},
              {tetopath::kAovDepth, &aovs->depth, 1},
              {tetopath::kAovMaterial, &aovs->material, 1},
              {tetopath::kAovAlbedo, &aovs->albedo, 3},
              {tetopath::kAovNoise, &aovs->noise, 1},
              {tetopath::kAovVolumeDepth, &aovs->volume_depth, 1},
              {tetopath::kAovDensity, &aovs->density, 1},
              {tetopath::kAovTemperature, &aovs->temperature, 1},
              {tetopath::kAovFlame, &aovs->flame, 1},
              {tetopath::kAovMotion, &aovs->motion, 2},
          };
          for (const Plane& plane : planes) {
            if (!aovs->wants(plane.channel) || plane.data->empty()) continue;
            OtAov out{};
            out.channel = plane.channel;
            out.width = aovs->width;
            out.height = aovs->height;
            out.components = plane.components;
            out.data = plane.data->data();
            session->cb.on_aov(session->cb.user, &out);
          }
        });
    // Last step: if anything above threw, the catch returns nullptr with
    // no sink installed pointing at the half-built session.
    if (callbacks->on_log) install_log_sink(session);
    return reinterpret_cast<OtHandle*>(session);
  } catch (...) {
    return nullptr;
  }
}

OT_API int ot_set_scene_json(OtHandle* handle, const char* utf8, size_t len,
                             const char* base_dir) {
  auto* session = as_session(handle);
  if (!session || !utf8) return OT_ERR_ARG;
  try {
    tetopath::Scene scene;
    std::string error;
    if (!scene.parse_from_text(std::string(utf8, len), &error)) {
      session->set_error(error.empty() ? "scene parse failed" : error);
      return OT_ERR_SCENE;
    }
    session->base_dir = base_dir ? base_dir : "";
    // tetopath resolves payloads by concatenating base_dir + path, so the
    // folder needs its trailing slash (its live server adds one too).
    if (!session->base_dir.empty() && session->base_dir.back() != '/') {
      session->base_dir += '/';
    }
    session->scene = std::move(scene);
    session->have_scene = true;
    return 0;
  } catch (const std::exception& e) {
    session->set_error(e.what());
  } catch (...) {
    session->set_error("ot_set_scene_json failed");
  }
  return OT_ERR_GENERIC;
}

OT_API int ot_start(OtHandle* handle, const OtConfig* config) {
  auto* session = as_session(handle);
  if (!session || !config) return OT_ERR_ARG;
  if (!session->have_scene || !session->supervisor) {
    session->set_error("no scene set");
    return OT_ERR_STATE;
  }
  try {
    const unsigned generation =
        session->supervisor->start(session->scene,
                                   map_config(*config, session->base_dir));
    if (generation == 0) {
      session->set_error("start failed (scene clone?)");
      return OT_ERR_GENERIC;
    }
    return static_cast<int>(generation);
  } catch (const std::exception& e) {
    session->set_error(e.what());
  } catch (...) {
    session->set_error("ot_start failed");
  }
  return OT_ERR_GENERIC;
}

OT_API int ot_update_retained_scene(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session || !session->supervisor) return OT_ERR_ARG;
  if (!session->have_scene) {
    session->set_error("no scene set");
    return OT_ERR_STATE;
  }
  try {
    session->supervisor->update_retained_scene(session->scene);
    return 0;
  } catch (const std::exception& e) {
    session->set_error(e.what());
  } catch (...) {
    session->set_error("ot_update_retained_scene failed");
  }
  return OT_ERR_GENERIC;
}

OT_API int ot_start_camera(OtHandle* handle, const OtConfig* config) {
  auto* session = as_session(handle);
  if (!session || !config) return OT_ERR_ARG;
  if (!session->supervisor) {
    session->set_error("no scene set");
    return OT_ERR_STATE;
  }
  try {
    const unsigned generation = session->supervisor->start_camera(
        map_config(*config, session->base_dir));
    if (generation == 0) {
      session->set_error("no scene has been started");
      return OT_ERR_STATE;
    }
    return static_cast<int>(generation);
  } catch (const std::exception& e) {
    session->set_error(e.what());
  } catch (...) {
    session->set_error("ot_start_camera failed");
  }
  return OT_ERR_GENERIC;
}

OT_API int ot_pause(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session || !session->supervisor) return OT_ERR_ARG;
  session->supervisor->pause();
  return 0;
}

OT_API int ot_resume(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session || !session->supervisor) return OT_ERR_ARG;
  session->supervisor->resume();
  return 0;
}

OT_API int ot_finish(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session || !session->supervisor) return OT_ERR_ARG;
  session->supervisor->request_stop();
  return 0;
}

OT_API int ot_cancel(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session || !session->supervisor) return OT_ERR_ARG;
  session->supervisor->stop();
  return 0;
}

OT_API int ot_snapshot_film(OtHandle* handle, unsigned generation,
                            int timeout_ms, float** out_rgb, int* w, int* h) {
  auto* session = as_session(handle);
  if (!session || !session->supervisor || !out_rgb || !w || !h)
    return OT_ERR_ARG;
  try {
    std::vector<float> film;
    std::string error;
    if (!session->supervisor->snapshot_film(generation, timeout_ms, &film, w,
                                            h, &error)) {
      session->set_error(error.empty() ? "no film" : error);
      return OT_ERR_NO_FILM;
    }
    auto* copy = static_cast<float*>(malloc(film.size() * sizeof(float)));
    if (!copy) {
      session->set_error("out of memory");
      return OT_ERR_GENERIC;
    }
    std::memcpy(copy, film.data(), film.size() * sizeof(float));
    *out_rgb = copy;
    return 0;
  } catch (const std::exception& e) {
    session->set_error(e.what());
  } catch (...) {
    session->set_error("ot_snapshot_film failed");
  }
  return OT_ERR_GENERIC;
}

OT_API void ot_free_film(OtHandle*, float* rgb) { free(rgb); }

OT_API const char* ot_last_error(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session) return "";
  std::lock_guard<std::mutex> lock(session->error_mu);
  return session->last_error.c_str();
}

OT_API void ot_destroy(OtHandle* handle) {
  auto* session = as_session(handle);
  if (!session) return;
  if (session->supervisor) session->supervisor->stop();
  uninstall_log_sink(session);
  delete session;
}

}  // extern "C"
