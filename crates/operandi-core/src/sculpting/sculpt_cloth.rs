// SPDX-FileCopyrightText: 2024 Blender Authors
// SPDX-FileCopyrightText: 2026 Operandi contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from Blender's sculpt Cloth brush
// (`source/blender/editors/sculpt_paint/mesh/sculpt_cloth.cc` and `.hh`,
// brush settings in `DNA_brush_types.h` / `DNA_brush_enums.h` and
// `blenkernel/intern/brush.cc`) at commit 7f422d1ccdcf. Blender is
// GPL-2.0-or-later; this module stays under that licence (see
// docs/DEPENDENCIES.md, "Blender sculpt Cloth brush settings").

//! Cloth brush and Cloth Filter (port plan CB-0..CB-8).
//!
//! CB-0 (2026-12-21): the settings contract — types, ranges and
//! defaults, saved in user prefs through `BrushSettings::cloth`
//! (`crate::sculpt`). CB-1: the point-mesh PBD solver core in `sim`
//! (`ClothSim`, constraints, integration, lazy buckets). CB-2: the eight
//! deform-mode force rules and falloffs in `force` (`ClothStep`) and the
//! stroke/area/symmetry driver in `step` (`ClothStroke`, `ClothMirror`,
//! `ClothSpacing`). CB-3: the `SculptBrush::Cloth` stroke path in
//! `crate::sculpt::Stroke`, the app pointer/undo/cancel/prefs wiring and
//! the limit/falloff/plane cursor overlays. CB-4 adds the Cloth Tool
//! Properties rows, studio icon and guide page. Still to come: collision
//! (CB-5) and the Cloth Filter tool (CB-6).
//!
//! Ranges and defaults are Blender's (DNA/RNA values in the port plan's
//! section 1 table), except `gravity`: Operandi has no scene gravity, so
//! the amount is a provisional cloth setting against world up (CLOTH-Q02
//! in docs/SPECIFICATION_QUESTIONS.md).
use crate::Result;
use serde::{Deserialize, Serialize};

/// Collision against other scene meshes (CB-5).
pub mod collider;
/// The Cloth Filter core (CB-6).
pub mod filter;
/// Step input, force rules and force falloffs (CB-2).
pub mod force;
/// The Cloth PBD simulation core (CB-1).
pub mod sim;
/// Stroke driver: areas, symmetry and step state (CB-2).
pub mod step;

#[cfg(test)]
mod test_support;

/// Blender `cloth_mass` range (DNA/RNA): the simulated points' mass; brush
/// forces are divided by it.
pub const CLOTH_MASS_RANGE: (f64, f64) = (0.01, 2.0);
/// Blender `cloth_damping` range.
pub const CLOTH_DAMPING_RANGE: (f64, f64) = (0.01, 1.0);
/// Blender `cloth_sim_limit` range: the simulation area extends this many
/// brush radii past the brush radius.
pub const CLOTH_SIM_LIMIT_RANGE: (f64, f64) = (0.1, 10.0);
/// Blender `cloth_sim_falloff` range: the share of the simulation limit
/// over which the simulation weight smoothsteps down to zero.
pub const CLOTH_SIM_FALLOFF_RANGE: (f64, f64) = (0.0, 1.0);
/// Blender `cloth_constraint_softbody_strength` range: how strongly
/// SOFTBODY constraints blend toward their softbody target.
pub const CLOTH_SOFTBODY_STRENGTH_RANGE: (f64, f64) = (0.0, 1.0);
/// Provisional Operandi range (CLOTH-Q02): no scene gravity exists, so the
/// cloth's own Gravity amount (1 = Blender-strength, 0 = off) is clamped
/// against world up.
pub const CLOTH_GRAVITY_RANGE: (f64, f64) = (0.0, 2.0);
/// Cloth Filter mass range (port plan CB-0; the filter's mass may be 0).
pub const CLOTH_FILTER_MASS_RANGE: (f64, f64) = (0.0, 2.0);
/// Cloth Filter damping range (port plan CB-0).
pub const CLOTH_FILTER_DAMPING_RANGE: (f64, f64) = (0.0, 1.0);

