//! The SDF tab in Properties (TET-SDF Phase A): the shape rows tetopath
//! raymarches, with its own ranges and defaults. Every change is one undo
//! step named after the row (`Command::EditSdf`); the item is validated as a
//! whole, so a refused value leaves it exactly as it was.
//!
//! The bounds rows are a pair: Bounds Min must stay below Bounds Max on
//! every axis. A value that crosses over is refused with a message rather
//! than clamped.

use crate::unavailable::Gate;
use crate::*;
use operandi_core::material::{DEFAULT_MATERIAL, is_default_name};
use operandi_core::sdf::{SdfEdit, SdfItem, SdfProgram, SdfRow, SdfVariant};

/// The Properties tab name for an SDF item (Mandelbulb, Menger Sponge, ...).
pub(crate) fn tab_name(sdf: &SdfItem) -> &'static str {
    sdf.program.label()
}

impl Operandi {
    pub(crate) fn sdf_properties(&mut self, ui: &mut Ui, item: &operandi_core::Item) {
        let Some(current) = item.sdf.clone() else {
            return;
        };
        let mut next = current.clone();
        let tab = current.program.label();
        crate::form::rows::section(ui, tab, true, |ui| {
            ui.gated_ui(
                crate::unavailable::unless(
                    self.editor.session.live.is_none(),
                    crate::unavailable::TOOL_ACTIVE,
                ),
                |ui| {
                    ui.weak(format!(
                        "Program: {} (tetopath program {})",
                        current.program.label(),
                        current.program.number()
                    ));
                    if current.program.uses(SdfRow::Power) {
                        let julia =
                            matches!(current.program, SdfProgram::Julia | SdfProgram::Quaternion);
                        number(
                            ui,
                            "Power",
                            &mut next.power,
                            if julia { 2.0..=8.0 } else { 0.01..=64.0 },
                            if julia { 1.0 } else { 0.05 },
                            "",
                            if julia {
                                "Quaternion power; 2 is the classic quadratic set"
                            } else {
                                "Mandelbulb exponent; 8 is the classic bulb, 2 the quadratic families"
                            },
                        );
                    }
                    count(
                        ui,
                        "Iterations",
                        &mut next.iterations,
                        1..=64,
                        0.2,
                        match current.program {
                            SdfProgram::MengerSponge => {
                                "Menger fold depth; 5 is the classic sponge"
                            }
                            SdfProgram::Mandelbox => "Mandelbox fold steps",
                            SdfProgram::Sierpinski => "Tetrahedron fold depth; 12 is fine detail",
                            SdfProgram::BulbJulia => "Triplex estimator steps",
                            SdfProgram::BurningShip
                            | SdfProgram::Mandelbar
                            | SdfProgram::Celtic
                            | SdfProgram::Bicomplex => "Escape-time estimator steps",
                            _ => "Distance-estimator steps per march step",
                        },
                    );
                    if current.program.uses(SdfRow::Bailout) {
                        number(
                            ui,
                            "Bailout",
                            &mut next.bailout,
                            0.001..=1_000.0,
                            0.05,
                            "",
                            "Escape radius of the distance estimator",
                        );
                    }
                    if current.program.uses(SdfRow::Variant) {
                        ui.horizontal(|ui| {
                            crate::option_row::label(ui, "Variant");
                            crate::option_row::fill(ui, |ui| {
                                ComboBox::from_id_salt(("sdf-variant", item.id))
                                    .selected_text(next.variant.label())
                                    .show_ui(ui, |ui| {
                                        for variant in SdfVariant::ALL {
                                            ui.selectable_value(
                                                &mut next.variant,
                                                variant,
                                                variant.label(),
                                            );
                                        }
                                    });
                            });
                        })
                        .response
                        .on_hover_text(
                            "Step variant: Standard, Conjugate (Tricorn), Abs \
                             (Burning Ship) or Celtic",
                        );
                    }
                    if current.program.uses(SdfRow::JuliaC) {
                        for (label, index) in [
                            ("Julia C X", 0),
                            ("Julia C Y", 1),
                            ("Julia C Z", 2),
                            ("Julia C W", 3),
                        ] {
                            let hint = if current.program == SdfProgram::BulbJulia {
                                if index == 3 {
                                    "The triplex step has no w component"
                                } else {
                                    "Triplex constant c of the Mandelbulb Julia set"
                                }
                            } else {
                                "Quaternion constant of the Julia set"
                            };
                            number(
                                ui,
                                label,
                                &mut next.julia_c[index],
                                -2.0..=2.0,
                                0.005,
                                "",
                                hint,
                            );
                        }
                    }
                    if current.program.uses(SdfRow::SliceW) {
                        number(
                            ui,
                            "Slice W",
                            &mut next.julia_c[3],
                            -2.0..=2.0,
                            0.005,
                            "",
                            "Quaternion w of the 3D slice; 0 is the usual section",
                        );
                    }
                    if current.program.uses(SdfRow::FoldScale) {
                        number(
                            ui,
                            "Fold Scale",
                            &mut next.fold_scale,
                            -4.0..=4.0,
                            0.05,
                            "",
                            "Mandelbox scale; at least 1 in magnitude, the classic is -1.5",
                        );
                        number(
                            ui,
                            "Min Radius",
                            &mut next.min_radius,
                            0.001..=10.0,
                            0.01,
                            "",
                            "Mandelbox sphere-fold inner radius",
                        );
                        number(
                            ui,
                            "Fixed Radius",
                            &mut next.fixed_radius,
                            0.001..=10.0,
                            0.01,
                            "",
                            "Mandelbox sphere-fold outer radius; greater than Min Radius",
                        );
                    }
                    if current.program.uses(SdfRow::BoxLimit) {
                        number(
                            ui,
                            "Box Limit",
                            &mut next.box_limit,
                            0.05..=10.0,
                            0.01,
                            "",
                            "Box-fold limit; 1 is the classic box, smaller folds tighter",
                        );
                    }
                    if current.program.uses(SdfRow::Rotate) {
                        toggle(
                            ui,
                            "Rotate",
                            &mut next.rotate,
                            "Rotate the shape once per iteration",
                        );
                    }
                    if current.program.uses(SdfRow::RotationAxis) {
                        for (label, index) in [("Rotation X", 0), ("Rotation Y", 1), ("Rotation Z", 2)] {
                            number(
                                ui,
                                label,
                                &mut next.rotation_axis[index],
                                -1.0..=1.0,
                                0.01,
                                "",
                                "Rotation axis; any nonzero direction",
                            );
                        }
                    }
                    if current.program.uses(SdfRow::RotationAngle) {
                        number(
                            ui,
                            "Rotation Angle",
                            &mut next.rotation_angle,
                            -360.0..=360.0,
                            1.0,
                            "°",
                            "Rotation per iteration, in degrees",
                        );
                    }
                    if current.program.uses(SdfRow::InversionRadius) {
                        kleinian_rows(ui, &mut next);
                    }
                    number(
                        ui,
                        "Epsilon",
                        &mut next.epsilon,
                        1e-6..=1.0,
                        0.001,
                        " m",
                        "March stop distance",
                    );
                    count(
                        ui,
                        "Max Steps",
                        &mut next.max_steps,
                        1..=4096,
                        1.0,
                        "Most march steps per ray",
                    );
                    number(
                        ui,
                        "Max Distance",
                        &mut next.max_distance,
                        0.001..=1e6,
                        1.0,
                        " m",
                        "Longest march before the ray gives up",
                    );
                    number(
                        ui,
                        "Step Scale",
                        &mut next.step_scale,
                        0.1..=1.0,
                        0.01,
                        "",
                        "March step as a fraction of the distance estimate; lower is safer and slower",
                    );
                    number(
                        ui,
                        "Field Scale",
                        &mut next.scale,
                        0.001..=1e6,
                        0.05,
                        "",
                        "World size of the field before the item's own uniform scale",
                    );
                },
            );
        });
        crate::form::rows::section(ui, "Bounds", false, |ui| {
            ui.gated_ui(
                crate::unavailable::unless(
                    self.editor.session.live.is_none(),
                    crate::unavailable::TOOL_ACTIVE,
                ),
                |ui| {
                    for (axis, index) in [("X", 0), ("Y", 1), ("Z", 2)] {
                        ui.horizontal(|ui| {
                            crate::option_row::label(ui, &format!("Bounds Min {axis}"));
                            crate::option_row::fill(ui, |ui| {
                                ui.add(
                                    crate::numeric_tab::DragValue::new(&mut next.bounds_min[index])
                                        .speed(0.02)
                                        .range(-1e6..=1e6),
                                )
                                .on_hover_text("The march region's low corner");
                            });
                        });
                        ui.horizontal(|ui| {
                            crate::option_row::label(ui, &format!("Bounds Max {axis}"));
                            crate::option_row::fill(ui, |ui| {
                                ui.add(
                                    crate::numeric_tab::DragValue::new(&mut next.bounds_max[index])
                                        .speed(0.02)
                                        .range(-1e6..=1e6),
                                )
                                .on_hover_text("The march region's high corner");
                            });
                        });
                    }
                },
            );
        });
        crate::form::rows::section(ui, "Material", false, |ui| {
            ui.gated_ui(
                crate::unavailable::unless(
                    self.editor.session.live.is_none(),
                    crate::unavailable::TOOL_ACTIVE,
                ),
                |ui| {
                    // Typed first, picked second: a pick clears the text
                    // buffer so a losing text edit cannot overwrite it.
                    let buffer = egui::Id::new(("sdf-material-name", item.id));
                    let mut text: String = ui.data_mut(|d| {
                        d.get_temp(buffer)
                            .unwrap_or_else(|| current.material.clone())
                    });
                    let response = crate::option_row::field_row(ui, "Name", |ui| {
                        ui.add(
                            TextEdit::singleline(&mut text)
                                .hint_text(DEFAULT_MATERIAL)
                                .desired_width(ui.available_width()),
                        )
                    })
                    .inner;
                    self.text_editors.insert(response.id);
                    crate::numeric_tab::register(ui, &response, Some(&text));
                    if response.changed() {
                        ui.data_mut(|d| d.insert_temp(buffer, text.clone()));
                    }
                    if response.lost_focus() {
                        ui.data_mut(|d| d.remove::<String>(buffer));
                        if text != current.material {
                            next.material = text;
                        }
                    }

                    let shown = if is_default_name(&next.material) {
                        DEFAULT_MATERIAL.to_owned()
                    } else {
                        next.material.trim().to_owned()
                    };
                    crate::option_row::field_row(ui, "Material", |ui| {
                        ComboBox::from_id_salt(("sdf-material", item.id))
                            .selected_text(&shown)
                            .show_ui(ui, |ui| {
                                for name in self.editor.scene.material_names() {
                                    let selected = name == shown;
                                    if ui.selectable_label(selected, &name).clicked() {
                                        ui.data_mut(|d| d.remove::<String>(buffer));
                                        next.material = if is_default_name(&name) {
                                            String::new()
                                        } else {
                                            name
                                        };
                                    }
                                }
                            });
                    })
                    .response
                    .on_hover_text("The material this surface renders with");

                    // What will actually shade it, so an unknown tag is visible.
                    let tag = if is_default_name(&next.material) {
                        DEFAULT_MATERIAL.to_owned()
                    } else {
                        next.material.trim().to_owned()
                    };
                    let osl = self
                        .editor
                        .scene
                        .material(&tag)
                        .and_then(|m| m.osl.as_ref())
                        .is_some_and(|o| !o.is_empty());
                    let in_tree = self
                        .editor
                        .scene
                        .shading_tree()
                        .material_for_tag(&tag)
                        .is_some();
                    let mut note = format!("Shaded by material '{tag}'");
                    note.push_str(if osl {
                        " with its OSL surface"
                    } else {
                        " with its Principled surface"
                    });
                    if !in_tree {
                        note.push_str(
                            "; the shader tree has no group for it, so the tree's \
                             defaults shade it",
                        );
                    }
                    crate::form::rows::note(ui, &note);
                },
            );
        });
        if let Some(why) = current.placement_problem(&item.transform) {
            crate::form::rows::note(
                ui,
                &format!(
                    "This item's placement can't be rendered: {why}. Move and scale it \
                     uniformly to draw it; tetopath's field has no rotation."
                ),
            );
        }
        crate::form::rows::note(
            ui,
            "tetopath raymarches this item. Cycles can't draw an SDF item and reports it.",
        );
        if next != current {
            for edit in changed_edits(&current, &next) {
                self.run(Command::EditSdf {
                    item: item.id,
                    edit,
                });
            }
        }
    }
}

