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
use operandi_core::osl::{OslRole, OslShader};
use operandi_core::sdf::{
    MAX_SDF_WARPS, SdfEdit, SdfItem, SdfPeriodicSurface, SdfPlanarRelief, SdfPolyhedron,
    SdfProgram, SdfRow, SdfVariant, SdfWarp, SdfWorldPlacement, WarpAxis, WarpKind,
};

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
        // One shared placement definition (sdf.rs) also feeds the viewport
        // box, picking and the renderer; the readout and note below show the
        // same effective scale and refusal reason.
        let world = self
            .editor
            .scene
            .world_matrix(item.id)
            .unwrap_or_else(|_| item.transform.matrix());
        let placement = current.world_placement(world);
        // UIC-112: the shape rows are animation channels (`sdf_channels`),
        // so each gets its status light like the Item Transform rows; the
        // fresh item of this program is the default a Constant light
        // compares against. Rows with no channel (Variant, Rotate, Warps,
        // Bounds, the material tag) keep no circle.
        let fresh = SdfItem::for_program(current.program);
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
                        self.anim_row("power", current.power != fresh.power);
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
                    if current.program.uses(SdfRow::Iterations) {
                        self.anim_row("iterations", current.iterations != fresh.iterations);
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
                                SdfProgram::Sierpinski => {
                                    "Tetrahedron fold depth; 12 is fine detail"
                                }
                                SdfProgram::Polyhedral => {
                                    "Kaleidoscopic fold steps; more is finer"
                                }
                                SdfProgram::BulbJulia => "Triplex estimator steps",
                                SdfProgram::BurningShip
                                | SdfProgram::Mandelbar
                                | SdfProgram::Celtic
                                | SdfProgram::Bicomplex
                                | SdfProgram::BicomplexJulia => "Escape-time estimator steps",
                                _ => "Distance-estimator steps per march step",
                            },
                        );
                    }
                    if current.program.uses(SdfRow::Bailout) {
                        self.anim_row("bailout", current.bailout != fresh.bailout);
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
                    if current.program.uses(SdfRow::Polyhedron) {
                        self.anim_row("polyhedron", current.polyhedron != fresh.polyhedron);
                        ui.horizontal(|ui| {
                            crate::option_row::label(ui, "Polyhedron");
                            crate::option_row::fill(ui, |ui| {
                                ComboBox::from_id_salt(("sdf-polyhedron", item.id))
                                    .selected_text(next.polyhedron.label())
                                    .show_ui(ui, |ui| {
                                        for solid in SdfPolyhedron::ALL {
                                            ui.selectable_value(
                                                &mut next.polyhedron,
                                                solid,
                                                solid.label(),
                                            );
                                        }
                                    });
                            });
                        })
                        .response
                        .on_hover_text(
                            "The solid whose face planes the fold mirrors across; \
                             changing it reframes the offset unless you have tuned it",
                        );
                    }
                    if current.program.uses(SdfRow::Surface) {
                        self.anim_row("surface", current.periodic_surface != fresh.periodic_surface);
                        ui.horizontal(|ui| {
                            crate::option_row::label(ui, "Surface");
                            crate::option_row::fill(ui, |ui| {
                                ComboBox::from_id_salt(("sdf-surface", item.id))
                                    .selected_text(next.periodic_surface.label())
                                    .show_ui(ui, |ui| {
                                        for kind in SdfPeriodicSurface::ALL {
                                            ui.selectable_value(
                                                &mut next.periodic_surface,
                                                kind,
                                                kind.label(),
                                            );
                                        }
                                    });
                            });
                        })
                        .response
                        .on_hover_text(
                            "The periodic minimal surface: gyroid, Schwarz P or Schwarz D",
                        );
                    }
                    if current.program.uses(SdfRow::Frequency) {
                        self.anim_row("frequency", current.power != fresh.power);
                        number(
                            ui,
                            "Frequency",
                            &mut next.power,
                            operandi_core::sdf::PERIODIC_FREQUENCY_MIN
                                ..=operandi_core::sdf::PERIODIC_FREQUENCY_MAX,
                            0.05,
                            "",
                            "Surface frequency; higher repeats the pattern more often",
                        );
                    }
                    if current.program.uses(SdfRow::PlanarKind) {
                        self.anim_row("planarKind", current.planar_relief != fresh.planar_relief);
                        ui.horizontal(|ui| {
                            crate::option_row::label(ui, "Set");
                            crate::option_row::fill(ui, |ui| {
                                ComboBox::from_id_salt(("sdf-planar-kind", item.id))
                                    .selected_text(next.planar_relief.label())
                                    .show_ui(ui, |ui| {
                                        for kind in SdfPlanarRelief::ALL {
                                            ui.selectable_value(
                                                &mut next.planar_relief,
                                                kind,
                                                kind.label(),
                                            );
                                        }
                                    });
                            });
                        })
                        .response
                        .on_hover_text(
                            "The 2D escape-time set: Mandelbrot, Burning Ship, \
                             Tricorn, Celtic or Buffalo, extruded into a slab",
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
                            } else if current.program == SdfProgram::BicomplexJulia {
                                "Bicomplex constant c; the square uses all four components"
                            } else {
                                "Quaternion constant of the Julia set"
                            };
                            self.anim_row(
                                ["juliaCx", "juliaCy", "juliaCz", "juliaCw"][index],
                                current.julia_c[index] != fresh.julia_c[index],
                            );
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
                        self.anim_row("sliceW", current.slice_w() != fresh.slice_w());
                        if current.program == SdfProgram::BicomplexJulia {
                            number(
                                ui,
                                "Slice W",
                                &mut next.slice_w,
                                -2.0..=2.0,
                                0.005,
                                "",
                                "Fixed fourth coordinate of the starting point, \
                                 a 3D slice of the 4D Julia set",
                            );
                        } else {
                            number(
                                ui,
                                "Slice W",
                                &mut next.julia_c[3],
                                -2.0..=2.0,
                                0.005,
                                "",
                                "W of the 3D slice; 0 is the usual section",
                            );
                        }
                    }
                    if current.program.uses(SdfRow::FoldScale) {
                        let polyhedral = current.program == SdfProgram::Polyhedral;
                        self.anim_row("foldScale", current.fold_scale != fresh.fold_scale);
                        number(
                            ui,
                            "Fold Scale",
                            &mut next.fold_scale,
                            if polyhedral {
                                1.01..=4.0
                            } else {
                                -4.0..=4.0
                            },
                            0.05,
                            "",
                            if polyhedral {
                                "Scale step of the kaleidoscopic fold; 2 is the classic ratio"
                            } else {
                                "Mandelbox scale; at least 1 in magnitude, the classic is -1.5"
                            },
                        );
                        if current.program.uses(SdfRow::MinRadius) {
                            self.anim_row("minRadius", current.min_radius != fresh.min_radius);
                            number(
                                ui,
                                "Min Radius",
                                &mut next.min_radius,
                                0.001..=10.0,
                                0.01,
                                "",
                                "Mandelbox sphere-fold inner radius",
                            );
                        }
                        if current.program.uses(SdfRow::FixedRadius) {
                            self.anim_row("fixedRadius", current.fixed_radius != fresh.fixed_radius);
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
                        if polyhedral {
                            // The KIFS offset moves the folded point each
                            // iteration; each solid has a framing preset.
                            for (label, index) in [("Offset X", 0), ("Offset Y", 1), ("Offset Z", 2)]
                            {
                                self.anim_row(
                                    ["offsetX", "offsetY", "offsetZ"][index],
                                    current.julia_c[index] != fresh.julia_c[index],
                                );
                                number(
                                    ui,
                                    label,
                                    &mut next.julia_c[index],
                                    -4.0..=4.0,
                                    0.01,
                                    "",
                                    "Translation offset of the scale-and-fold step",
                                );
                            }
                        }
                    }
                    if current.program.uses(SdfRow::BoxLimit) {
                        self.anim_row("boxLimit", current.box_limit != fresh.box_limit);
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
                            self.anim_row(
                                ["rotationX", "rotationY", "rotationZ"][index],
                                current.rotation_axis[index] != fresh.rotation_axis[index],
                            );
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
                        self.anim_row("rotationAngle", current.rotation_angle != fresh.rotation_angle);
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
                        self.inversion_rows(ui, &mut next, &fresh);
                    }
                    if current.program.uses(SdfRow::HalfThickness) {
                        // The Koch prism's slab and the periodic surface's
                        // shell half-thickness ride the unused `julia_c[0]`
                        // (tetopath reads `juliaC.x`).
                        self.anim_row("halfThickness", current.julia_c[0] != fresh.julia_c[0]);
                        number(
                            ui,
                            "Half Thickness",
                            &mut next.julia_c[0],
                            0.001..=1.0,
                            0.01,
                            "",
                            if current.program == SdfProgram::PeriodicSurface {
                                "Half the shell's thickness; zero would be an invisible sheet"
                            } else {
                                "Half the prism's extruded depth along z"
                            },
                        );
                    }
                    if current.program.uses(SdfRow::FoldOffset) {
                        // The Menger sponge's fold period (the catalogue's
                        // "fold offset"); 2 is the classic sponge.
                        self.anim_row("foldOffset", current.menger_fold != fresh.menger_fold);
                        number(
                            ui,
                            "Fold Offset",
                            &mut next.menger_fold,
                            operandi_core::sdf::MENGER_FOLD_OFFSET_MIN
                                ..=operandi_core::sdf::MENGER_FOLD_OFFSET_MAX,
                            0.01,
                            "",
                            "Menger fold period; 2 is the classic sponge, lower widens the tunnels",
                        );
                    }
                    self.anim_row("epsilon", current.epsilon != fresh.epsilon);
                    number(
                        ui,
                        "Epsilon",
                        &mut next.epsilon,
                        1e-6..=1.0,
                        0.001,
                        " m",
                        "March stop distance in field units; scales with Field Scale and item scale",
                    );
                    self.anim_row("maxSteps", current.max_steps != fresh.max_steps);
                    count(
                        ui,
                        "Max Steps",
                        &mut next.max_steps,
                        1..=4096,
                        1.0,
                        "Most march steps per ray",
                    );
                    self.anim_row("maxDistance", current.max_distance != fresh.max_distance);
                    number(
                        ui,
                        "Max Distance",
                        &mut next.max_distance,
                        0.001..=1e6,
                        1.0,
                        " m",
                        "Longest march in field units; scales with Field Scale and item scale",
                    );
                    self.anim_row("stepScale", current.step_scale != fresh.step_scale);
                    number(
                        ui,
                        "Step Scale",
                        &mut next.step_scale,
                        0.1..=1.0,
                        0.01,
                        "",
                        "March step as a fraction of the distance estimate; lower is safer and slower",
                    );
                    self.anim_row("scale", current.scale != fresh.scale);
                    number(
                        ui,
                        "Field Scale",
                        &mut next.scale,
                        0.001..=1e6,
                        0.05,
                        "",
                        "Formula size of the field before the item's own Scale Factor; multiplies with Item Transform → Scale Factor",
                    );
                },
            );
        });
        crate::form::rows::note(ui, &effective_scale_readout(&current, &placement));
        crate::form::rows::section(ui, "Warps", false, |ui| {
            ui.gated_ui(
                crate::unavailable::unless(
                    self.editor.session.live.is_none(),
                    crate::unavailable::TOOL_ACTIVE,
                ),
                |ui| {
                    if next.warps.is_empty() {
                        crate::form::rows::note(
                            ui,
                            "No warps: the base program is unmoved. A warp deforms \
                             the query point before it, in list order.",
                        );
                    }
                    let mut remove = None;
                    let mut move_up = None;
                    let mut move_down = None;
                    for index in 0..next.warps.len() {
                        let mut warp = next.warps[index].clone();
                        let id = egui::Id::new(("sdf-warp", item.id, index));
                        crate::option_row::field_row(ui, &format!("Warp {}", index + 1), |ui| {
                            ComboBox::from_id_salt(("sdf-warp-kind", id))
                                .selected_text(warp.kind.label())
                                .show_ui(ui, |ui| {
                                    for kind in WarpKind::ALL {
                                        ui.selectable_value(&mut warp.kind, kind, kind.label());
                                    }
                                });
                        });
                        if warp.kind != next.warps[index].kind {
                            // A new kind starts from its own working defaults;
                            // a value from the old kind could make it invalid.
                            warp = SdfWarp::of_kind(warp.kind);
                        }
                        if warp.kind.uses_axis() {
                            let hint = match warp.kind {
                                WarpKind::Mirror | WarpKind::Repeat => {
                                    "The axes the field is folded or repeated on"
                                }
                                _ => "The direction the warp turns about",
                            };
                            crate::option_row::field_row(ui, "Axis", |ui| {
                                ComboBox::from_id_salt(("sdf-warp-axis", id))
                                    .selected_text(warp.axis.label())
                                    .show_ui(ui, |ui| {
                                        for axis in WarpAxis::ALL {
                                            ui.selectable_value(&mut warp.axis, axis, axis.label());
                                        }
                                    });
                            })
                            .response
                            .on_hover_text(hint);
                        }
                        match warp.kind {
                            WarpKind::Mirror => {}
                            WarpKind::Rotate => number(
                                ui,
                                "Angle",
                                &mut warp.amount,
                                -360.0..=360.0,
                                1.0,
                                "°",
                                "Rotation about the axis, in degrees",
                            ),
                            WarpKind::Scale => number(
                                ui,
                                "Factor",
                                &mut warp.amount,
                                0.01..=100.0,
                                0.01,
                                "",
                                "Point scale; greater than 1 shrinks the field, less than 1 grows it",
                            ),
                            WarpKind::BoxFold => number(
                                ui,
                                "Limit",
                                &mut warp.amount,
                                0.01..=100.0,
                                0.01,
                                "",
                                "Half-width of the box points are reflected out of",
                            ),
                            WarpKind::SphereFold => {
                                number(
                                    ui,
                                    "Min Radius",
                                    &mut warp.amount,
                                    0.001..=100.0,
                                    0.01,
                                    "",
                                    "Points inside this radius are scaled to the fixed radius",
                                );
                                number(
                                    ui,
                                    "Fixed Radius",
                                    &mut warp.amount2,
                                    0.002..=100.0,
                                    0.01,
                                    "",
                                    "Outer sphere-fold radius; greater than Min Radius",
                                );
                            }
                            WarpKind::Twist => number(
                                ui,
                                "Angle",
                                &mut warp.amount,
                                -360.0..=360.0,
                                1.0,
                                "°",
                                "Twist per unit along the axis, in degrees",
                            ),
                            WarpKind::Bend => number(
                                ui,
                                "Radius",
                                &mut warp.amount,
                                0.01..=100.0,
                                0.01,
                                "",
                                "Bend radius; smaller bends tighter",
                            ),
                            WarpKind::Repeat => number(
                                ui,
                                "Spacing",
                                &mut warp.amount,
                                0.01..=100.0,
                                0.01,
                                "",
                                "Distance between repeats on the masked axes",
                            ),
                        }
                        ui.horizontal(|ui| {
                            if ui
                                .gated(
                                    crate::unavailable::unless(
                                        index > 0,
                                        "This warp is already first",
                                    ),
                                    egui::Button::new("↑").small(),
                                )
                                .on_hover_text("Move this warp earlier")
                                .clicked()
                            {
                                move_up = Some(index);
                            }
                            if ui
                                .gated(
                                    crate::unavailable::unless(
                                        index + 1 < next.warps.len(),
                                        "This warp is already last",
                                    ),
                                    egui::Button::new("↓").small(),
                                )
                                .on_hover_text("Move this warp later")
                                .clicked()
                            {
                                move_down = Some(index);
                            }
                            if ui
                                .small_button("Remove")
                                .on_hover_text("Remove this warp")
                                .clicked()
                            {
                                remove = Some(index);
                            }
                        });
                        next.warps[index] = warp;
                    }
                    if let Some(index) = remove {
                        next.warps.remove(index);
                    } else if let Some(index) = move_up {
                        next.warps.swap(index, index - 1);
                    } else if let Some(index) = move_down {
                        next.warps.swap(index, index + 1);
                    }
                    if next.warps.len() < MAX_SDF_WARPS {
                        ui.horizontal(|ui| {
                            ui.menu_button("Add Warp ⏷", |ui| {
                                for kind in WarpKind::ALL {
                                    if ui.button(kind.label()).clicked() {
                                        next.warps.push(SdfWarp::of_kind(kind));
                                        ui.close();
                                    }
                                }
                            });
                        });
                    } else {
                        crate::form::rows::note(
                            ui,
                            &format!("At most {MAX_SDF_WARPS} warps are allowed."),
                        );
                    }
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
                    // UIC-116: the Material field's button, on the row
                    // under it. Creates the tag's group when it has none
                    // (the note says so above), then shows its nodes.
                    let tip = if !in_tree && !is_default_name(&next.material) {
                        format!(
                            "Create the Shader Tree group for '{tag}' and open its nodes \
                             in the Node View"
                        )
                    } else {
                        format!("Open '{tag}' in the Node View")
                    };
                    if crate::option_row::button(ui, "Open Shader Nodes")
                        .on_hover_text(tip)
                        .clicked()
                    {
                        self.open_sdf_material_nodes(&tag);
                    }

                    // The tag's OSL program (its source and role live on
                    // the material table entry, shared with every surface
                    // wearing the tag): tetopath's Preview compiles it
                    // (Metal path). Committed on focus loss, like the Name
                    // row.
                    let stored_osl = self
                        .editor
                        .scene
                        .material(&tag)
                        .and_then(|m| m.osl.clone())
                        .filter(|o| !o.is_empty());
                    let role_key = egui::Id::new(("sdf-osl-role", item.id, tag.clone()));
                    let shown_role = stored_osl.as_ref().map(|o| o.role).unwrap_or_else(|| {
                        ui.data(|d| d.get_temp(role_key))
                            .unwrap_or(OslRole::Surface)
                    });
                    let mut picked_role = None;
                    crate::option_row::field_row(ui, "OSL Role", |ui| {
                        ComboBox::from_id_salt(("sdf-osl-role", item.id))
                            .selected_text(shown_role.label())
                            .show_ui(ui, |ui| {
                                for role in OslRole::ALL {
                                    if ui
                                        .selectable_label(role == shown_role, role.label())
                                        .clicked()
                                    {
                                        picked_role = Some(role);
                                    }
                                }
                            });
                    })
                    .response
                    .on_hover_text(
                        "Surface and Closure bind in tetopath; Pattern is reported \
                         there and refused at plan time",
                    );
                    if let Some(role) = picked_role {
                        ui.data_mut(|d| d.insert_temp(role_key, role));
                        if let Some(osl) = &stored_osl {
                            self.set_sdf_material_osl(&tag, &osl.source, role);
                        }
                    }

                    let source_key = egui::Id::new(("sdf-osl-source", item.id, tag.clone()));
                    let shown_source = stored_osl
                        .as_ref()
                        .map(|o| o.source.clone())
                        .unwrap_or_default();
                    let mut source: String = ui
                        .data(|d| d.get_temp(source_key))
                        .unwrap_or_else(|| shown_source.clone());
                    let source_response = crate::option_row::field_row(ui, "OSL Source", |ui| {
                        ui.add(
                            TextEdit::multiline(&mut source)
                                .code_editor()
                                .desired_rows(6)
                                .desired_width(ui.available_width())
                                .hint_text("shader … (empty: no OSL program)"),
                        )
                    })
                    .inner;
                    self.text_editors.insert(source_response.id);
                    crate::numeric_tab::register(ui, &source_response, Some(&source));
                    if source_response.changed() {
                        ui.data_mut(|d| d.insert_temp(source_key, source.clone()));
                    }
                    if source_response.lost_focus() {
                        ui.data_mut(|d| d.remove::<String>(source_key));
                        if crate::numeric_tab::accepted(&source_response) && source != shown_source
                        {
                            self.set_sdf_material_osl(&tag, &source, shown_role);
                        }
                    }
                },
            );
        });
        if let Some(why) = &placement.problem {
            crate::form::rows::note(
                ui,
                &format!(
                    "This item's placement can't be rendered: {why}. tetopath's field is \
                     isotropic: it draws only with a positive uniform item scale and no \
                     rotation or shear (including on parents)."
                ),
            );
        }
        crate::form::rows::note(ui, "tetopath raymarches this item.");
        if next != current {
            for edit in changed_edits(&current, &next) {
                self.run(Command::EditSdf {
                    item: item.id,
                    edit,
                });
            }
        }
    }

    /// Open Shader Nodes (`operandi.sdfMaterial.showNodes`): make the
    /// SDF item's material tag editable and show its nodes. See
    /// `open_material_nodes` for what a tag with no Shader Tree group does.
    pub(crate) fn open_sdf_material_nodes(&mut self, material: &str) {
        self.open_material_nodes(material);
    }

    /// Store (or with an empty source, clear) the OSL program on
    /// material tag `tag`: the SDF Material section's OSL Source/Role
    /// rows. Existing parameter values stay, as in Set Material.
    pub(crate) fn set_sdf_material_osl(&mut self, tag: &str, source: &str, role: OslRole) {
        use operandi_core::shader_tree::ShaderTreeEdit;
        let parameters = self
            .editor
            .scene
            .material(tag)
            .and_then(|m| m.osl.clone())
            .map(|o| o.parameters)
            .unwrap_or_default();
        let osl = (!source.trim().is_empty()).then(|| OslShader {
            source: source.to_owned(),
            role,
            parameters,
        });
        self.run_ok(Command::ShaderTree(ShaderTreeEdit::SetMaterialOsl {
            tag: tag.to_owned(),
            osl,
        }));
    }
}