/// How a cloth step deforms the simulated points (Blender Deformation
/// Type). Drag is Blender's default.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum ClothDeform {
    #[default]
    Drag,
    Push,
    Grab,
    PinchPoint,
    PinchPerpendicular,
    Inflate,
    Expand,
    SnakeHook,
}

/// How the brush force falls off with distance (Blender Force Falloff).
/// Radial is Blender's default.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum ClothForceFalloff {
    #[default]
    Radial,
    Plane,
}

/// How much of the mesh a cloth step simulates (Blender Simulation Area).
/// Local is Blender's default.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum ClothSimArea {
    #[default]
    Local,
    Global,
    Dynamic,
}

/// The Cloth brush's settings (user prefs, never scene data). Carried on
/// every `BrushSettings` so prefs written before cloth existed load with
/// these defaults (CB-0); `SculptBrush::Cloth` reads them through CB-3's
/// stroke path.
#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct ClothSettings {
    pub deform_type: ClothDeform,
    pub force_falloff: ClothForceFalloff,
    pub simulation_area: ClothSimArea,
    pub cloth_mass: f64,
    pub cloth_damping: f64,
    pub cloth_sim_limit: f64,
    pub cloth_sim_falloff: f64,
    pub cloth_constraint_softbody_strength: f64,
    pub use_cloth_pin_simulation_boundary: bool,
    pub use_cloth_collision: bool,
    /// Provisional (CLOTH-Q02): gravity amount against world up; 0 is off.
    pub gravity: f64,
}

impl Default for ClothSettings {
    fn default() -> Self {
        Self {
            deform_type: ClothDeform::Drag,
            force_falloff: ClothForceFalloff::Radial,
            simulation_area: ClothSimArea::Local,
            cloth_mass: 1.0,
            cloth_damping: 0.01,
            cloth_sim_limit: 2.5,
            cloth_sim_falloff: 0.75,
            cloth_constraint_softbody_strength: 0.0,
            use_cloth_pin_simulation_boundary: false,
            use_cloth_collision: false,
            gravity: 1.0,
        }
    }
}

impl ClothSettings {
    /// Refuses values a cloth step can't use (field edits, prefs).
    pub fn validate(&self) -> Result<()> {
        let finite = [
            self.cloth_mass,
            self.cloth_damping,
            self.cloth_sim_limit,
            self.cloth_sim_falloff,
            self.cloth_constraint_softbody_strength,
            self.gravity,
        ]
        .iter()
        .all(|v| v.is_finite());
        if !finite {
            return Err("Cloth values must be finite numbers".into());
        }
        if !in_range(self.cloth_mass, CLOTH_MASS_RANGE) {
            return Err("Cloth Mass must be from 0.01 to 2".into());
        }
        if !in_range(self.cloth_damping, CLOTH_DAMPING_RANGE) {
            return Err("Cloth Damping must be from 1 % to 100 %".into());
        }
        if !in_range(self.cloth_sim_limit, CLOTH_SIM_LIMIT_RANGE) {
            return Err("Simulation Limit must be from 0.1 to 10".into());
        }
        if !in_range(self.cloth_sim_falloff, CLOTH_SIM_FALLOFF_RANGE) {
            return Err("Simulation Falloff must be from 0 % to 100 %".into());
        }
        if !in_range(
            self.cloth_constraint_softbody_strength,
            CLOTH_SOFTBODY_STRENGTH_RANGE,
        ) {
            return Err("Soft Body Plasticity must be from 0 % to 100 %".into());
        }
        if !in_range(self.gravity, CLOTH_GRAVITY_RANGE) {
            return Err("Gravity must be from 0 to 2".into());
        }
        Ok(())
    }
}

/// What the Cloth Filter does during a drag (CB-6). Gravity is first
/// (provisional default, CLOTH-Q01).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum ClothFilterKind {
    #[default]
    Gravity,
    Inflate,
    Expand,
    Pinch,
    Scale,
}

/// The space the filter's force axis is read in (CB-6). World is the
/// provisional default (CLOTH-Q01).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum ClothFilterOrientation {
    Local,
    #[default]
    World,
    View,
}