/// The row edits that turn `from` into `to`, in panel order.
fn changed_edits(
    from: &operandi_core::sdf::SdfItem,
    to: &operandi_core::sdf::SdfItem,
) -> Vec<SdfEdit> {
    let mut edits = Vec::new();
    if to.power != from.power {
        edits.push(SdfEdit::Power(to.power));
    }
    if to.iterations != from.iterations {
        edits.push(SdfEdit::Iterations(to.iterations));
    }
    if to.bailout != from.bailout {
        edits.push(SdfEdit::Bailout(to.bailout));
    }
    if to.variant != from.variant {
        edits.push(SdfEdit::Variant(to.variant));
    }
    if to.julia_c != from.julia_c {
        if to.program.uses(SdfRow::JuliaC) {
            edits.push(SdfEdit::JuliaC(to.julia_c));
        } else if to.program.uses(SdfRow::SliceW) && to.julia_c[3] != from.julia_c[3] {
            edits.push(SdfEdit::SliceW(to.julia_c[3]));
        } else if to.program.uses(SdfRow::Offset) && to.julia_c[0..3] != from.julia_c[0..3] {
            edits.push(SdfEdit::Offset([
                to.julia_c[0],
                to.julia_c[1],
                to.julia_c[2],
            ]));
        }
    }
    if to.fold_scale != from.fold_scale {
        edits.push(SdfEdit::FoldScale(to.fold_scale));
    }
    if to.min_radius != from.min_radius {
        edits.push(SdfEdit::MinRadius(to.min_radius));
    }
    if to.fixed_radius != from.fixed_radius {
        edits.push(SdfEdit::FixedRadius(to.fixed_radius));
    }
    if to.box_limit != from.box_limit {
        edits.push(SdfEdit::BoxLimit(to.box_limit));
    }
    if to.rotate != from.rotate {
        edits.push(SdfEdit::Rotate(to.rotate));
    }
    if to.rotation_axis != from.rotation_axis {
        edits.push(SdfEdit::RotationAxis(to.rotation_axis));
    }
    if to.rotation_angle != from.rotation_angle {
        edits.push(SdfEdit::RotationAngle(to.rotation_angle));
    }
    if to.inversion_radius != from.inversion_radius {
        edits.push(SdfEdit::InversionRadius(to.inversion_radius));
    }
    if to.similarity_scale != from.similarity_scale {
        edits.push(SdfEdit::SimilarityScale(to.similarity_scale));
    }
    if to.epsilon != from.epsilon {
        edits.push(SdfEdit::Epsilon(to.epsilon));
    }
    if to.max_steps != from.max_steps {
        edits.push(SdfEdit::MaxSteps(to.max_steps));
    }
    if to.max_distance != from.max_distance {
        edits.push(SdfEdit::MaxDistance(to.max_distance));
    }
    if to.step_scale != from.step_scale {
        edits.push(SdfEdit::StepScale(to.step_scale));
    }
    if to.scale != from.scale {
        edits.push(SdfEdit::Scale(to.scale));
    }
    if to.bounds_min != from.bounds_min {
        edits.push(SdfEdit::BoundsMin(to.bounds_min));
    }
    if to.bounds_max != from.bounds_max {
        edits.push(SdfEdit::BoundsMax(to.bounds_max));
    }
    if to.material != from.material {
        edits.push(SdfEdit::Material(to.material.clone()));
    }
    edits
}

