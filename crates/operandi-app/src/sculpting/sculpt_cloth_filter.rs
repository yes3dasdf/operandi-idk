// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth Filter (CB-6); see the core
// `operandi_core::sculpt_cloth::filter` for the licence notice and source
// commit.

//! The Cloth Filter tool's app state, Tool Properties form and pointer
//! gesture (CB-6). The filter's simulation core lives in `operandi-core`;
//! this file only translates pointer drags into strengths and shares the
//! ordinary `SculptStroke` undo path.

use crate::form::Unit;
use crate::tool_form::{self, Field, ToolFields};
use crate::*;
use egui::{Pos2, Rect};
use operandi_core::sculpt::{Stroke as SculptStroke, StrokeSetup};
use operandi_core::sculpt_cloth::{
    ClothFilterAxis, ClothFilterKind, ClothFilterOrientation, ClothFilterSettings,
    collider::ClothColliders,
    filter::{ClothFilter, ClothFilterView, drag_strength},
};

/// The tool's label in the status line and undo history.
pub(crate) const FILTER_LABEL: &str = "Cloth Filter";
pub(crate) const FILTER_STROKE_LABEL: &str = "Cloth Filter Stroke";

/// One held Cloth Filter drag: the ordinary stroke snapshot plus one
/// full-mesh filter simulation per active target.
pub(crate) struct LiveClothFilter {
    stroke: SculptStroke,
    filters: Vec<ClothFilter>,
    /// Horizontal press coordinate, in screen points (Blender's drag
    /// strength is `-(current_x - press_x) * 0.001`).
    press_x: f64,
    /// Strength applied at the last pointer move.
    strength: f64,
}

impl LiveClothFilter {
    #[cfg(test)]
    pub(crate) fn strength(&self) -> f64 {
        self.strength
    }

    /// Puts the scene back as it was at the press (cancel).
    pub(crate) fn restore(&self, scene: &mut operandi_core::Scene) {
        self.stroke.restore(scene);
    }
}

/// The Cloth Filter's Tool Properties (UIC-125).
pub(crate) struct ClothFilterFields;

impl ToolFields for ClothFilterFields {
    type P = ClothFilterSettings;

    fn params(app: &Operandi) -> Option<Self::P> {
        app.sculpt.filter_on.then_some(app.sculpt.filter_settings)
    }

    fn form(_app: &Operandi, p: &ClothFilterSettings) -> tool_form::ToolForm<Self::P> {
        let mut f = tool_form::ToolForm::new();
        let kinds: Vec<(ClothFilterKind, &str)> = vec![
            (ClothFilterKind::Gravity, "Gravity"),
            (ClothFilterKind::Inflate, "Inflate"),
            (ClothFilterKind::Expand, "Expand"),
            (ClothFilterKind::Pinch, "Pinch"),
            (ClothFilterKind::Scale, "Scale"),
        ];
        let orientations: Vec<(ClothFilterOrientation, &str)> = vec![
            (ClothFilterOrientation::Local, "Local"),
            (ClothFilterOrientation::World, "World"),
            (ClothFilterOrientation::View, "View"),
        ];
        let scale_only = p.kind == ClothFilterKind::Scale;
        f.section(
            FILTER_LABEL,
            false,
            items(vec![
                tool_form::choice(
                    "sculpt_cloth_filter_type",
                    "Type",
                    &kinds,
                    |p: &ClothFilterSettings| p.kind,
                    |p, k| p.kind = k,
                )
                .tip("How the filter moves the mesh during the horizontal drag"),
                filter_scalar(
                    "sculpt_cloth_filter_mass",
                    "Mass",
                    Unit::Scalar,
                    operandi_core::sculpt_cloth::CLOTH_FILTER_MASS_RANGE,
                    |p| p.mass,
                    |p, v| p.mass = v,
                )
                .tip("Mass of the simulated points; forces are divided by it"),
                filter_percent(
                    "sculpt_cloth_filter_damping",
                    "Damping",
                    |p| p.damping,
                    |p, v| p.damping = v,
                )
                .tip("How much carried motion is damped between steps"),
                tool_form::choice(
                    "sculpt_cloth_filter_orientation",
                    "Orientation",
                    &orientations,
                    |p: &ClothFilterSettings| p.orientation,
                    |p, o| p.orientation = o,
                )
                .tip("Coordinate space for Gravity and Force Axis"),
                tool_form::check(
                    "sculpt_cloth_filter_axis_x",
                    "Force Axis X",
                    |p: &ClothFilterSettings| p.axis.contains(ClothFilterAxis::X),
                    |p, on| p.axis = set_axis(p.axis, ClothFilterAxis::X, on),
                )
                .enabled_if(scale_only, "Force Axis masks Scale only")
                .tip("Allow scaling along the orientation's X axis"),
                tool_form::check(
                    "sculpt_cloth_filter_axis_y",
                    "Force Axis Y",
                    |p: &ClothFilterSettings| p.axis.contains(ClothFilterAxis::Y),
                    |p, on| p.axis = set_axis(p.axis, ClothFilterAxis::Y, on),
                )
                .enabled_if(scale_only, "Force Axis masks Scale only")
                .tip("Allow scaling along the orientation's Y axis"),
                tool_form::check(
                    "sculpt_cloth_filter_axis_z",
                    "Force Axis Z",
                    |p: &ClothFilterSettings| p.axis.contains(ClothFilterAxis::Z),
                    |p, on| p.axis = set_axis(p.axis, ClothFilterAxis::Z, on),
                )
                .enabled_if(scale_only, "Force Axis masks Scale only")
                .tip("Allow scaling along the orientation's Z axis"),
                tool_form::check(
                    "sculpt_cloth_filter_collision",
                    "Use Collisions",
                    |p: &ClothFilterSettings| p.use_collision,
                    |p, on| p.use_collision = on,
                )
                .tip(
                    "Keep the filtered cloth outside other visible mesh items, static at the press",
                ),
            ]),
        );
        f
    }

