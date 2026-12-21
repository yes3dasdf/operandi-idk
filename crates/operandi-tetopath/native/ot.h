/* Operandi's C interface to the tetopath renderer.
 *
 * This is the only surface Rust sees; tetopath's C++ (Metal, OpenSubdiv,
 * MaterialX) stays behind it, mirroring the operandi_cycles.h boundary.
 * Every function returns 0 on success and a negative code on failure;
 * ot_last_error explains the last failure. Strings returned here are owned
 * by the handle and valid until the next call on it. Arrays are borrowed
 * for the duration of the call or callback only.
 *
 * M0 spike scope: build a scene from JSON, render it, pull the linear
 * film, and tear down cleanly. Meshes arrive through the scene's own
 * file payloads (a temp OBJ for the spike); ot_set_mesh comes with M1.
 */
#ifndef OT_H
#define OT_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define OT_API __declspec(dllexport)
#else
#  define OT_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Version of this interface. Bump it whenever any shared struct, enum value
 * or function signature below changes, and bump OT_ABI_VERSION in src/lib.rs
 * to match. Before the first render the Rust side compares it, and every
 * struct's size, with the library it loaded, so a stale dylib is refused
 * instead of misread. */
/* v1 (M0 spike): scene from JSON, start/pause/resume/finish/cancel, linear
 * film snapshot, status and result callbacks.
 * v2 (M1 live state machine): camera-only restart, retained-scene update,
 * plan-retention keys, and the reuse flags in OtStatus.
 * v3 (M3 denoise): OtStatus.denoise names the filter that actually ran, or
 * the named fallback, so the host never has to guess.
 * v4 (M3 AOVs): OtCallbacks.on_aov delivers each data pass requested by
 * OtConfig.aov_mask, after on_result. The beauty film stays on_result.
 * v5 (PC4 fog): OtStatus.fog names the last depth-fog result ("off",
 * "identity (density 0)", "identity (depth guide unavailable)" or
 * "depth"), so a missing guide is never silent.
 * v6 (S1 light votes): OtStatus.light_votes summarises the finished
 * generation's light-vote statistics ("ai: N updates, M observations"
 * with a dropped count when the ring overflowed), empty for uniform
 * sampling or before the first finished generation.
 * v7 (renderer log): OtCallbacks.on_log receives the renderer's own
 * diagnostic lines (shader.load, publish.stats, archive and evaluator
 * warnings) as it emits them on its worker threads, so the host can show
 * them in its log view next to the status lines. The lines still go to
 * stderr as before; on_log is an addition, not a rerouting. */
#define OT_ABI_VERSION 7

/* Structs shared with Rust, for ot_struct_size. */
enum {
  OT_STRUCT_CONFIG = 0,
  OT_STRUCT_STATUS = 1,
  OT_STRUCT_CALLBACKS = 2,
  OT_STRUCT_AOV = 3,
};

/* Supervisor state (tetopath::SupervisorState). */
enum {
  OT_STATE_IDLE = 0,
  OT_STATE_RENDERING = 1,
  OT_STATE_PAUSED = 2,
  OT_STATE_DONE = 3,
  OT_STATE_FAILED = 4,
};

/* Render backend (tetopath::SupervisorBackend). 1 is the CPU oracle,
 * tetopath's test-and-CLI backend; 0 is the Metal product backend. */
enum {
  OT_BACKEND_METAL = 0,
  OT_BACKEND_CPU = 1,
};

typedef struct OtHandle OtHandle;

typedef struct OtConfig {
  int width;
  int height;
  int spp;
  int film_scale;
  unsigned aov_mask;         /* tetopath kAovBit* data passes; beauty implicit */
  int publish_interval_ms;   /* 0 = publish every batch */
  int min_display_samples;   /* 0 = no cadence floor */
  int backend;               /* OT_BACKEND_* */
  int start_paused;
  /* Retained-plan identity: a hash of the scene without its camera item.
   * Non-zero lets the backend reuse translated plans and GPU buffers across
   * generations; 0 means unknown (full rebuild). */
  unsigned long long plan_key;
  int retain_plan;           /* ask the backend to reuse a matching plan */
  int navigation;            /* transient view-camera restart, not a document
                              * camera edit; classification only */
  const char* label;         /* UI reason; may be null */
} OtConfig;

