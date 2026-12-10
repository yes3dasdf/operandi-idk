//! The Live Render strip (`PanelKind::LiveRender`): a thin, always-visible
//! row of the Preview's own controls, so a render-first workspace does not
//! have to open the Preview window to start, hold or save the live picture.
//!
//! Every control reads and writes the one `PreviewState` in `preview_ui.rs`;
//! the strip keeps no copy of samples, status, exposure or quality (the
//! kit's lesson, and the plan's "two sources of truth" risk). It never
//! rebuilds the scene by itself: Live opens the Preview, Sync Now runs the
//! shared restart path, and the rest call the same methods the Preview's
//! header and toolbar use.
use crate::preview::Quality;
use crate::unavailable::Gate;
use crate::*;

/// How long a strip confirmation stays up before the render status returns.
/// Long enough to read a path, short enough not to hide a running render.
const STRIP_NOTE_SECONDS: std::time::Duration = std::time::Duration::from_secs(5);

impl Operandi {
    /// Draws the strip into `rect` (the panel body under its tab).
    pub(crate) fn live_strip(&mut self, ui: &mut Ui, rect: Rect) {
        let area = rect.shrink2(vec2(8., 2.));
        let mut child = ui.new_child(
            egui::UiBuilder::new()
                .max_rect(area)
                .layout(egui::Layout::left_to_right(egui::Align::Center)),
        );
        child.set_clip_rect(area);
        // Wraps at narrow widths rather than clipping a control away
        // (Phase 2 acceptance).
        child.horizontal_wrapped(|ui| {
            ui.spacing_mut().item_spacing.x = 6.;
            self.live_dot(ui);
            self.live_button(ui);
            self.sync_button(ui);
            self.pause_button(ui);
            self.snapshot_button(ui);
            ui.add_space(4.);
            // The Preview's own exposure control: one display value, no
            // second copy.
            self.exposure_control(ui);
            self.quality_control(ui);
            self.live_status(ui);
        });
    }

    /// The renderer activity dot: lit while tetopath is refining.
    fn live_dot(&self, ui: &mut Ui) {
        let (dot, _) = ui.allocate_exact_size(vec2(10., 18.), Sense::hover());
        let lit = self.preview.open && self.preview.status() == preview::Status::Rendering;
        ui.painter().circle_filled(
            dot.center(),
            4.,
            if lit {
                crate::theme::orange()
            } else {
                Color32::from_gray(70)
            },
        );
    }

    /// Live opens (and starts) the Preview; Stop closes it. The Preview
    /// keeps the samples when it is only hidden, as its window does.
    fn live_button(&mut self, ui: &mut Ui) {
        let open = self.preview.open;
        let label = if open { "Stop" } else { "Live" };
        let tip = if open {
            "Close the Preview and let go of the picture"
        } else {
            "Open the Preview and start the live render"
        };
        if ui.button(label).on_hover_text(tip).clicked() {
            self.preview_live_toggle();
        }
    }

    /// Sync Now: rebuild the live scene from the current scene. With Auto
    /// off, scene edits wait for this (Options > Automatic Updates).
    fn sync_button(&mut self, ui: &mut Ui) {
        let auto = self.preview.options.automatic_updates;
        let tip = if auto {
            "Rebuild the live render now (Auto is on, so scene edits already do)"
        } else {
            "Rebuild the live render from the current scene (Auto is off)"
        };
        if ui.button("Sync").on_hover_text(tip).clicked() {
            self.preview_sync_now();
        }
        let response = ui
            .checkbox(&mut self.preview.options.automatic_updates, "Auto")
            .on_hover_text("Rebuild the live render when the scene changes");
        if response.changed() && self.preview.options.automatic_updates && self.preview.open {
            self.restart_preview();
        }
    }

    /// Pause/Resume (or Render again) through the Preview's own status click.
    fn pause_button(&mut self, ui: &mut Ui) {
        let open = self.preview.open;
        let (label, tip) = match self.preview.status() {
            preview::Status::Rendering => ("Pause", "Hold the render; samples are kept"),
            preview::Status::Paused => ("Resume", "Carry on from the samples rendered"),
            preview::Status::Finished => ("Render again", "Render again from the start"),
        };
        let response = ui.gated(
            crate::unavailable::unless(open, "Open the Preview first (Live)"),
            Button::new(label),
        );
        if response.on_hover_text(tip).clicked() {
            self.preview_status_click();
        }
    }

