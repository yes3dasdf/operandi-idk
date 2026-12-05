//! The live preview state machine (M1).
//!
//! The Preview window sends one [`Packet`] whenever it has a picture to show.
//! This module decides what kind of restart that is:
//!
//! - nothing changed: do nothing and keep the running generation;
//! - only the camera item changed: a camera-only restart, which reuses the
//!   retained scene and plan (the live-orbit path);
//! - anything else (mesh, material, light, render settings, extent): a full
//!   generation from the new scene.
//!
//! The classification is made from the translated scene, not from which panel
//! was touched (plan of record §11.9). The body hash doubles as the
//! plan-retention key: a camera edit keeps it, so tetopath can reuse its
//! translated plan and GPU buffers; a scene edit changes it.

use crate::{Config, LiveSession, Status};
use serde_json::Value;
use std::path::PathBuf;

/// One preview update: the whole `.mrx` scene (camera item included), the
/// id of the item tetopath should look through, and the host settings.
#[derive(Clone, Debug)]
pub struct Packet {
    /// The scene, as `operandi-tetopath` builds it from `RenderMesh` +
    /// `Settings`.
    pub scene: String,
    /// Resolves the scene's file payloads (meshes, textures).
    pub base_dir: PathBuf,
    /// The item in `scene` that is the render camera.
    pub camera_id: u64,
    pub config: Config,
}

/// What a restart was for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Change {
    /// Only the camera item changed: the retained scene and plan are reused.
    Camera,
    /// Something the plan depends on changed: a full generation.
    Scene,
}

/// What [`Preview::apply`] did.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Outcome {
    pub change: Change,
    pub generation: u32,
}

/// The last packet applied, so the next one can be classified.
struct Applied {
    /// Hash of the scene without its camera item; also the plan key.
    body: u64,
    camera: u64,
    settings: u64,
    width: i32,
    height: i32,
    generation: u32,
}

/// One native session plus the last applied packet.
pub struct Preview {
    session: LiveSession,
    applied: Option<Applied>,
}

impl Preview {
    /// Opens the native session.
    pub fn open() -> Result<Self, String> {
        Ok(Self {
            session: LiveSession::new()?,
            applied: None,
        })
    }

    /// The session to poll for frames and status.
    pub fn session(&self) -> &LiveSession {
        &self.session
    }

    /// The generation the Preview is following, if one was started.
    pub fn generation(&self) -> Option<u32> {
        self.applied.as_ref().map(|a| a.generation)
    }

    /// True when `generation` is still the one shown. Frames and statuses
    /// from older generations must be dropped (plan of record §5.3).
    pub fn accepts(&self, generation: u32) -> bool {
        self.applied
            .as_ref()
            .is_some_and(|a| a.generation == generation)
    }

    /// Applies `packet`. Returns `None` when it matches what is already
    /// rendering, or the restart it made.
    pub fn apply(&mut self, packet: &Packet) -> Result<Option<Outcome>, String> {
        let (body, camera) = split_scene(&packet.scene, packet.camera_id)?;
        let settings = settings_hash(&packet.config);
        let (width, height) = (packet.config.width, packet.config.height);

        if let Some(applied) = &self.applied
            && applied.body == body
            && applied.camera == camera
            && applied.settings == settings
            && (applied.width, applied.height) == (width, height)
        {
            return Ok(None);
        }

        let change = match &self.applied {
            Some(applied)
                if applied.body == body
                    && applied.settings == settings
                    && (applied.width, applied.height) == (width, height) =>
            {
                Change::Camera
            }
            _ => Change::Scene,
        };

        // The pending scene is needed for a camera restart too: it carries
        // the new camera item into the retained scene.
        self.session
            .set_scene_json(&packet.scene, Some(&packet.base_dir))?;
        let mut config = packet.config.clone();
        config.plan_key = body;
        config.retain_plan = self.applied.is_some();
        config.navigation = false;
        let generation = match change {
            Change::Camera => {
                self.session.update_retained_scene()?;
                self.session.start_camera(&config)?
            }
            Change::Scene => self.session.start(&config)?,
        };
        self.applied = Some(Applied {
            body,
            camera,
            settings,
            width,
            height,
            generation,
        });
        Ok(Some(Outcome { change, generation }))
    }

    /// Pauses the current generation; its film stays.
    pub fn pause(&self) -> Result<(), String> {
        self.session.pause()
    }

    /// Resumes a paused generation.
    pub fn resume(&self) -> Result<(), String> {
        self.session.resume()
    }