    fn publish(app: &mut Operandi, p: ClothFilterSettings) -> std::result::Result<(), String> {
        p.validate()?;
        app.sculpt.filter_settings = p;
        Ok(())
    }
}

fn items<P>(fields: Vec<Field<P>>) -> Vec<tool_form::Item<P>> {
    fields
        .into_iter()
        .map(|f| tool_form::Item::Field(Box::new(f)))
        .collect()
}

fn set_axis(axis: ClothFilterAxis, bit: ClothFilterAxis, on: bool) -> ClothFilterAxis {
    if on { axis.or(bit) } else { axis.without(bit) }
}

fn filter_scalar(
    key: &str,
    label: &str,
    unit: Unit,
    range: (f64, f64),
    get: impl Fn(&ClothFilterSettings) -> f64 + 'static,
    set: impl Fn(&mut ClothFilterSettings, f64) + 'static,
) -> Field<ClothFilterSettings> {
    let name = label.to_owned();
    let mut field = tool_form::number(key, label, unit, get, move |p, v| {
        if !v.is_finite() {
            return Err(format!("{name} must be a number"));
        }
        set(p, v);
        p.validate()
    });
    field.row = field.row.range(range.0, range.1);
    field
}

fn filter_percent(
    key: &str,
    label: &str,
    get: impl Fn(&ClothFilterSettings) -> f64 + 'static,
    set: impl Fn(&mut ClothFilterSettings, f64) + 'static,
) -> Field<ClothFilterSettings> {
    let name = label.to_owned();
    let mut field = tool_form::percent(key, label, " %", get, move |p, v| {
        if !v.is_finite() {
            return Err(format!("{name} must be a number"));
        }
        set(p, v / 100.);
        p.validate()
    });
    field.row = field.row.range(0., 100.);
    field
}

impl Operandi {
    /// Turns the Cloth Filter on, or off when it is already on (CB-6).
    pub(crate) fn activate_cloth_filter(&mut self) {
        if self.sculpt.filter_on {
            self.drop_cloth_filter();
            return;
        }
        if self.navigation.is_some() || !self.confirm_fields() {
            return;
        }
        self.finish_sculpt_stroke();
        self.drop_paint();
        self.drop_draw();
        self.utility = None;
        self.edge_click = None;
        self.vertex_weld = false;
        if self.editor.session.has_active_task() {
            self.run(Command::Drop);
            if self.editor.session.has_active_task() {
                return;
            }
        }
        self.clear_fields();
        self.sculpt.brush = None;
        self.sculpt.filter_on = true;
        self.status = format!(
            "{FILTER_LABEL}: press on an active mesh and drag horizontally to set strength; Esc cancels"
        );
    }