    /// Snapshot: one click, one numbered file in the Renders folder through
    /// the Preview's existing save path, with the current effect, LUT and
    /// exposure applied.
    fn snapshot_button(&mut self, ui: &mut Ui) {
        let ready = self.preview.has_picture();
        let response = ui.gated(
            crate::unavailable::unless(ready, "The Preview has no picture yet"),
            Button::new("Snapshot"),
        );
        if response
            .on_hover_text("Save the current Preview picture to the Renders folder")
            .clicked()
        {
            // One registered command, the same one scripts and the menu use.
            self.execute("preview snapshot");
        }
    }

    /// The Preview's Quality presets. A hand-tuned samples/threshold pair
    /// shows as Custom; picking a preset sets both rows and restarts.
    fn quality_control(&mut self, ui: &mut Ui) {
        let current = Quality::of_saved(&self.preview.saved);
        let text = current.map_or("Quality: Custom", |q| q.label());
        egui::ComboBox::from_id_salt("live-quality")
            .selected_text(match current {
                Some(_) => format!("Quality: {text}"),
                None => text.to_string(),
            })
            .width(120.)
            .show_ui(ui, |ui| {
                for quality in Quality::ALL {
                    if ui
                        .selectable_label(current == Some(quality), quality.label())
                        .clicked()
                    {
                        self.preview_set_quality(quality);
                    }
                }
            })
            .response
            .on_hover_text(
                "The Preview's own sampling stop; a final render keeps the Render item's values",
            );
    }

    /// The strip's status text: what the render is doing, or the named
    /// reason it cannot start. It is the Preview's status, not a second one.
    /// A fresh confirmation ("synced", "Snapshot saved …") shows for a few
    /// seconds and then gives way to the render's own status again.
    fn live_status(&self, ui: &mut Ui) {
        let note = self
            .preview
            .strip_note
            .as_ref()
            .filter(|(text, at)| at.elapsed() < STRIP_NOTE_SECONDS && !text.is_empty());
        let text = if let Some((text, _)) = note {
            text.clone()
        } else if !self.preview.open {
            "Live render is off".to_string()
        } else if let Some(error) = &self.preview.error {
            error.clone()
        } else {
            let (done, total) = self.preview.samples();
            preview::status_text(self.preview.status(), done, total)
        };
        ui.label(RichText::new(text).weak().size(11.));
    }

    /// Live/Stop: open and start the Preview, or close it.
    pub(crate) fn preview_live_toggle(&mut self) {
        if self.preview.open {
            self.close_preview();
        } else {
            self.open_preview();
            // Live means live: start even when the preference opens the
            // Preview paused.
            self.preview.autostart = true;
        }
    }

    /// Sync Now: rebuild the live scene from the current scene, keeping
    /// camera, exposure, LUT and quality.
    pub(crate) fn preview_sync_now(&mut self) {
        if !self.preview.open {
            self.open_preview();
        }
        self.restart_preview();
        self.status = "Preview synced from the scene".into();
        self.preview.strip_note = Some((
            "Preview synced from the scene".into(),
            std::time::Instant::now(),
        ));
    }

    /// Snapshot: write the current picture to the next numbered file in the
    /// Renders folder, through the Preview's normal save path, and add that
    /// file to the Render window's history. It changes no scene data and
    /// never restarts the render (Phase 4).
    pub(crate) fn preview_snapshot(&mut self) {
        if !self.preview.has_picture() {
            self.status = "The Preview has no picture to save yet".into();
            return;
        }
        let extension = self.file_io_preferences.image_format.extension();
        match crate::render_ui::numbered_path(None, "Preview", extension) {
            Ok(path) => {
                self.preview_save_to(path.clone());
                if path.is_file() {
                    // The Render window's history keeps a loaded copy of the
                    // saved picture; a failed history write leaves the file.
                    self.viewer_load(&path);
                    self.status = format!("Snapshot saved {}", path.display());
                    self.preview.strip_note = Some((
                        format!("Snapshot saved {}", path.display()),
                        std::time::Instant::now(),
                    ));
                } else {
                    self.preview.strip_note = Some((
                        format!("Snapshot failed: {}", self.status),
                        std::time::Instant::now(),
                    ));
                }
            }
            Err(error) => {
                self.preview.strip_note = Some((
                    format!("Snapshot failed: {error}"),
                    std::time::Instant::now(),
                ));
                self.status = error;
            }
        }
    }

    /// Apply a Quality preset to the Preview settings and restart a running
    /// preview from scratch at the new stop.
    pub(crate) fn preview_set_quality(&mut self, quality: Quality) {
        quality.apply(&mut self.preview.saved);
        self.preview.mark_saved();
        if self.preview.open {
            self.restart_preview();
        }
    }
}