    /// Stops sampling and keeps the accumulated film.
    pub fn finish(&self) -> Result<(), String> {
        self.session.finish()
    }

    /// Cancels the generation and discards it.
    pub fn cancel(&self) -> Result<(), String> {
        self.session.cancel()
    }

    /// The current linear film, if it can be copied without blocking.
    /// Call it each poll while a generation is rendering: a request is
    /// served at the next publish boundary, one frame later.
    pub fn try_snapshot(&self) -> Option<crate::Film> {
        let generation = self.generation()?;
        self.session.snapshot_film(generation, 0).ok()
    }

    /// Waits for a status of the current generation, up to `timeout` in
    /// total. A superseded generation's status does not reset the clock.
    pub fn wait_status(&self, timeout: std::time::Duration) -> Option<Status> {
        let deadline = std::time::Instant::now() + timeout;
        loop {
            let left = deadline.saturating_duration_since(std::time::Instant::now());
            match self.session.wait_message(left)? {
                crate::Message::Status(status) if self.accepts(status.generation) => {
                    return Some(status);
                }
                _ => {}
            }
        }
    }
}

/// Removes the camera item and hashes the rest (the plan key) and the camera
/// separately.
fn split_scene(scene: &str, camera_id: u64) -> Result<(u64, u64), String> {
    let mut value: Value =
        serde_json::from_str(scene).map_err(|e| format!("tetopath: scene JSON: {e}"))?;
    let items = value
        .get_mut("items")
        .and_then(Value::as_array_mut)
        .ok_or("tetopath: scene has no items")?;
    let index = items
        .iter()
        .position(|item| item.get("id").and_then(Value::as_u64) == Some(camera_id))
        .ok_or_else(|| format!("tetopath: scene has no item {camera_id} to use as its camera"))?;
    let camera = items.remove(index);
    if camera.get("type").and_then(Value::as_str) != Some("Camera") {
        return Err(format!("tetopath: item {camera_id} is not a Camera"));
    }
    let body = serde_json::to_string(&value).map_err(|e| format!("tetopath: scene JSON: {e}"))?;
    // `serde_json` without `preserve_order` sorts object keys, so the text
    // is stable for the same document.
    Ok((fnv1a(body.as_bytes()), fnv1a(camera.to_string().as_bytes())))
}

/// Host settings that change the film or the transport. `label` and
/// `start_paused` are presentation only; `plan_key`, `retain_plan` and
/// `navigation` are this module's own fields.
fn settings_hash(config: &Config) -> u64 {
    let mut bytes = Vec::with_capacity(48);
    for value in [
        config.width,
        config.height,
        config.spp,
        config.film_scale,
        config.publish_interval_ms,
        config.min_display_samples,
    ] {
        bytes.extend_from_slice(&value.to_le_bytes());
    }
    bytes.extend_from_slice(&config.aov_mask.to_le_bytes());
    bytes.push(match config.backend {
        crate::Backend::Metal => 0,
        crate::Backend::Cpu => 1,
    });
    fnv1a(&bytes)
}

/// FNV-1a: stable across runs and platforms (unlike `DefaultHasher`'s seed).
fn fnv1a(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf2_9ce4_8422_2325_u64;
    for byte in bytes {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x100_0000_01b3);
    }
    // 0 means "unknown" to tetopath, so never hand it that key.
    hash.max(1)
}

#[cfg(all(test, feature = "tetopath"))]
mod tests {
    use super::*;
    use crate::tests::{CUBE_SCENE, cube_scene_dir, use_installed_resources};
    use crate::{Backend, Message, State};
    use std::time::{Duration, Instant};

    fn config(width: i32, height: i32, spp: i32) -> Config {
        Config {
            width,
            height,
            spp,
            backend: Backend::Cpu,
            ..Config::default()
        }
    }

    fn packet(dir: &std::path::Path, scene: &str, config: Config) -> Packet {
        Packet {
            scene: scene.to_string(),
            base_dir: dir.to_path_buf(),
            camera_id: 1,
            config,
        }
    }

    /// Waits for `generation` to finish and returns its status.
    fn wait_done(preview: &Preview, generation: u32) -> Status {
        let deadline = Instant::now() + Duration::from_secs(60);
        while Instant::now() < deadline {
            let Some(message) = preview.session().wait_message(Duration::from_secs(5)) else {
                continue;
            };
            let Message::Status(status) = message else {
                continue;
            };
            if status.generation != generation {
                continue;
            }
            match status.state {
                State::Done => return status,
                State::Failed => panic!("tetopath failed: {}", status.error),
                _ => {}
            }
        }
        panic!("generation {generation} did not finish");
    }