/// The filter's force axis as X/Y/Z bits (port plan CB-0: X/Y/Z/X|Y|Z).
/// Serializes as the bare bitmask number.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClothFilterAxis(u8);

impl Default for ClothFilterAxis {
    /// All three axes, the filter's provisional default (CLOTH-Q01).
    fn default() -> Self {
        Self::ALL
    }
}

impl ClothFilterAxis {
    pub const EMPTY: Self = Self(0);
    pub const X: Self = Self(0b001);
    pub const Y: Self = Self(0b010);
    pub const Z: Self = Self(0b100);
    pub const ALL: Self = Self(Self::X.0 | Self::Y.0 | Self::Z.0);

    /// The X/Y/Z bits set.
    pub const fn bits(self) -> u8 {
        self.0
    }

    /// True when every bit of `other` is set in `self`.
    pub const fn contains(self, other: Self) -> bool {
        self.0 & other.0 == other.0
    }

    pub const fn or(self, other: Self) -> Self {
        Self(self.0 | other.0)
    }

    pub const fn without(self, other: Self) -> Self {
        Self(self.0 & !other.0)
    }
}

/// The Cloth Filter's settings (CB-6; defined in CB-0 so its contract is
/// tested with the brush's). User prefs, like the brush settings.
#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct ClothFilterSettings {
    pub kind: ClothFilterKind,
    pub mass: f64,
    pub damping: f64,
    pub use_collision: bool,
    pub orientation: ClothFilterOrientation,
    pub axis: ClothFilterAxis,
}

impl Default for ClothFilterSettings {
    /// Provisional defaults (CLOTH-Q01): the port plan gives no filter
    /// defaults, so these mirror the brush's mass/damping and switch
    /// collision off.
    fn default() -> Self {
        Self {
            kind: ClothFilterKind::Gravity,
            mass: 1.0,
            damping: 0.01,
            use_collision: false,
            orientation: ClothFilterOrientation::World,
            axis: ClothFilterAxis::ALL,
        }
    }
}

impl ClothFilterSettings {
    /// Refuses values a filter drag can't use (field edits, prefs).
    pub fn validate(&self) -> Result<()> {
        if !(self.mass.is_finite() && self.damping.is_finite()) {
            return Err("Cloth Filter values must be finite numbers".into());
        }
        if !in_range(self.mass, CLOTH_FILTER_MASS_RANGE) {
            return Err("Cloth Filter Mass must be from 0 to 2".into());
        }
        if !in_range(self.damping, CLOTH_FILTER_DAMPING_RANGE) {
            return Err("Cloth Filter Damping must be from 0 % to 100 %".into());
        }
        if self.axis.bits() & !ClothFilterAxis::ALL.bits() != 0 {
            return Err("Cloth Filter Axis has unknown axes".into());
        }
        Ok(())
    }
}

