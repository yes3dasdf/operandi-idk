//! SDF channels for `item.channel`: the shape rows a script or
//! the Properties tab sets, and the animation system keys. Names mirror
//! tetopath's `PlanSdf` fields; units are Operandi's (lengths in metres).
//!
//! The bounds are not channels: they are a pair of corners, not one
//! scalar, and live on the SDF tab's Bounds rows. Every setter validates
//! the whole item, so a value outside tetopath's plan ranges is refused
//! rather than rendered differently.

use crate::Command;
use crate::Scene;
use crate::channels::{Channel, ChannelType, ChannelValue, Result, Target};
use crate::sdf::{SdfEdit, SdfItem, SdfPeriodicSurface, SdfPlanarRelief, SdfPolyhedron, SdfRow};

fn sdf(scene: &Scene, target: Target) -> Option<&SdfItem> {
    match target {
        Target::Item(id) => scene.item(id)?.sdf.as_ref(),
        _ => None,
    }
}

fn is_sdf(scene: &Scene, target: Target) -> bool {
    sdf(scene, target).is_some()
}

macro_rules! row_applies {
    ($name:ident, $row:ident) => {
        fn $name(scene: &Scene, target: Target) -> bool {
            sdf(scene, target).is_some_and(|s| s.program.uses(SdfRow::$row))
        }
    };
}

row_applies!(has_power, Power);
row_applies!(has_bailout, Bailout);
row_applies!(has_julia_c, JuliaC);
row_applies!(has_slice_w, SliceW);
row_applies!(has_polyhedron, Polyhedron);
row_applies!(has_surface, Surface);
row_applies!(has_planar_kind, PlanarKind);
row_applies!(has_frequency, Frequency);
row_applies!(has_fold_scale, FoldScale);
row_applies!(has_min_radius, MinRadius);
row_applies!(has_fixed_radius, FixedRadius);
row_applies!(has_box_limit, BoxLimit);
row_applies!(has_rotation_axis, RotationAxis);
row_applies!(has_rotation_angle, RotationAngle);
row_applies!(has_inversion_radius, InversionRadius);
row_applies!(has_similarity_scale, SimilarityScale);
row_applies!(has_offset, Offset);
row_applies!(has_half_thickness, HalfThickness);
row_applies!(has_fold_offset, FoldOffset);
row_applies!(has_step_scale, StepScale);

fn edit(target: Target, edit: SdfEdit) -> Result<Command> {
    match target {
        Target::Item(item) => Ok(Command::EditSdf { item, edit }),
        _ => Err("Not an SDF item".into()),
    }
}

fn float(v: ChannelValue) -> Result<f64> {
    match v {
        ChannelValue::Float(f) => Ok(f),
        ChannelValue::Int(n) => Ok(n as f64),
        _ => Err("Expected a number".into()),
    }
}

fn count(v: ChannelValue) -> Result<u32> {
    let n = match v {
        ChannelValue::Int(n) => n,
        ChannelValue::Float(f) if f.fract() == 0.0 => f as i64,
        _ => return Err("Expected a whole number".into()),
    };
    u32::try_from(n).map_err(|_| "Expected a whole number from 0 up".into())
}

fn text(v: ChannelValue) -> Result<String> {
    match v {
        ChannelValue::Text(text) => Ok(text),
        _ => Err("Expected text".into()),
    }
}

macro_rules! sdf_channel {
    ($name:literal, $ty:ident, $applies:ident, |$s:ident| $get:expr, |$v:ident| $edit:expr) => {
        Channel {
            name: $name,
            ty: ChannelType::$ty,
            applies: $applies,
            get: |s, t| sdf(s, t).map(|$s| ChannelValue::Float($get)),
            set: |_, t, v| {
                let $v = float(v)?;
                edit(t, $edit)
            },
        }
    };
}