fn kleinian_rows(ui: &mut Ui, next: &mut SdfItem) {
    number(
        ui,
        "Inversion Radius",
        &mut next.inversion_radius,
        0.001..=10.0,
        0.01,
        "",
        "Radius of the sphere the limit set inverts in",
    );
    number(
        ui,
        "Similarity Scale",
        &mut next.similarity_scale,
        0.001..=10.0,
        0.01,
        "",
        "Scale of the similarity step; 2 is the classic Kleinian value",
    );
    for (label, index) in [("Offset X", 0), ("Offset Y", 1), ("Offset Z", 2)] {
        number(
            ui,
            label,
            &mut next.julia_c[index],
            -2.0..=2.0,
            0.005,
            "",
            "Translation offset of the similarity step",
        );
    }
    number(
        ui,
        "Min Radius",
        &mut next.min_radius,
        0.001..=10.0,
        0.001,
        "",
        "Inversion clamp radius; keeps the distance derivative finite",
    );
}

fn number(
    ui: &mut Ui,
    label: &str,
    value: &mut f64,
    range: std::ops::RangeInclusive<f64>,
    speed: f64,
    suffix: &str,
    hint: &str,
) {
    ui.horizontal(|ui| {
        crate::option_row::label(ui, label);
        crate::option_row::fill(ui, |ui| {
            ui.add(
                crate::numeric_tab::DragValue::new(value)
                    .range(range)
                    .speed(speed)
                    .suffix(suffix),
            )
            .on_hover_text(hint);
        });
    });
}