/// The row edits that turn `from` into `to`, in panel order.
fn changed_edits(
    from: &operandi_core::sdf::SdfItem,
    to: &operandi_core::sdf::SdfItem,
) -> Vec<SdfEdit> {
    let mut edits = Vec::new();
    if to.power != from.power {
        // The periodic surface stores its frequency in `power`; the edit's
        // row name follows what the panel shows.
        if to.program.uses(SdfRow::Frequency) {
            edits.push(SdfEdit::Frequency(to.power));
        } else {
            edits.push(SdfEdit::Power(to.power));
        }
    }
    if to.iterations != from.iterations {
        edits.push(SdfEdit::Iterations(to.iterations));
    }
    if to.menger_fold != from.menger_fold {
        edits.push(SdfEdit::FoldOffset(to.menger_fold));
    }
    if to.bailout != from.bailout {
        edits.push(SdfEdit::Bailout(to.bailout));
    }
    if to.variant != from.variant {
        edits.push(SdfEdit::Variant(to.variant));
    }
    if to.polyhedron != from.polyhedron {
        edits.push(SdfEdit::Polyhedron(to.polyhedron));
    }
    if to.periodic_surface != from.periodic_surface {
        edits.push(SdfEdit::Surface(to.periodic_surface));
    }
    if to.planar_relief != from.planar_relief {
        edits.push(SdfEdit::PlanarKind(to.planar_relief));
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
        } else if to.program.uses(SdfRow::HalfThickness) && to.julia_c[0] != from.julia_c[0] {
            edits.push(SdfEdit::HalfThickness(to.julia_c[0]));
        }
    }
    if to.fold_scale != from.fold_scale {
        edits.push(SdfEdit::FoldScale(to.fold_scale));
    }
    if to.slice_w != from.slice_w && to.program.uses(SdfRow::SliceW) {
        edits.push(SdfEdit::SliceW(to.slice_w));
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
    edits.extend(warp_edits(&from.warps, &to.warps));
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

/// The warp-list edits that turn `from` into `to`, in stack order. The panel
/// appends at the end, removes anywhere and moves with the arrows, so the
/// common frames are one edit; a mixed frame falls back to updates in place.
fn warp_edits(from: &[SdfWarp], to: &[SdfWarp]) -> Vec<SdfEdit> {
    let mut edits = Vec::new();
    let mut stack: Vec<SdfWarp> = from.to_vec();
    while stack.len() < to.len() {
        let index = stack.len();
        edits.push(SdfEdit::AddWarp(to[index].clone()));
        stack.push(to[index].clone());
    }
    while stack.len() > to.len() {
        let removed = (0..stack.len()).find(|&i| {
            let mut probe = stack.clone();
            probe.remove(i);
            probe == to
        });
        let index = removed.unwrap_or(stack.len() - 1);
        edits.push(SdfEdit::RemoveWarp(index));
        stack.remove(index);
    }
    for index in 0..to.len() {
        if stack[index] == to[index] {
            continue;
        }
        let moved = (index + 1..stack.len()).find(|&j| stack[j] == to[index]);
        if let Some(from) = moved {
            edits.push(SdfEdit::MoveWarp { from, to: index });
            let warp = stack.remove(from);
            stack.insert(index, warp);
        } else {
            edits.push(SdfEdit::UpdateWarp(index, to[index].clone()));
            stack[index] = to[index].clone();
        }
    }
    edits
}

impl Operandi {
    /// The Kleinian/Apollonian rows (inversion, similarity, offset, clamp),
    /// each a channel with its UIC-112 light.
    fn inversion_rows(&self, ui: &mut Ui, next: &mut SdfItem, fresh: &SdfItem) {
        self.anim_row(
            "inversionRadius",
            next.inversion_radius != fresh.inversion_radius,
        );
        number(
            ui,
            "Inversion Radius",
            &mut next.inversion_radius,
            0.001..=10.0,
            0.01,
            "",
            "Radius of the sphere the limit set inverts in",
        );
        self.anim_row(
            "similarityScale",
            next.similarity_scale != fresh.similarity_scale,
        );
        number(
            ui,
            "Similarity Scale",
            &mut next.similarity_scale,
            0.001..=10.0,
            0.01,
            "",
            "Scale of the similarity step; 2 is the classic Kleinian and Apollonian value",
        );
        for (label, index) in [("Offset X", 0), ("Offset Y", 1), ("Offset Z", 2)] {
            self.anim_row(
                ["offsetX", "offsetY", "offsetZ"][index],
                next.julia_c[index] != fresh.julia_c[index],
            );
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
        self.anim_row("minRadius", next.min_radius != fresh.min_radius);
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
}

/// SDF-SC-3: the read-only line under the shape section. Names both scale
/// controls, their product and the resulting world bounds; a refused
/// placement says why the effective scale is unavailable instead of
/// showing a fallback number as if it rendered.
fn effective_scale_readout(current: &SdfItem, placement: &SdfWorldPlacement) -> String {
    if let Some(why) = &placement.problem {
        return format!("Effective world scale unavailable: {why}.");
    }
    let extent = placement.bounds_max - placement.bounds_min;
    let n = crate::window_layout::workspace::number_text;
    format!(
        "Effective scale {} = Field Scale {} × item scale {}. World bounds: {} × {} × {}.",
        n(placement.field_scale, ""),
        n(current.scale, ""),
        n(placement.item_scale, ""),
        n(extent.x, " m"),
        n(extent.y, " m"),
        n(extent.z, " m"),
    )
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
    fn warp_edits_add_remove_move_and_update_one_step_each() {
        let mirror = SdfWarp::of_kind(WarpKind::Mirror);
        let twist = SdfWarp::of_kind(WarpKind::Twist);
        let rotate = SdfWarp {
            kind: WarpKind::Rotate,
            axis: WarpAxis::Y,
            amount: 90.0,
            amount2: 0.0,
        };

        let from: Vec<SdfWarp> = Vec::new();
        assert_eq!(
            warp_edits(&from, std::slice::from_ref(&mirror)),
            [SdfEdit::AddWarp(mirror.clone())]
        );
        assert_eq!(
            warp_edits(
                std::slice::from_ref(&mirror),
                &[mirror.clone(), twist.clone()]
            ),
            [SdfEdit::AddWarp(twist.clone())]
        );
        assert_eq!(
            warp_edits(
                &[mirror.clone(), twist.clone()],
                std::slice::from_ref(&twist)
            ),
            [SdfEdit::RemoveWarp(0)]
        );
        assert_eq!(
            warp_edits(
                &[mirror.clone(), twist.clone()],
                &[twist.clone(), mirror.clone()]
            ),
            [SdfEdit::MoveWarp { from: 1, to: 0 }]
        );
        assert_eq!(
            warp_edits(
                &[mirror.clone(), twist.clone()],
                &[mirror.clone(), rotate.clone()]
            ),
            [SdfEdit::UpdateWarp(1, rotate.clone())]
        );
        assert!(
            warp_edits(std::slice::from_ref(&mirror), std::slice::from_ref(&mirror)).is_empty()
        );

        // The edits apply cleanly in order, so the panel and the core agree.
        let mut sdf = SdfItem::default();
        for edit in warp_edits(&[], &[mirror.clone(), twist.clone()]) {
            sdf.apply(&edit).unwrap();
        }
        for edit in warp_edits(&[mirror, twist], std::slice::from_ref(&rotate)) {
            sdf.apply(&edit).unwrap();
        }
        assert_eq!(sdf.warps, [rotate]);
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

    #[test]
    fn changed_edits_names_the_polyhedron_before_a_tuned_offset() {
        let from = SdfItem::for_program(SdfProgram::Polyhedral);
        let mut to = from.clone();
        to.polyhedron = SdfPolyhedron::Icosahedron;
        // Only the solid changed, so the core snaps the offset to its preset.
        assert_eq!(
            changed_edits(&from, &to),
            [SdfEdit::Polyhedron(SdfPolyhedron::Icosahedron)]
        );
        // A tuned offset and scale in the same frame follow the solid edit.
        to.julia_c = [0.1, 0.2, 0.3, 0.0];
        to.fold_scale = 2.5;
        assert_eq!(
            changed_edits(&from, &to),
            [
                SdfEdit::Polyhedron(SdfPolyhedron::Icosahedron),
                SdfEdit::Offset([0.1, 0.2, 0.3]),
                SdfEdit::FoldScale(2.5),
            ]
        );
    }

    #[test]
    fn changed_edits_names_the_menger_fold_offset() {
        let from = SdfItem::for_program(SdfProgram::MengerSponge);
        let mut to = from.clone();
        to.menger_fold = 1.8;
        to.iterations = 6;
        assert_eq!(
            changed_edits(&from, &to),
            [SdfEdit::Iterations(6), SdfEdit::FoldOffset(1.8)]
        );
    }

    #[test]
    fn changed_edits_names_the_koch_half_thickness() {
        let from = SdfItem::for_program(SdfProgram::Koch);
        let mut to = from.clone();
        to.julia_c[0] = 0.35;
        to.iterations = 14;
        assert_eq!(
            changed_edits(&from, &to),
            [SdfEdit::Iterations(14), SdfEdit::HalfThickness(0.35)]
        );
        // Bounds changes still land as their own rows.
        to.bounds_max = [0.5, 0.5, 0.4];
        assert_eq!(
            changed_edits(&from, &to),
            [
                SdfEdit::Iterations(14),
                SdfEdit::HalfThickness(0.35),
                SdfEdit::BoundsMax([0.5, 0.5, 0.4]),
            ]
        );
    }

    /// UIC-112: the SDF shape rows are animation channels with status
    /// lights like the Item Transform rows, and clicking a light keys it.
    #[test]
    fn sdf_shape_rows_key_like_item_transform_rows() {
        use operandi_core::animation::ChannelKey;
        let mut a = Operandi::empty();
        let id = a.editor.scene.add_menger_sponge(None).unwrap();
        a.editor.scene.selection.item = Some(id);
        a.run(Command::Mode(Mode::Item));
        // The panel's rows for this program (Iterations, Fold Offset and the
        // always-shown tail) each stand for a channel of the selected item.
        for name in [
            "iterations",
            "foldOffset",
            "epsilon",
            "maxSteps",
            "maxDistance",
            "stepScale",
            "scale",
        ] {
            let key = ChannelKey::new(id, name);
            assert!(
                a.row_light(std::slice::from_ref(&key)).is_some(),
                "{name} has no status light"
            );
            assert_eq!(
                a.row_channels(name),
                [ChannelKey::new(id, name)],
                "{name} is not keyable"
            );
        }
        // The light click's line keys the channel at the current time.
        let key = ChannelKey::new(id, "foldOffset");
        assert!(!a.editor.scene.animation.is_animated(&key));
        a.execute(&format!("operandi.key.toggle channels:{id}:foldOffset"));
        assert!(a.editor.scene.animation.is_animated(&key));
        assert_eq!(
            operandi_core::channel_state::state(&a.editor.scene, &key, a.editor.key_time()),
            operandi_core::channel_state::ChannelState::Key
        );
    }

    #[test]
    fn open_shader_nodes_creates_the_group_and_opens_it() {
        let mut a = Operandi::empty();
        let id = a
            .editor
            .scene
            .add_sdf(SdfProgram::Quaternion, None)
            .unwrap();
        a.editor
            .scene
            .item_mut(id)
            .unwrap()
            .sdf
            .as_mut()
            .unwrap()
            .material = "test".into();
        assert!(
            a.editor
                .scene
                .shader_tree
                .material_for_tag("test")
                .is_none()
        );
        a.execute(&format!("operandi.sdfMaterial.showNodes item:{id}"));
        assert!(
            a.status.starts_with("Created material 'test'"),
            "{}",
            a.status
        );
        let material = a.editor.scene.shader_tree.material_for_tag("test").unwrap();
        assert_eq!(a.shading.selected, [material]);
        let group = a.graph_window.group.expect("the node view's group");
        assert_eq!(
            a.editor.scene.shader_tree.get(material).unwrap().parent,
            Some(group)
        );
        assert!(a.graph_window.reveal, "the Node View is brought forward");
        assert!(
            a.graph_window.reveal_shader_tree,
            "the Shader Tree is brought forward"
        );
        // Again: the same group and material, nothing new created.
        a.execute(&format!("operandi.sdfMaterial.showNodes item:{id}"));
        assert!(a.status.starts_with("Showing 'test'"), "{}", a.status);
        assert_eq!(
            a.editor.scene.shader_tree.material_for_tag("test"),
            Some(material)
        );
        // The one creation step undoes cleanly.
        a.editor.dispatch(Command::Undo).unwrap();
        assert!(
            a.editor
                .scene
                .shader_tree
                .material_for_tag("test")
                .is_none()
        );
    }

    /// M (Set Material) on a selected SDF item opens the dialog for its
    /// tag (it used to refuse: "Select a visible mesh"), and assigning
    /// names the SDF's material for the Node View to edit.
    #[test]
    fn set_material_on_a_selected_sdf_item_tags_it() {
        let mut a = Operandi::empty();
        let id = a
            .editor
            .scene
            .add_sdf(SdfProgram::Quaternion, None)
            .unwrap();
        a.editor.scene.select_item(Some(id));
        a.open_set_material();
        assert!(a.set_material.is_some(), "{}", a.status);
        a.set_material = None;
        assert!(a.assign_material("Paint".into(), None), "{}", a.status);
        assert_eq!(
            a.editor
                .scene
                .item(id)
                .unwrap()
                .sdf
                .as_ref()
                .unwrap()
                .material,
            "Paint"
        );
        assert!(
            a.editor
                .scene
                .shader_tree
                .material_for_tag("Paint")
                .is_some(),
            "the tag's group exists for the Node View"
        );
        a.execute("undo");
        assert_eq!(
            a.editor
                .scene
                .item(id)
                .unwrap()
                .sdf
                .as_ref()
                .unwrap()
                .material,
            ""
        );
    }

    #[test]
    fn sdf_osl_rows_store_and_clear_the_tag_program() {
        let mut a = Operandi::empty();
        let id = a
            .editor
            .scene
            .add_sdf(SdfProgram::BurningShip, None)
            .unwrap();
        a.editor
            .scene
            .item_mut(id)
            .unwrap()
            .sdf
            .as_mut()
            .unwrap()
            .material = "test".into();
        // Assign: the program lands on the tag's table entry.
        a.set_sdf_material_osl(
            "test",
            "shader j(output color albedo = 0) { albedo = color(0.9, 0.5, 0.1); }",
            OslRole::Surface,
        );
        let osl = a
            .editor
            .scene
            .material("test")
            .and_then(|m| m.osl.clone())
            .expect("the tag's OSL program");
        assert_eq!(osl.role, OslRole::Surface);
        assert!(osl.source.contains("shader j"), "{}", osl.source);
        // Role change keeps the source.
        a.set_sdf_material_osl("test", &osl.source, OslRole::Closure);
        let osl = a
            .editor
            .scene
            .material("test")
            .unwrap()
            .osl
            .clone()
            .unwrap();
        assert_eq!(osl.role, OslRole::Closure);
        // Clearing the source removes the program (one step back: undo).
        a.set_sdf_material_osl("test", "  \n", OslRole::Surface);
        assert_eq!(a.editor.scene.material("test").unwrap().osl, None);
        a.editor.dispatch(Command::Undo).unwrap();
        assert_eq!(
            a.editor
                .scene
                .material("test")
                .unwrap()
                .osl
                .clone()
                .unwrap()
                .role,
            OslRole::Closure
        );
    }

    #[test]
    fn open_shader_nodes_on_the_default_material_selects_the_base_material() {
        let mut a = Operandi::empty();
        let id = a
            .editor
            .scene
            .add_sdf(SdfProgram::Quaternion, None)
            .unwrap();
        a.execute(&format!("operandi.sdfMaterial.showNodes item:{id}"));
        assert!(a.status.starts_with("The Default material"), "{}", a.status);
        let base = a.editor.scene.shader_tree.material_for_tag("").unwrap();
        assert_eq!(a.shading.selected, [base]);
        assert!(a.graph_window.group.is_none(), "no group to show as nodes");
    }

    /// The Shader Tree's Shader Nodes button: with no tag named, a mesh
    /// item's own polygon material is the target (as an SDF item's tag is),
    /// so the same front door works for both kinds of surface.
    #[test]
    fn shader_nodes_button_opens_a_polygon_tags_nodes() {
        let mut a = Operandi::empty();
        a.editor.scene.new_mesh().unwrap();
        let id = a.editor.scene.selection.item.unwrap();
        let item = a.editor.scene.item_mut(id).unwrap();
        item.mesh = operandi_core::Mesh::box_mesh(glam::DVec3::ZERO, glam::DVec3::ONE, 0)
            .unwrap()
            .into();
        for face in &mut item.mesh.faces {
            face.material = "poly".into();
        }
        assert!(
            a.editor
                .scene
                .shader_tree
                .material_for_tag("poly")
                .is_none()
        );
        a.execute("operandi.material.showNodes");
        assert!(
            a.status.starts_with("Created material 'poly'"),
            "{}",
            a.status
        );
        let material = a
            .editor
            .scene
            .shader_tree
            .material_for_tag("poly")
            .expect("the tag's material");
        assert_eq!(a.shading.selected, [material]);
        assert_eq!(
            a.editor.scene.shader_tree.get(material).unwrap().parent,
            a.graph_window.group
        );
        assert!(a.graph_window.reveal, "the Node View is brought forward");
        // Naming the tag does the same and finds the existing group.
        a.execute("operandi.material.showNodes tag:poly");
        assert!(a.status.starts_with("Showing 'poly'"), "{}", a.status);
    }

    /// SDF-SC-3: the read-only readout names Field Scale, item scale, their
    /// effective product and the world bounds; refused placements state why.
    #[test]
    fn the_effective_scale_readout_shows_both_scales_and_world_bounds() {
        let sdf = SdfItem {
            scale: 2.0,
            ..Default::default()
        };
        let placement = sdf.world_placement(glam::DMat4::from_scale(glam::DVec3::splat(3.0)));
        let text = effective_scale_readout(&sdf, &placement);
        assert!(text.contains("Effective scale 6"), "{text}");
        assert!(text.contains("Field Scale 2"), "{text}");
        assert!(text.contains("item scale 3"), "{text}");
        assert!(text.contains("World bounds: 18"), "{text}");

        let transform = operandi_core::scene::Transform {
            rotation: glam::DVec3::new(0.0, 0.3, 0.0),
            ..Default::default()
        };
        let refused = sdf.world_placement(transform.matrix());
        let text = effective_scale_readout(&sdf, &refused);
        assert!(text.contains("unavailable"), "{text}");
        assert!(text.contains("rotation"), "{text}");
    }
}