    #[test]
    fn unchanged_packet_does_nothing() {
        use_installed_resources();
        let dir = cube_scene_dir("live-same");
        let mut preview = Preview::open().expect("open a session");
        let packet = packet(&dir, CUBE_SCENE, config(16, 16, 1));
        let first = preview.apply(&packet).expect("first apply").expect("start");
        assert_eq!(first.change, Change::Scene);
        assert_eq!(preview.apply(&packet).expect("second apply"), None);
        assert_eq!(preview.generation(), Some(first.generation));
        wait_done(&preview, first.generation);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn camera_edit_reuses_the_scene() {
        use_installed_resources();
        let dir = cube_scene_dir("live-camera");
        let mut preview = Preview::open().expect("open a session");
        let mut scene: Value = serde_json::from_str(CUBE_SCENE).expect("parse fixture");
        let first = preview
            .apply(&packet(&dir, &scene.to_string(), config(16, 16, 2)))
            .expect("apply")
            .expect("start");
        let status = wait_done(&preview, first.generation);
        assert!(!status.scene_reused, "the first start clones the scene");

        // Move the camera item only: everything else stays byte for byte.
        scene["items"][0]["channels"]["position"]["v"] = serde_json::json!([0.3, 1.4, 3.4]);
        let second = preview
            .apply(&packet(&dir, &scene.to_string(), config(16, 16, 2)))
            .expect("apply")
            .expect("camera restart");
        assert_eq!(second.change, Change::Camera);
        assert_ne!(second.generation, first.generation);
        assert!(!preview.accepts(first.generation));
        assert!(preview.accepts(second.generation));
        let status = wait_done(&preview, second.generation);
        assert!(status.scene_reused, "a camera edit reuses the scene clone");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn mesh_edit_starts_a_full_generation() {
        use_installed_resources();
        let dir = cube_scene_dir("live-mesh");
        let mut preview = Preview::open().expect("open a session");
        let mut scene: Value = serde_json::from_str(CUBE_SCENE).expect("parse fixture");
        let first = preview
            .apply(&packet(&dir, &scene.to_string(), config(16, 16, 2)))
            .expect("apply")
            .expect("start");
        wait_done(&preview, first.generation);

        scene["items"][2]["channels"]["rotation"]["v"] = serde_json::json!([0.0, 0.4, 0.0]);
        let second = preview
            .apply(&packet(&dir, &scene.to_string(), config(16, 16, 2)))
            .expect("apply")
            .expect("full restart");
        assert_eq!(second.change, Change::Scene);
        let status = wait_done(&preview, second.generation);
        assert!(!status.scene_reused, "a mesh edit clones the new scene");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn extent_and_settings_changes_start_over() {
        use_installed_resources();
        let dir = cube_scene_dir("live-extent");
        let mut preview = Preview::open().expect("open a session");
        let first = preview
            .apply(&packet(&dir, CUBE_SCENE, config(16, 16, 2)))
            .expect("apply")
            .expect("start");
        wait_done(&preview, first.generation);

        let second = preview
            .apply(&packet(&dir, CUBE_SCENE, config(32, 16, 2)))
            .expect("apply")
            .expect("resolution restart");
        assert_eq!(second.change, Change::Scene);
        wait_done(&preview, second.generation);

        let third = preview
            .apply(&packet(&dir, CUBE_SCENE, config(32, 16, 3)))
            .expect("apply")
            .expect("sample restart");
        assert_eq!(third.change, Change::Scene);

        wait_done(&preview, third.generation);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_progressive_frame_can_be_pulled() {
        use_installed_resources();
        let dir = cube_scene_dir("live-progress");
        let mut preview = Preview::open().expect("open a session");
        let first = preview
            .apply(&packet(&dir, CUBE_SCENE, config(32, 32, 64)))
            .expect("apply")
            .expect("start");
        // Ask on every poll, as the Preview does: each request is served at
        // the next publish boundary, so a frame arrives before the end.
        let deadline = Instant::now() + Duration::from_secs(60);
        let mut frame = None;
        while Instant::now() < deadline && frame.is_none() {
            frame = preview.try_snapshot();
            if frame.is_none() {
                std::thread::sleep(Duration::from_millis(10));
            }
        }
        let frame = frame.expect("a film arrives while rendering");
        assert_eq!(frame.rgb.len(), 32 * 32 * 3);
        wait_done(&preview, first.generation);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