macro_rules! sdf_count_channel {
    ($name:literal, |$s:ident| $get:expr, |$v:ident| $edit:expr) => {
        Channel {
            name: $name,
            ty: ChannelType::Int,
            applies: is_sdf,
            get: |s, t| sdf(s, t).map(|$s| ChannelValue::Int($get as i64)),
            set: |_, t, v| {
                let $v = count(v)?;
                edit(t, $edit)
            },
        }
    };
}

macro_rules! julia_c_channel {
    ($name:literal, $index:expr) => {
        Channel {
            name: $name,
            ty: ChannelType::Float,
            applies: has_julia_c,
            get: |s, t| sdf(s, t).map(|s| ChannelValue::Float(s.julia_c[$index])),
            set: |scene, t, v| {
                let value = float(v)?;
                let Some(current) = sdf(scene, t) else {
                    return Err("Not an SDF item".into());
                };
                let mut c = current.julia_c;
                c[$index] = value;
                edit(t, SdfEdit::JuliaC(c))
            },
        }
    };
}

macro_rules! offset_channel {
    ($name:literal, $index:expr) => {
        Channel {
            name: $name,
            ty: ChannelType::Float,
            applies: has_offset,
            get: |s, t| sdf(s, t).map(|s| ChannelValue::Float(s.julia_c[$index])),
            set: |scene, t, v| {
                let value = float(v)?;
                let Some(current) = sdf(scene, t) else {
                    return Err("Not an SDF item".into());
                };
                let mut offset = [current.julia_c[0], current.julia_c[1], current.julia_c[2]];
                offset[$index] = value;
                edit(t, SdfEdit::Offset(offset))
            },
        }
    };
}

macro_rules! rotation_axis_channel {
    ($name:literal, $index:expr) => {
        Channel {
            name: $name,
            ty: ChannelType::Float,
            applies: has_rotation_axis,
            get: |s, t| sdf(s, t).map(|s| ChannelValue::Float(s.rotation_axis[$index])),
            set: |scene, t, v| {
                let value = float(v)?;
                let Some(current) = sdf(scene, t) else {
                    return Err("Not an SDF item".into());
                };
                let mut axis = current.rotation_axis;
                axis[$index] = value;
                edit(t, SdfEdit::RotationAxis(axis))
            },
        }
    };
}