fn in_range(value: f64, range: (f64, f64)) -> bool {
    // NaN fails both comparisons, so non-finite values are refused here too.
    range.0 <= value && value <= range.1
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sculpt::{SculptBrush, SculptSettings};

    #[test]
    fn cloth_settings_defaults_match_the_plan_table() {
        let s = ClothSettings::default();
        assert_eq!(s.deform_type, ClothDeform::Drag);
        assert_eq!(s.force_falloff, ClothForceFalloff::Radial);
        assert_eq!(s.simulation_area, ClothSimArea::Local);
        assert_eq!(s.cloth_mass, 1.0);
        assert_eq!(s.cloth_damping, 0.01);
        assert_eq!(s.cloth_sim_limit, 2.5);
        assert_eq!(s.cloth_sim_falloff, 0.75);
        assert_eq!(s.cloth_constraint_softbody_strength, 0.0);
        assert!(!s.use_cloth_pin_simulation_boundary);
        assert!(!s.use_cloth_collision);
        assert_eq!(s.gravity, 1.0);
        s.validate().unwrap();
    }

    #[test]
    fn cloth_filter_settings_defaults_are_valid() {
        let s = ClothFilterSettings::default();
        assert_eq!(s.kind, ClothFilterKind::Gravity);
        assert_eq!(s.mass, 1.0);
        assert_eq!(s.damping, 0.01);
        assert!(!s.use_collision);
        assert_eq!(s.orientation, ClothFilterOrientation::World);
        assert_eq!(s.axis, ClothFilterAxis::ALL);
        assert!(ClothFilterAxis::ALL.contains(ClothFilterAxis::X));
        assert!(ClothFilterAxis::ALL.contains(ClothFilterAxis::Y));
        assert!(ClothFilterAxis::ALL.contains(ClothFilterAxis::Z));
        assert_eq!(ClothFilterAxis::X.or(ClothFilterAxis::Y).bits(), 0b011);
        s.validate().unwrap();
    }

    #[test]
    fn cloth_enum_serde_names_round_trip() {
        for (value, name) in [
            (
                serde_json::to_string(&ClothDeform::Drag).unwrap(),
                "\"Drag\"",
            ),
            (
                serde_json::to_string(&ClothDeform::PinchPoint).unwrap(),
                "\"PinchPoint\"",
            ),
            (
                serde_json::to_string(&ClothDeform::PinchPerpendicular).unwrap(),
                "\"PinchPerpendicular\"",
            ),
            (
                serde_json::to_string(&ClothDeform::SnakeHook).unwrap(),
                "\"SnakeHook\"",
            ),
        ] {
            assert_eq!(value, name);
        }
        for deform in [
            ClothDeform::Drag,
            ClothDeform::Push,
            ClothDeform::Grab,
            ClothDeform::PinchPoint,
            ClothDeform::PinchPerpendicular,
            ClothDeform::Inflate,
            ClothDeform::Expand,
            ClothDeform::SnakeHook,
        ] {
            let back: ClothDeform =
                serde_json::from_str(&serde_json::to_string(&deform).unwrap()).unwrap();
            assert_eq!(back, deform);
        }
        for falloff in [ClothForceFalloff::Radial, ClothForceFalloff::Plane] {
            let back: ClothForceFalloff =
                serde_json::from_str(&serde_json::to_string(&falloff).unwrap()).unwrap();
            assert_eq!(back, falloff);
        }
        for area in [
            ClothSimArea::Local,
            ClothSimArea::Global,
            ClothSimArea::Dynamic,
        ] {
            let back: ClothSimArea =
                serde_json::from_str(&serde_json::to_string(&area).unwrap()).unwrap();
            assert_eq!(back, area);
        }
        for kind in [
            ClothFilterKind::Gravity,
            ClothFilterKind::Inflate,
            ClothFilterKind::Expand,
            ClothFilterKind::Pinch,
            ClothFilterKind::Scale,
        ] {
            let back: ClothFilterKind =
                serde_json::from_str(&serde_json::to_string(&kind).unwrap()).unwrap();
            assert_eq!(back, kind);
        }
        for orientation in [
            ClothFilterOrientation::Local,
            ClothFilterOrientation::World,
            ClothFilterOrientation::View,
        ] {
            let back: ClothFilterOrientation =
                serde_json::from_str(&serde_json::to_string(&orientation).unwrap()).unwrap();
            assert_eq!(back, orientation);
        }
        let axis: ClothFilterAxis =
            serde_json::from_str(&serde_json::to_string(&ClothFilterAxis::ALL).unwrap()).unwrap();
        assert_eq!(axis, ClothFilterAxis::ALL);
    }

    #[test]
    fn cloth_settings_round_trip_and_partial_json() {
        let s = ClothSettings {
            deform_type: ClothDeform::SnakeHook,
            force_falloff: ClothForceFalloff::Plane,
            simulation_area: ClothSimArea::Dynamic,
            cloth_mass: 0.5,
            use_cloth_collision: true,
            gravity: 0.0,
            ..ClothSettings::default()
        };
        let back: ClothSettings =
            serde_json::from_str(&serde_json::to_string(&s).unwrap()).unwrap();
        assert_eq!(back, s);
        // A JSON object with only some fields fills the rest from defaults.
        let partial: ClothSettings = serde_json::from_str("{\"cloth_mass\":0.25}").unwrap();
        assert_eq!(partial.cloth_mass, 0.25);
        assert_eq!(partial.deform_type, ClothDeform::Drag);
        assert_eq!(partial.cloth_sim_limit, 2.5);
    }

    #[test]
    fn cloth_settings_reject_out_of_range_and_non_finite() {
        let at_bounds = ClothSettings {
            cloth_mass: CLOTH_MASS_RANGE.0,
            cloth_damping: CLOTH_DAMPING_RANGE.1,
            cloth_sim_limit: CLOTH_SIM_LIMIT_RANGE.1,
            cloth_sim_falloff: CLOTH_SIM_FALLOFF_RANGE.0,
            cloth_constraint_softbody_strength: CLOTH_SOFTBODY_STRENGTH_RANGE.1,
            gravity: CLOTH_GRAVITY_RANGE.0,
            ..ClothSettings::default()
        };
        at_bounds.validate().unwrap();

        let bad: Vec<ClothSettings> = [
            ClothSettings {
                cloth_mass: 0.0,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_mass: 2.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_damping: 0.0,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_damping: 1.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_sim_limit: 0.09,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_sim_limit: 10.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_sim_falloff: -0.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_constraint_softbody_strength: 1.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                gravity: -0.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                gravity: 2.01,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_mass: f64::NAN,
                ..ClothSettings::default()
            },
            ClothSettings {
                cloth_damping: f64::INFINITY,
                ..ClothSettings::default()
            },
        ]
        .into();
        for settings in bad {
            assert!(settings.validate().is_err(), "{settings:?}");
        }
    }

    #[test]
    fn old_sculpt_settings_json_without_cloth_loads_cloth_defaults() {
        let mut s = SculptSettings::default();
        s.push.tip.size = 42.0;
        s.push.cloth.cloth_mass = 0.5;
        let mut value = serde_json::to_value(&s).unwrap();
        value["push"].as_object_mut().unwrap().remove("cloth");
        let back: SculptSettings = serde_json::from_value(value).unwrap();
        assert_eq!(back.push.tip.size, 42.0);
        assert_eq!(back.push.cloth, ClothSettings::default());
        // The untouched brushes keep the cloth field they serialized.
        assert_eq!(back.grab.cloth, ClothSettings::default());
    }

    #[test]
    fn sanitized_resets_brushes_with_bad_cloth_values() {
        let mut s = SculptSettings::default();
        s.push.cloth.cloth_mass = 99.0;
        s.grab.cloth.gravity = f64::NAN;
        let clean = s.sanitized();
        assert_eq!(clean.push, SculptBrush::Push.defaults());
        assert_eq!(clean.grab, SculptBrush::Move.defaults());
        // A valid cloth value survives sanitizing untouched.
        let mut s = SculptSettings::default();
        s.push.cloth.cloth_mass = 0.5;
        assert_eq!(s.sanitized().push.cloth.cloth_mass, 0.5);
    }

    #[test]
    fn cloth_filter_settings_validate_ranges_and_axis() {
        let at_bounds = ClothFilterSettings {
            mass: CLOTH_FILTER_MASS_RANGE.0,
            damping: CLOTH_FILTER_DAMPING_RANGE.1,
            axis: ClothFilterAxis::EMPTY,
            ..ClothFilterSettings::default()
        };
        at_bounds.validate().unwrap();

        let bad: Vec<ClothFilterSettings> = [
            ClothFilterSettings {
                mass: -0.01,
                ..ClothFilterSettings::default()
            },
            ClothFilterSettings {
                mass: 2.01,
                ..ClothFilterSettings::default()
            },
            ClothFilterSettings {
                damping: -0.01,
                ..ClothFilterSettings::default()
            },
            ClothFilterSettings {
                mass: f64::NAN,
                ..ClothFilterSettings::default()
            },
            ClothFilterSettings {
                axis: ClothFilterAxis(0b1000),
                ..ClothFilterSettings::default()
            },
        ]
        .into();
        for settings in bad {
            assert!(settings.validate().is_err(), "{settings:?}");
        }
    }
}