typedef struct OtStatus {
  int state;                 /* OT_STATE_* */
  unsigned generation;
  int pass, passes;
  const char* backend;       /* "", "metal" or "cpu" */
  const char* error;         /* non-empty when state == OT_STATE_FAILED */
  int scene_reused;          /* start_camera kept the previous scene clone */
  int plan_reused;           /* the backend reused its retained plan */
  const char* denoise;       /* last post-denoise status ("off", "metalfx",
                              * "oidn ...", "bilateral fallback: ..."); never
                              * null, empty only before the first publish */
  const char* fog;           /* last PC4 fog status ("off", "identity
                              * (density 0)", "identity (depth guide
                              * unavailable)", "depth"); never null, empty
                              * only before the first publish (v5) */
  const char* light_votes;   /* finished generation's S1 light-vote
                              * summary ("ai: N updates, M observations",
                              * plus ", D dropped" when the ring
                              * overflowed); never null, empty for uniform
                              * sampling (v6) */
} OtStatus;

/* One requested data pass. `data` is width*height*components floats,
 * row-major, borrowed for the callback only; free it with nothing (the
 * library owns it). `channel` is tetopath's AovChannel value (normal 1,
 * depth 2, material 3, albedo 4, noise 5, volumeDepth 6, density 7,
 * temperature 8, flame 9, motion 10). Beauty is the linear film on
 * on_result and has no OtAov. */
typedef struct OtAov {
  int channel;
  int width;
  int height;
  int components;   /* 1, 2 or 3 floats per pixel */
  const float* data;
} OtAov;

/* Callbacks run on tetopath's worker thread. They must be cheap and must
 * not call back into the handle; the Rust side copies into a channel.
 * `linear` is w*h*3 floats, borrowed for the callback only. */
typedef struct OtCallbacks {
  void* user;
  void (*on_status)(void* user, const OtStatus* status);
  void (*on_result)(void* user, const float* linear, int w, int h);
  /* Optional: called once per requested data pass, after on_result. */
  void (*on_aov)(void* user, const OtAov* aov);
  /* Optional (v7): one renderer diagnostic line, no trailing newline,
   * borrowed for the call only. Runs on tetopath worker threads like the
   * other callbacks; copy it if it must outlive the call. */
  void (*on_log)(void* user, const char* line);
} OtCallbacks;

OT_API int ot_abi_version(void);
/* Size of a shared struct, so a stale dylib is refused before any field is
 * read (the operandi_cycles.h pattern). Unknown ids return 0. */
OT_API int ot_struct_size(int id);

OT_API OtHandle* ot_create(const OtCallbacks* callbacks);
/* Replaces the scene. `base_dir` resolves the scene's file payloads; may be
 * null. Returns 0, or OT_ERR_SCENE when the JSON is invalid. */
OT_API int ot_set_scene_json(OtHandle* handle, const char* utf8, size_t len,
                             const char* base_dir);
/* Starts a full generation from the scene last set with ot_set_scene_json;
 * returns its generation id, or a negative code. */
OT_API int ot_start(OtHandle* handle, const OtConfig* config);
/* Replaces the scene the next ot_start_camera reuses with the one last set by
 * ot_set_scene_json. Call it for a document camera edit (the camera item
 * changed); a transient navigation restart leaves the retained scene alone. */
OT_API int ot_update_retained_scene(OtHandle* handle);
/* Camera-only restart: reuses the retained scene and plan, resets the
 * accumulator and renders from its camera item. Call
 * ot_update_retained_scene first when the document camera changed. Returns
 * the new generation, or 0 when no scene has been started. */
OT_API int ot_start_camera(OtHandle* handle, const OtConfig* config);
OT_API int ot_pause(OtHandle* handle);
OT_API int ot_resume(OtHandle* handle);
/* Stops sampling at the next batch boundary, keeping the film (kDone). */
OT_API int ot_finish(OtHandle* handle);
/* Cancels the generation; status returns to idle. */
OT_API int ot_cancel(OtHandle* handle);
/* Copies the current linear film (w*h*3 floats, row-major, malloc'd).
 * Returns 0 and fills out_rgb/w/h; OT_ERR_NO_FILM when there is none yet
 * or `generation` is no longer current. Free with ot_free_film. */
OT_API int ot_snapshot_film(OtHandle* handle, unsigned generation,
                            int timeout_ms, float** out_rgb, int* w, int* h);
OT_API void ot_free_film(OtHandle* handle, float* rgb);
OT_API const char* ot_last_error(OtHandle* handle);
OT_API void ot_destroy(OtHandle* handle);

/* Error codes. */
enum {
  OT_ERR_GENERIC = -1,
  OT_ERR_ARG = -2,
  OT_ERR_SCENE = -3,
  OT_ERR_NO_FILM = -4,
  OT_ERR_STATE = -5,
};

#ifdef __cplusplus
}
#endif

#endif /* OT_H */