/// SDF item channels.
pub static SDF: &[Channel] = &[
    sdf_channel!("power", Float, has_power, |s| s.power, |v| {
        SdfEdit::Power(v)
    }),
    sdf_count_channel!("iterations", |s| s.iterations, |v| SdfEdit::Iterations(v)),
    sdf_channel!("bailout", Float, has_bailout, |s| s.bailout, |v| {
        SdfEdit::Bailout(v)
    }),
    julia_c_channel!("juliaCx", 0),
    julia_c_channel!("juliaCy", 1),
    julia_c_channel!("juliaCz", 2),
    julia_c_channel!("juliaCw", 3),
    Channel {
        name: "sliceW",
        ty: ChannelType::Float,
        applies: has_slice_w,
        get: |s, t| sdf(s, t).map(|s| ChannelValue::Float(s.slice_w())),
        set: |_scene, t, v| {
            let value = float(v)?;
            edit(t, SdfEdit::SliceW(value))
        },
    },
    Channel {
        name: "polyhedron",
        ty: ChannelType::Int,
        applies: has_polyhedron,
        get: |s, t| sdf(s, t).map(|s| ChannelValue::Int(s.polyhedron.tetopath_number() as i64)),
        set: |_scene, t, v| {
            let index = count(v)? as usize;
            let solid = SdfPolyhedron::ALL
                .get(index)
                .copied()
                .ok_or("Expected a polyhedron 0..3")?;
            edit(t, SdfEdit::Polyhedron(solid))
        },
    },
    Channel {
        name: "surface",
        ty: ChannelType::Int,
        applies: has_surface,
        get: |s, t| {
            sdf(s, t).map(|s| ChannelValue::Int(s.periodic_surface.tetopath_number() as i64))
        },
        set: |_scene, t, v| {
            let index = count(v)? as usize;
            let kind = SdfPeriodicSurface::ALL
                .get(index)
                .copied()
                .ok_or("Expected a surface 0..2 (gyroid, Schwarz P, Schwarz D)")?;
            edit(t, SdfEdit::Surface(kind))
        },
    },
    // The periodic surface stores its frequency in `power`; the channel name
    // says what the row means so a script does not have to know the slot.
    sdf_channel!("frequency", Float, has_frequency, |s| s.power, |v| {
        SdfEdit::Frequency(v)
    }),
    Channel {
        name: "planarKind",
        ty: ChannelType::Int,
        applies: has_planar_kind,
        get: |s, t| sdf(s, t).map(|s| ChannelValue::Int(s.planar_relief.tetopath_number() as i64)),
        set: |_scene, t, v| {
            let index = count(v)? as usize;
            let kind = SdfPlanarRelief::ALL.get(index).copied().ok_or(
                "Expected a planar set 0..4 (Mandelbrot, Burning Ship, Tricorn, Celtic, Buffalo)",
            )?;
            edit(t, SdfEdit::PlanarKind(kind))
        },
    },
    sdf_channel!("foldScale", Float, has_fold_scale, |s| s.fold_scale, |v| {
        SdfEdit::FoldScale(v)
    }),
    sdf_channel!("minRadius", Float, has_min_radius, |s| s.min_radius, |v| {
        SdfEdit::MinRadius(v)
    }),
    sdf_channel!(
        "fixedRadius",
        Float,
        has_fixed_radius,
        |s| s.fixed_radius,
        |v| SdfEdit::FixedRadius(v)
    ),
    sdf_channel!("boxLimit", Float, has_box_limit, |s| s.box_limit, |v| {
        SdfEdit::BoxLimit(v)
    }),
    rotation_axis_channel!("rotationX", 0),
    rotation_axis_channel!("rotationY", 1),
    rotation_axis_channel!("rotationZ", 2),
    sdf_channel!(
        "rotationAngle",
        Float,
        has_rotation_angle,
        |s| s.rotation_angle,
        |v| SdfEdit::RotationAngle(v)
    ),
    sdf_channel!(
        "inversionRadius",
        Float,
        has_inversion_radius,
        |s| s.inversion_radius,
        |v| SdfEdit::InversionRadius(v)
    ),
    sdf_channel!(
        "similarityScale",
        Float,
        has_similarity_scale,
        |s| s.similarity_scale,
        |v| SdfEdit::SimilarityScale(v)
    ),
    offset_channel!("offsetX", 0),
    offset_channel!("offsetY", 1),
    offset_channel!("offsetZ", 2),
    // The Koch prism keeps its slab half-thickness in the unused
    // `julia_c[0]`, so the channel reads and writes that slot.
    sdf_channel!(
        "halfThickness",
        Float,
        has_half_thickness,
        |s| s.julia_c[0],
        |v| SdfEdit::HalfThickness(v)
    ),
    // The Menger sponge's fold period (the catalogue's "fold offset") is an
    // item field; the plan carries it in the unused `julia_c[0]`.
    sdf_channel!(
        "foldOffset",
        Float,
        has_fold_offset,
        |s| s.menger_fold,
        |v| SdfEdit::FoldOffset(v)
    ),
    sdf_channel!("epsilon", Distance, is_sdf, |s| s.epsilon, |v| {
        SdfEdit::Epsilon(v)
    }),
    sdf_count_channel!("maxSteps", |s| s.max_steps, |v| SdfEdit::MaxSteps(v)),
    sdf_channel!("maxDistance", Distance, is_sdf, |s| s.max_distance, |v| {
        SdfEdit::MaxDistance(v)
    }),
    sdf_channel!("stepScale", Float, has_step_scale, |s| s.step_scale, |v| {
        SdfEdit::StepScale(v)
    }),
    sdf_channel!("scale", Distance, is_sdf, |s| s.scale, |v| {
        SdfEdit::Scale(v)
    }),
    Channel {
        name: "material",
        ty: ChannelType::Text,
        applies: is_sdf,
        get: |s, t| sdf(s, t).map(|s| ChannelValue::Text(s.material.clone())),
        set: |_, t, v| edit(t, SdfEdit::Material(text(v)?)),
    },
];