    /// Drops the Cloth Filter tool and finishes any held drag.
    pub(crate) fn drop_cloth_filter(&mut self) {
        self.finish_sculpt_stroke();
        if self.sculpt.filter_on {
            self.clear_fields();
            self.sculpt.filter_on = false;
            self.status = format!("{FILTER_LABEL} off");
        }
    }

    /// A primary press with the Cloth Filter active: snapshot the active
    /// meshes and build one full-mesh simulation per target. Nothing moves
    /// until the drag sets a strength.
    pub(crate) fn cloth_filter_press(&mut self, p: Pos2, r: Rect) -> input::GestureKind {
        self.finish_sculpt_stroke();
        if self.editor.selection_start.is_some() {
            return input::GestureKind::Blocked;
        }
        let Some(hit) = self.sculpt_hover(p, r) else {
            self.status = format!("{FILTER_LABEL}: press on an active mesh to filter");
            return input::GestureKind::Blocked;
        };
        let settings = self.sculpt.filter_settings;
        if let Err(e) = settings.validate() {
            self.status = e;
            return input::GestureKind::Blocked;
        }
        let (_, right, up, forward) = self.camera.basis();
        let view = ClothFilterView::new(right, up, forward);
        let setup = StrokeSetup {
            brush: operandi_core::SculptBrush::Cloth,
            settings: *self
                .sculpt
                .settings
                .brush(operandi_core::SculptBrush::Cloth),
            symmetry: self.editor.active_symmetry(),
            falloff: self.editor.active_falloff(),
            lock_borders: self.sculpt.settings.lock_borders,
            lock_corners: self.sculpt.settings.lock_corners,
            radius: self.sculpt_radius(hit.point, r).unwrap_or(1.),
            weight_map: self.editor.selected_weight_map.clone(),
            ctrl: false,
            shift: false,
        };
        let mut stroke =
            match SculptStroke::begin(&self.editor.scene, &self.sculpt_targets(), setup) {
                Ok(Some(s)) => s,
                Ok(None) => {
                    self.status = format!("{FILTER_LABEL}: nothing to filter on the active meshes");
                    return input::GestureKind::Blocked;
                }
                Err(e) => {
                    self.status = e;
                    return input::GestureKind::Blocked;
                }
            };
        stroke.set_label_override(FILTER_STROKE_LABEL);
        let targets: Vec<u64> = self.sculpt_targets();
        let colliders = if settings.use_collision {
            std::sync::Arc::new(ClothColliders::from_scene(&self.editor.scene, &targets))
        } else {
            std::sync::Arc::new(ClothColliders::empty())
        };
        let filters = match stroke.start_cloth_filter(&settings, view, Some(hit.point), colliders) {
            Ok(f) => f,
            Err(e) => {
                self.status = e;
                return input::GestureKind::Blocked;
            }
        };
        self.sculpt.filter = Some(LiveClothFilter {
            stroke,
            filters,
            press_x: p.x as f64,
            strength: 0.,
        });
        self.status = format!("{FILTER_LABEL} · {:.0} %", 0.);
        input::GestureKind::Sculpt
    }

    /// Horizontal pointer movement sets the filter strength (Blender's
    /// modal drag); vertical movement alone does nothing.
    pub(crate) fn cloth_filter_drag(&mut self, p: Pos2) {
        let Some(live) = self.sculpt.filter.as_mut() else {
            return;
        };
        let strength = drag_strength(live.press_x, p.x as f64);
        if let Err(e) = live
            .stroke
            .apply_cloth_filter_step(&mut live.filters, strength)
        {
            self.status = e;
            return;
        }
        live.strength = strength;
        live.stroke.flush(&mut self.editor.scene);
        self.status = format!("{FILTER_LABEL} · {:.0} %", strength * 100.);
    }

    /// Releases the held filter as one `SculptStroke` undo step.
    pub(crate) fn finish_cloth_filter_stroke(&mut self) {
        let Some(live) = self.sculpt.filter.take() else {
            return;
        };
        let edit = live.stroke.edit();
        live.stroke.restore(&mut self.editor.scene);
        if edit.is_empty() {
            return;
        }
        let label = edit.label.clone();
        if self.run_ok(Command::SculptStroke(Box::new(edit))) {
            self.status = label;
        }
    }
}