fn count(
    ui: &mut Ui,
    label: &str,
    value: &mut u32,
    range: std::ops::RangeInclusive<u32>,
    speed: f64,
    hint: &str,
) {
    ui.horizontal(|ui| {
        crate::option_row::label(ui, label);
        crate::option_row::fill(ui, |ui| {
            ui.add(
                crate::numeric_tab::DragValue::new(value)
                    .range(range)
                    .speed(speed),
            )
            .on_hover_text(hint);
        });
    });
}

fn toggle(ui: &mut Ui, label: &str, value: &mut bool, hint: &str) {
    ui.horizontal(|ui| {
        crate::option_row::label(ui, label);
        ui.checkbox(value, "").on_hover_text(hint);
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use operandi_core::sdf::{SdfItem, SdfProgram};

    #[test]
    fn changed_edits_names_every_row_once() {
        let from = SdfItem::default();
        let mut to = from.clone();
        to.power = 8.8;
        to.iterations = 12;
        to.max_steps = 256;
        to.step_scale = 0.5;
        to.bounds_max = [2.0, 2.0, 2.0];
        let edits = changed_edits(&from, &to);
        assert_eq!(
            edits,
            [
                SdfEdit::Power(8.8),
                SdfEdit::Iterations(12),
                SdfEdit::MaxSteps(256),
                SdfEdit::StepScale(0.5),
                SdfEdit::BoundsMax([2.0, 2.0, 2.0]),
            ]
        );
        assert!(changed_edits(&from, &from).is_empty());
    }

    #[test]
    fn changed_edits_names_the_material_row() {
        let from = SdfItem::default();
        let mut to = from.clone();
        to.material = "Wax".into();
        assert_eq!(changed_edits(&from, &to), [SdfEdit::Material("Wax".into())]);
        // Program is not an edit here: it is fixed when the item is added.
        assert!(changed_edits(&from, &from).is_empty());
    }

    #[test]
    fn changed_edits_names_the_julia_and_mandelbox_rows() {
        let from = SdfItem::for_program(SdfProgram::Julia);
        let mut to = from.clone();
        to.power = 3.0;
        to.variant = SdfVariant::Celtic;
        to.julia_c = [0.1, 0.2, 0.3, 0.4];
        assert_eq!(
            changed_edits(&from, &to),
            [
                SdfEdit::Power(3.0),
                SdfEdit::Variant(SdfVariant::Celtic),
                SdfEdit::JuliaC([0.1, 0.2, 0.3, 0.4]),
            ]
        );

        let from = SdfItem::for_program(SdfProgram::Mandelbox);
        let mut to = from.clone();
        to.fold_scale = -2.0;
        to.min_radius = 0.3;
        to.box_limit = 0.8;
        to.rotate = true;
        to.rotation_axis = [1.0, 0.0, 0.0];
        to.rotation_angle = 45.0;
        assert_eq!(
            changed_edits(&from, &to),
            [
                SdfEdit::FoldScale(-2.0),
                SdfEdit::MinRadius(0.3),
                SdfEdit::BoxLimit(0.8),
                SdfEdit::Rotate(true),
                SdfEdit::RotationAxis([1.0, 0.0, 0.0]),
                SdfEdit::RotationAngle(45.0),
            ]
        );
    }

    #[test]
    fn changed_edits_names_the_kleinian_rows() {
        let from = SdfItem::for_program(SdfProgram::Kleinian);
        let mut to = from.clone();
        to.inversion_radius = 1.2;
        to.similarity_scale = 2.5;
        to.julia_c = [0.2, 0.3, 0.4, 0.0];
        to.min_radius = 0.02;
        assert_eq!(
            changed_edits(&from, &to),
            [
                SdfEdit::Offset([0.2, 0.3, 0.4]),
                SdfEdit::MinRadius(0.02),
                SdfEdit::InversionRadius(1.2),
                SdfEdit::SimilarityScale(2.5),
            ]
        );
    }
}