#[cfg(test)]
mod tests {
    use super::*;
    use crate::channels;

    #[test]
    fn channels_read_and_set_a_mandelbulb_only() {
        let mut scene = Scene::default();
        let bulb = scene.add_mandelbulb(None).unwrap();
        scene.new_mesh().unwrap();
        let mesh = scene.items.last().unwrap().id;
        let target = Target::Item(bulb);
        assert_eq!(channels::get(&scene, target, "power").unwrap(), "8");
        assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "10");
        assert_eq!(channels::get(&scene, target, "stepScale").unwrap(), "0.9");
        assert_eq!(channels::get(&scene, target, "scale").unwrap(), "1");
        assert!(!is_sdf(&scene, Target::Item(mesh)));
        assert!(channels::get(&scene, Target::Item(mesh), "power").is_err());
    }

    #[test]
    fn a_menger_has_no_power_or_bailout_channel() {
        let mut scene = Scene::default();
        let sponge = scene.add_menger_sponge(None).unwrap();
        let target = Target::Item(sponge);
        assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "5");
        assert_eq!(channels::get(&scene, target, "foldOffset").unwrap(), "2");
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "bailout").is_err());
        assert!(channels::command_for(&scene, target, "power", "4").is_err());
        assert!(channels::command_for(&scene, target, "iterations", "6").is_ok());
        assert!(channels::command_for(&scene, target, "foldOffset", "1.8").is_ok());
        // The channel builds a command; the item's apply is where the range
        // is enforced.
        let mut item = scene.item(sponge).unwrap().sdf.clone().unwrap();
        item.apply(&SdfEdit::FoldOffset(1.8)).unwrap();
        assert_eq!(item.menger_fold, 1.8);
        assert!(item.apply(&SdfEdit::FoldOffset(1.5)).is_err());
        assert!(item.apply(&SdfEdit::FoldOffset(2.5)).is_err());
    }

    #[test]
    fn a_sierpinski_exposes_iterations_but_no_escape_or_fold_rows() {
        let mut scene = Scene::default();
        let tetra = scene.add_sierpinski(None).unwrap();
        let target = Target::Item(tetra);
        assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "12");
        assert_eq!(channels::get(&scene, target, "scale").unwrap(), "1");
        assert!(channels::command_for(&scene, target, "iterations", "14").is_ok());
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "bailout").is_err());
        assert!(channels::get(&scene, target, "foldScale").is_err());
    }

    #[test]
    fn the_new_escape_programs_expose_their_rows() {
        let mut scene = Scene::default();
        let bulb_julia = scene.add_bulb_julia(None).unwrap();
        let target = Target::Item(bulb_julia);
        assert_eq!(channels::get(&scene, target, "power").unwrap(), "8");
        assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "10");
        assert_eq!(channels::get(&scene, target, "juliaCx").unwrap(), "-0.2");
        assert!(channels::command_for(&scene, target, "juliaCy", "0.2").is_ok());
        assert!(channels::get(&scene, target, "foldScale").is_err());

        for add in [
            Scene::add_burning_ship,
            Scene::add_mandelbar,
            Scene::add_celtic,
        ] {
            let id = add(&mut scene, None).unwrap();
            let target = Target::Item(id);
            assert_eq!(channels::get(&scene, target, "power").unwrap(), "2");
            assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "12");
            assert_eq!(channels::get(&scene, target, "bailout").unwrap(), "2");
            assert!(channels::get(&scene, target, "juliaCx").is_err());
            assert!(channels::get(&scene, target, "foldScale").is_err());
        }

        let bicomplex = scene.add_bicomplex(None).unwrap();
        let target = Target::Item(bicomplex);
        assert_eq!(channels::get(&scene, target, "sliceW").unwrap(), "0.1");
        assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "12");
        assert!(channels::command_for(&scene, target, "sliceW", "0.3").is_ok());
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "juliaCx").is_err());
    }

    #[test]
    fn a_julia_exposes_its_constant_and_a_mandelbox_its_folds() {
        let mut scene = Scene::default();
        let julia = scene.add_julia(None).unwrap();
        let target = Target::Item(julia);
        assert_eq!(channels::get(&scene, target, "juliaCw").unwrap(), "0.2");
        assert!(channels::command_for(&scene, target, "juliaCx", "0.1").is_ok());
        assert!(channels::get(&scene, target, "foldScale").is_err());

        let mandelbox = scene.add_mandelbox(None).unwrap();
        let target = Target::Item(mandelbox);
        assert_eq!(channels::get(&scene, target, "foldScale").unwrap(), "-1.5");
        assert_eq!(channels::get(&scene, target, "minRadius").unwrap(), "0.5");
        assert_eq!(channels::get(&scene, target, "fixedRadius").unwrap(), "1");
        assert_eq!(channels::get(&scene, target, "boxLimit").unwrap(), "1");
        assert_eq!(channels::get(&scene, target, "rotationX").unwrap(), "0");
        assert_eq!(channels::get(&scene, target, "rotationY").unwrap(), "0");
        assert_eq!(channels::get(&scene, target, "rotationZ").unwrap(), "1");
        assert_eq!(channels::get(&scene, target, "rotationAngle").unwrap(), "0");
        assert!(channels::command_for(&scene, target, "boxLimit", "0.8").is_ok());
        assert!(channels::command_for(&scene, target, "rotationX", "1").is_ok());
        assert!(channels::command_for(&scene, target, "rotationAngle", "45").is_ok());
        // Variant is a discrete choice row, not a keyable channel.
        assert!(channels::get(&scene, target, "variant").is_err());
        assert!(channels::get(&scene, target, "juliaCx").is_err());

        let julia = scene.add_julia(None).unwrap();
        let target = Target::Item(julia);
        assert!(channels::get(&scene, target, "boxLimit").is_err());
        assert!(channels::get(&scene, target, "rotationX").is_err());
        assert!(channels::get(&scene, target, "rotationAngle").is_err());
    }

    #[test]
    fn a_quaternion_exposes_its_slice_and_refuses_julia_rows() {
        let mut scene = Scene::default();
        let quat = scene.add_quaternion(None).unwrap();
        let target = Target::Item(quat);
        assert_eq!(channels::get(&scene, target, "sliceW").unwrap(), "0");
        assert!(channels::command_for(&scene, target, "sliceW", "0.3").is_ok());
        assert!(channels::get(&scene, target, "juliaCx").is_err());
        assert!(channels::get(&scene, target, "foldScale").is_err());
        assert_eq!(channels::get(&scene, target, "power").unwrap(), "2");
    }

    #[test]
    fn a_bicomplex_julia_exposes_its_constant_and_its_own_slice() {
        let mut scene = Scene::default();
        let id = scene.add_bicomplex_julia(None).unwrap();
        let target = Target::Item(id);
        // The constant's four parts and the separate slice are all visible.
        assert_eq!(channels::get(&scene, target, "juliaCx").unwrap(), "0");
        assert_eq!(channels::get(&scene, target, "juliaCy").unwrap(), "0.4");
        assert_eq!(channels::get(&scene, target, "juliaCz").unwrap(), "0");
        assert_eq!(channels::get(&scene, target, "juliaCw").unwrap(), "0");
        assert_eq!(channels::get(&scene, target, "sliceW").unwrap(), "0.1");
        assert!(channels::command_for(&scene, target, "sliceW", "0.3").is_ok());
        assert!(channels::command_for(&scene, target, "juliaCw", "0.25").is_ok());
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "fixedRadius").is_err());
    }

    #[test]
    fn a_material_tag_is_a_text_channel_on_every_program() {
        let mut scene = Scene::default();
        let bulb = scene.add_mandelbulb(None).unwrap();
        let target = Target::Item(bulb);
        assert_eq!(channels::get(&scene, target, "material").unwrap(), "");

        let Command::EditSdf { edit, .. } =
            channels::command_for(&scene, target, "material", "Wax").unwrap()
        else {
            panic!("expected EditSdf");
        };
        let mut sdf = scene.item(bulb).unwrap().sdf.clone().unwrap();
        sdf.apply(&edit).unwrap();
        assert_eq!(sdf.material, "Wax");

        // `Default` is the empty tag, and an empty value round-trips.
        let Command::EditSdf { edit, .. } =
            channels::command_for(&scene, target, "material", "Default").unwrap()
        else {
            panic!("expected EditSdf");
        };
        sdf.apply(&edit).unwrap();
        assert_eq!(sdf.material, "");

        // The channel needs a text value, and a non-SDF item has none.
        scene.new_mesh().unwrap();
        let mesh = scene.items.last().unwrap().id;
        assert!(channels::get(&scene, Target::Item(mesh), "material").is_err());
    }

    #[test]
    fn a_kleinian_exposes_its_inversion_similarity_and_offset() {
        let mut scene = Scene::default();
        let kleinian = scene.add_kleinian(None).unwrap();
        let target = Target::Item(kleinian);
        assert_eq!(
            channels::get(&scene, target, "inversionRadius").unwrap(),
            "1"
        );
        assert_eq!(
            channels::get(&scene, target, "similarityScale").unwrap(),
            "2"
        );
        assert_eq!(channels::get(&scene, target, "offsetX").unwrap(), "0.5");
        assert_eq!(channels::get(&scene, target, "offsetY").unwrap(), "0.5");
        assert_eq!(channels::get(&scene, target, "offsetZ").unwrap(), "0.5");
        assert_eq!(channels::get(&scene, target, "minRadius").unwrap(), "0.01");
        assert!(channels::command_for(&scene, target, "inversionRadius", "1.2").is_ok());
        assert!(channels::command_for(&scene, target, "similarityScale", "2.5").is_ok());
        assert!(channels::command_for(&scene, target, "offsetX", "0.2").is_ok());
        // Rows the program does not use stay refused.
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "bailout").is_err());
        assert!(channels::get(&scene, target, "foldScale").is_err());
        assert!(channels::get(&scene, target, "fixedRadius").is_err());
        assert!(channels::get(&scene, target, "juliaCx").is_err());
    }

    #[test]
    fn an_apollonian_exposes_its_inversion_similarity_and_offset() {
        let mut scene = Scene::default();
        let apollonian = scene.add_apollonian(None).unwrap();
        let target = Target::Item(apollonian);
        assert_eq!(
            channels::get(&scene, target, "inversionRadius").unwrap(),
            "1"
        );
        assert_eq!(
            channels::get(&scene, target, "similarityScale").unwrap(),
            "2"
        );
        assert_eq!(channels::get(&scene, target, "offsetX").unwrap(), "1");
        assert_eq!(channels::get(&scene, target, "offsetY").unwrap(), "1");
        assert_eq!(channels::get(&scene, target, "offsetZ").unwrap(), "1");
        assert_eq!(channels::get(&scene, target, "minRadius").unwrap(), "0.01");
        assert!(channels::command_for(&scene, target, "inversionRadius", "1.2").is_ok());
        assert!(channels::command_for(&scene, target, "similarityScale", "2.5").is_ok());
        assert!(channels::command_for(&scene, target, "offsetX", "0.2").is_ok());
        // Rows the program does not use stay refused.
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "bailout").is_err());
        assert!(channels::get(&scene, target, "foldScale").is_err());
        assert!(channels::get(&scene, target, "fixedRadius").is_err());
        assert!(channels::get(&scene, target, "juliaCx").is_err());
    }

    #[test]
    fn a_koch_exposes_its_half_thickness_only() {
        let mut scene = Scene::default();
        let koch = scene.add_koch(None).unwrap();
        let target = Target::Item(koch);
        assert_eq!(
            channels::get(&scene, target, "halfThickness").unwrap(),
            "0.2"
        );
        assert_eq!(channels::get(&scene, target, "iterations").unwrap(), "12");
        assert!(channels::command_for(&scene, target, "halfThickness", "0.3").is_ok());
        // Rows the program does not use stay refused.
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "bailout").is_err());
        assert!(channels::get(&scene, target, "inversionRadius").is_err());
        assert!(channels::get(&scene, target, "offsetX").is_err());
        assert!(channels::get(&scene, target, "juliaCx").is_err());
    }

    #[test]
    fn a_polyhedral_kifs_exposes_its_solid_fold_scale_and_offset() {
        let mut scene = Scene::default();
        let poly = scene.add_polyhedral(None).unwrap();
        let target = Target::Item(poly);
        assert_eq!(channels::get(&scene, target, "polyhedron").unwrap(), "0");
        assert_eq!(channels::get(&scene, target, "foldScale").unwrap(), "2");
        assert_eq!(channels::get(&scene, target, "offsetX").unwrap(), "-1.8");
        assert!(channels::command_for(&scene, target, "polyhedron", "3").is_ok());
        assert!(channels::command_for(&scene, target, "foldScale", "2.5").is_ok());
        assert!(channels::command_for(&scene, target, "offsetY", "0.5").is_ok());
        // Out-of-range choices and unused rows stay refused.
        assert!(channels::command_for(&scene, target, "polyhedron", "4").is_err());
        assert!(channels::get(&scene, target, "power").is_err());
        assert!(channels::get(&scene, target, "bailout").is_err());
        assert!(channels::get(&scene, target, "inversionRadius").is_err());
        assert!(channels::get(&scene, target, "juliaCx").is_err());
        assert!(channels::get(&scene, target, "halfThickness").is_err());

        // Applying the polyhedron edit follows the new solid's preset.
        let command = channels::command_for(&scene, target, "polyhedron", "3").unwrap();
        let Command::EditSdf { edit, .. } = command else {
            panic!("expected EditSdf");
        };
        let mut item = scene.item(poly).unwrap().sdf.clone().unwrap();
        item.apply(&edit).unwrap();
        assert_eq!(item.polyhedron, SdfPolyhedron::Icosahedron);
        assert_eq!(item.julia_c[0..3], [1.6, -0.8, -0.8]);
    }

    #[test]
    fn step_scale_is_a_channel_on_every_program() {
        let mut scene = Scene::default();
        for add in [
            Scene::add_mandelbulb,
            Scene::add_menger_sponge,
            Scene::add_julia,
            Scene::add_mandelbox,
            Scene::add_quaternion,
            Scene::add_sierpinski,
            Scene::add_bulb_julia,
            Scene::add_burning_ship,
            Scene::add_mandelbar,
            Scene::add_celtic,
            Scene::add_bicomplex,
            Scene::add_kleinian,
            Scene::add_apollonian,
            Scene::add_koch,
            Scene::add_polyhedral,
        ] {
            let id = add(&mut scene, None).unwrap();
            let target = Target::Item(id);
            assert_eq!(channels::get(&scene, target, "stepScale").unwrap(), "0.9");
            assert!(channels::command_for(&scene, target, "stepScale", "0.5").is_ok());
        }
    }

    #[test]
    fn out_of_range_values_are_refused_by_the_command() {
        let mut scene = Scene::default();
        let bulb = scene.add_mandelbulb(None).unwrap();
        let target = Target::Item(bulb);
        let command = channels::command_for(&scene, target, "iterations", "65").unwrap();
        // The editor is what refuses it; building the command is enough
        // here, so apply the same edit through the item.
        let Command::EditSdf { edit, .. } = command else {
            panic!("expected EditSdf");
        };
        let mut item = scene.item(bulb).unwrap().sdf.clone().unwrap();
        assert!(item.apply(&edit).is_err());
    }
}
