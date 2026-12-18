//! Mandelbulb SDF items (TET-SDF Phase A). Acceptance criteria:
//!
//! 1. Add Item > Mandelbulb makes one item with tetopath's `PlanSdf`
//!    defaults, named "Mandelbulb" (" (2)" on a clash), alone selected;
//!    one undo step, redo brings it back.
//! 2. Its parameters are validated as a set: every row tetopath refuses is
//!    refused here, and a refused edit leaves the item exactly as it was.
//! 3. `power` and the item's uniform scale are keyable; changing the
//!    playhead changes the posed values.
//! 4. Rotation and non-uniform scale are reported as unrepresentable, not
//!    silently rendered as a different shape.
//! 5. Rename, hide, delete, save and reopen keep the item and its id.
use operandi_core::item_list::AddItemKind;
use operandi_core::sdf::{MANDELBULB_NAME, SdfEdit, SdfItem, SdfVariant};
use operandi_core::*;

fn line(e: &mut Editor, text: &str) -> Result<Option<String>> {
    command_line::run_line(e, text).expect("a headless command line")
}

fn ok(e: &mut Editor, text: &str) {
    if let Err(err) = line(e, text) {
        panic!("{text}: {err}");
    }
}

fn add_bulb(e: &mut Editor) -> u64 {
    e.dispatch(Command::AddItem(AddItemKind::Mandelbulb))
        .unwrap();
    e.scene.active().unwrap().id
}

#[test]
fn add_item_makes_a_defaulted_mandelbulb_and_undo_redo_keep_it() {
    let mut e = Editor::default();
    let undo = e.history.undo.len();
    let id = add_bulb(&mut e);
    assert_eq!(e.history.undo.len(), undo + 1);
    let item = e.scene.item(id).unwrap();
    assert_eq!(item.name, MANDELBULB_NAME);
    assert_eq!(item.sdf, Some(SdfItem::default()));
    assert!(item.is_sdf());
    assert!(!item.is_mesh());
    assert_eq!(e.scene.selection.item, Some(id));

    e.dispatch(Command::Undo).unwrap();
    assert!(e.scene.item(id).is_none());
    e.dispatch(Command::Redo).unwrap();
    assert!(e.scene.item(id).is_some_and(|i| i.is_sdf()));

    // A second one gets the unique name.
    let second = add_bulb(&mut e);
    assert_eq!(e.scene.item(second).unwrap().name, "Mandelbulb (2)");
}

#[test]
fn add_item_makes_a_defaulted_menger_sponge_and_saves_it() {
    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::MengerSponge))
        .unwrap();
    let id = e.scene.active().unwrap().id;
    {
        let item = e.scene.item(id).unwrap();
        assert_eq!(item.name, operandi_core::sdf::MENGER_NAME);
        let sdf = item.sdf.as_ref().unwrap();
        assert_eq!(sdf.program, operandi_core::sdf::SdfProgram::MengerSponge);
        assert_eq!(sdf.iterations, 5);
        assert_eq!(sdf.menger_fold, 2.0);
        assert!(item.is_sdf());
    }

    e.dispatch(Command::Undo).unwrap();
    assert!(e.scene.item(id).is_none());
    e.dispatch(Command::Redo).unwrap();

    // The fold offset is one undoable row, and it survives save/reopen.
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::FoldOffset(1.8),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.menger_fold, 1.8);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().menger_fold,
        2.0
    );
    e.dispatch(Command::Redo).unwrap();

    let dir = std::env::temp_dir().join(format!("operandi-menger-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("sponge.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_sierpinski_and_saves_it() {
    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Sierpinski))
        .unwrap();
    let id = e.scene.active().unwrap().id;
    let sdf = {
        let item = e.scene.item(id).unwrap();
        assert_eq!(item.name, operandi_core::sdf::SIERPINSKI_NAME);
        assert_eq!(item.name, "Sierpinski");
        let sdf = item.sdf.as_ref().unwrap();
        assert_eq!(sdf.program, operandi_core::sdf::SdfProgram::Sierpinski);
        assert_eq!(sdf.iterations, 12);
        assert_eq!(sdf.bounds_min, [-2.0; 3]);
        assert_eq!(sdf.bounds_max, [2.0; 3]);
        assert!(item.is_sdf());
        assert!(sdf.clone().apply(&SdfEdit::Power(4.0)).is_err());
        sdf.clone()
    };

    e.dispatch(Command::Undo).unwrap();
    assert!(e.scene.item(id).is_none());
    e.dispatch(Command::Redo).unwrap();

    let dir = std::env::temp_dir().join(format!("operandi-sierpinski-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("tetra.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_each_new_escape_program_and_saves_it() {
    use operandi_core::sdf::{
        BICOMPLEX_NAME, BULB_JULIA_NAME, BURNING_SHIP_NAME, CELTIC_NAME, MANDELBAR_NAME, SdfProgram,
    };

    let mut e = Editor::default();
    let cases = [
        (
            AddItemKind::BulbJulia,
            SdfProgram::BulbJulia,
            BULB_JULIA_NAME,
            8.0,
        ),
        (
            AddItemKind::BurningShip,
            SdfProgram::BurningShip,
            BURNING_SHIP_NAME,
            2.0,
        ),
        (
            AddItemKind::Mandelbar,
            SdfProgram::Mandelbar,
            MANDELBAR_NAME,
            2.0,
        ),
        (AddItemKind::Celtic, SdfProgram::Celtic, CELTIC_NAME, 2.0),
        (
            AddItemKind::Bicomplex,
            SdfProgram::Bicomplex,
            BICOMPLEX_NAME,
            2.0,
        ),
    ];
    let mut ids = Vec::new();
    for (kind, program, name, _) in cases {
        let undo = e.history.undo.len();
        e.dispatch(Command::AddItem(kind)).unwrap();
        assert_eq!(e.history.undo.len(), undo + 1);
        let id = e.scene.active().unwrap().id;
        ids.push(id);
        let item = e.scene.item(id).unwrap();
        assert_eq!(item.name, name);
        let sdf = item.sdf.as_ref().unwrap();
        assert_eq!(sdf.program, program);
        assert_eq!(
            sdf.iterations,
            if program == SdfProgram::BulbJulia {
                10
            } else {
                12
            }
        );
        sdf.validate().unwrap();
    }

    for ((_, program, _, power), id) in cases.into_iter().zip(&ids) {
        let mut sdf = e.scene.item(*id).unwrap().sdf.clone().unwrap();
        if program == SdfProgram::Bicomplex {
            assert_eq!(sdf.julia_c[3], 0.1);
            assert!(sdf.apply(&SdfEdit::Power(4.0)).is_err());
            assert!(sdf.apply(&SdfEdit::SliceW(0.3)).is_ok());
        } else {
            assert_eq!(sdf.power, power);
        }
        if matches!(
            program,
            SdfProgram::BurningShip | SdfProgram::Mandelbar | SdfProgram::Celtic
        ) {
            assert!(sdf.apply(&SdfEdit::JuliaC([0.0; 4])).is_err());
        }
    }

    // One undo per add unwinds them in reverse, and redo restores them.
    for id in ids.iter().rev() {
        e.dispatch(Command::Undo).unwrap();
        assert!(e.scene.item(*id).is_none());
    }
    for id in &ids {
        e.dispatch(Command::Redo).unwrap();
        assert!(e.scene.item(*id).is_some());
    }

    let dir = std::env::temp_dir().join(format!("operandi-escape-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("escape.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    for id in ids {
        assert_eq!(back.item(id).unwrap().sdf, e.scene.item(id).unwrap().sdf);
    }
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_julia_and_mandelbox_and_saves_them() {
    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Julia)).unwrap();
    let julia = e.scene.active().unwrap().id;
    let julia_sdf = e.scene.item(julia).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(julia).unwrap().name, "Julia");
    assert_eq!(julia_sdf.program, operandi_core::sdf::SdfProgram::Julia);
    assert_eq!(julia_sdf.power, 2.0);
    assert_eq!(julia_sdf.julia_c, [-0.2, 0.6, 0.2, 0.2]);
    assert!(julia_sdf.validate().is_ok());
    assert!(julia_sdf.clone().apply(&SdfEdit::FoldScale(2.0)).is_err());

    e.dispatch(Command::AddItem(AddItemKind::Mandelbox))
        .unwrap();
    let box_id = e.scene.active().unwrap().id;
    let box_sdf = e.scene.item(box_id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(box_id).unwrap().name, "Mandelbox");
    assert_eq!(box_sdf.program, operandi_core::sdf::SdfProgram::Mandelbox);
    assert_eq!(box_sdf.fold_scale, -1.5);
    assert_eq!(box_sdf.min_radius, 0.5);
    assert_eq!(box_sdf.fixed_radius, 1.0);
    assert!(box_sdf.validate().is_ok());
    assert!(box_sdf.clone().apply(&SdfEdit::JuliaC([0.0; 4])).is_err());

    let dir = std::env::temp_dir().join(format!("operandi-julia-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("fractals.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(julia).unwrap().sdf.as_ref(), Some(&julia_sdf));
    assert_eq!(back.item(box_id).unwrap().sdf.as_ref(), Some(&box_sdf));

    e.dispatch(Command::Undo).unwrap();
    assert!(e.scene.item(box_id).is_none());
    e.dispatch(Command::Redo).unwrap();
    assert!(e.scene.item(box_id).is_some());
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_quaternion_and_saves_it() {
    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Quaternion))
        .unwrap();
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, "Quaternion");
    assert_eq!(sdf.program, operandi_core::sdf::SdfProgram::Quaternion);
    assert_eq!(sdf.power, 2.0);
    assert!(sdf.validate().is_ok());
    assert!(sdf.clone().apply(&SdfEdit::JuliaC([0.0; 4])).is_err());

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::SliceW(0.3),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.julia_c[3], 0.3);

    let dir = std::env::temp_dir().join(format!("operandi-quat-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("quaternion.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c[3],
        0.0
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_kleinian_and_saves_it() {
    use operandi_core::sdf::{KLEINIAN_NAME, SdfProgram};

    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Kleinian)).unwrap();
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, KLEINIAN_NAME);
    assert_eq!(sdf.program, SdfProgram::Kleinian);
    assert_eq!(sdf.inversion_radius, 1.0);
    assert_eq!(sdf.similarity_scale, 2.0);
    assert_eq!(sdf.julia_c, [0.5, 0.5, 0.5, 0.0]);
    assert_eq!(sdf.min_radius, 0.01);
    assert!(sdf.validate().is_ok());

    for edit in [
        SdfEdit::InversionRadius(0.0),
        SdfEdit::SimilarityScale(-1.0),
        SdfEdit::MinRadius(0.0),
        SdfEdit::Offset([0.0, f64::NAN, 0.0]),
        // A row another program uses is still refused here.
        SdfEdit::Power(2.0),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::SimilarityScale(2.5),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.similarity_scale, 2.5);

    let dir = std::env::temp_dir().join(format!("operandi-kleinian-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("kleinian.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene
            .item(id)
            .unwrap()
            .sdf
            .as_ref()
            .unwrap()
            .similarity_scale,
        2.0
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_apollonian_and_saves_it() {
    use operandi_core::sdf::{APOLLONIAN_NAME, SdfProgram};

    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Apollonian))
        .unwrap();
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, APOLLONIAN_NAME);
    assert_eq!(sdf.program, SdfProgram::Apollonian);
    assert_eq!(sdf.inversion_radius, 1.0);
    assert_eq!(sdf.similarity_scale, 2.0);
    assert_eq!(sdf.julia_c, [1.0, 1.0, 1.0, 0.0]);
    assert_eq!(sdf.min_radius, 0.01);
    assert_eq!(sdf.bounds_min, [-2.0; 3]);
    assert_eq!(sdf.bounds_max, [2.0; 3]);
    assert!(sdf.validate().is_ok());

    for edit in [
        SdfEdit::InversionRadius(0.0),
        SdfEdit::SimilarityScale(-1.0),
        SdfEdit::MinRadius(0.0),
        SdfEdit::Offset([0.0, f64::NAN, 0.0]),
        // A row another program uses is still refused here.
        SdfEdit::Power(2.0),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Offset([0.8, 0.9, 1.0]),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.julia_c, [0.8, 0.9, 1.0, 0.0]);

    let dir = std::env::temp_dir().join(format!("operandi-apollonian-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("apollonian.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c,
        [1.0, 1.0, 1.0, 0.0]
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_polyhedral_kifs_and_saves_it() {
    use operandi_core::sdf::{POLYHEDRAL_NAME, SdfPolyhedron, SdfProgram};

    let mut e = Editor::default();
    let undo = e.history.undo.len();
    e.dispatch(Command::AddItem(AddItemKind::Polyhedral))
        .unwrap();
    assert_eq!(e.history.undo.len(), undo + 1);
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, POLYHEDRAL_NAME);
    assert_eq!(sdf.program, SdfProgram::Polyhedral);
    assert_eq!(sdf.program.number(), 14);
    assert_eq!(sdf.iterations, 10);
    assert_eq!(sdf.fold_scale, 2.0);
    assert_eq!(sdf.polyhedron, SdfPolyhedron::Tetrahedron);
    assert_eq!(
        &sdf.julia_c[..3],
        &SdfPolyhedron::Tetrahedron.default_offset()
    );
    assert_eq!(sdf.bounds_min, [-2.0; 3]);
    assert_eq!(sdf.bounds_max, [2.0; 3]);
    assert!(sdf.validate().is_ok());

    for edit in [
        // The scale step must exceed 1 and stay within the catalogue's cap.
        SdfEdit::FoldScale(1.0),
        SdfEdit::FoldScale(-2.0),
        SdfEdit::FoldScale(4.5),
        SdfEdit::FoldScale(f64::NAN),
        // Rows another program uses are still refused here.
        SdfEdit::Power(2.0),
        SdfEdit::Bailout(2.0),
        SdfEdit::HalfThickness(0.2),
        SdfEdit::InversionRadius(1.0),
        SdfEdit::SimilarityScale(2.0),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    // Changing the solid follows its framing offset while the offset is still
    // the old solid's preset.
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Polyhedron(SdfPolyhedron::Icosahedron),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.polyhedron, SdfPolyhedron::Icosahedron);
    assert_eq!(
        &sdf.julia_c[..3],
        &SdfPolyhedron::Icosahedron.default_offset()
    );

    // A tuned offset is the user's and survives a solid change.
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Offset([0.1, 0.2, 0.3]),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Polyhedron(SdfPolyhedron::Octahedron),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.polyhedron, SdfPolyhedron::Octahedron);
    assert_eq!(&sdf.julia_c[..3], &[0.1, 0.2, 0.3]);

    let dir = std::env::temp_dir().join(format!("operandi-polyhedral-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("polyhedral.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    // Three edits back is the default tetrahedron (offset, solid, offset).
    for _ in 0..3 {
        e.dispatch(Command::Undo).unwrap();
    }
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.polyhedron, SdfPolyhedron::Tetrahedron);
    assert_eq!(
        &sdf.julia_c[..3],
        &SdfPolyhedron::Tetrahedron.default_offset()
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_koch_prism_and_saves_it() {
    use operandi_core::sdf::{KOCH_NAME, SdfProgram};

    let mut e = Editor::default();
    let undo = e.history.undo.len();
    e.dispatch(Command::AddItem(AddItemKind::Koch)).unwrap();
    assert_eq!(e.history.undo.len(), undo + 1);
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, KOCH_NAME);
    assert_eq!(sdf.program, SdfProgram::Koch);
    assert_eq!(sdf.program.number(), 13);
    assert_eq!(sdf.iterations, 12);
    // The slab half-thickness rides julia_c[0], which the program alone uses.
    assert_eq!(sdf.julia_c[0], 0.2);
    assert_eq!(sdf.bounds_min, [-0.4, -0.4, -0.3]);
    assert_eq!(sdf.bounds_max, [0.4, 0.4, 0.3]);
    assert!(sdf.validate().is_ok());

    for edit in [
        SdfEdit::HalfThickness(0.0),
        SdfEdit::HalfThickness(-1.0),
        SdfEdit::HalfThickness(f64::NAN),
        // Rows another program uses are still refused here.
        SdfEdit::Power(2.0),
        SdfEdit::Bailout(2.0),
        SdfEdit::InversionRadius(1.0),
        SdfEdit::SimilarityScale(2.0),
        SdfEdit::Offset([0.0; 3]),
        SdfEdit::FoldScale(-1.5),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::HalfThickness(0.35),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.julia_c[0], 0.35);

    let dir = std::env::temp_dir().join(format!("operandi-koch-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("koch.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c[0],
        0.2
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_koch_surface_and_saves_it() {
    use operandi_core::sdf::{KOCH_SURFACE_NAME, SdfProgram};

    let mut e = Editor::default();
    let undo = e.history.undo.len();
    e.dispatch(Command::AddItem(AddItemKind::KochSurface))
        .unwrap();
    assert_eq!(e.history.undo.len(), undo + 1);
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, KOCH_SURFACE_NAME);
    assert_eq!(sdf.program, SdfProgram::KochSurface);
    assert_eq!(sdf.program.number(), 15);
    assert_eq!(sdf.iterations, 12);
    // The shell's half-thickness rides julia_c[0], as in the prism.
    assert_eq!(sdf.julia_c[0], 0.05);
    assert_eq!(sdf.bounds_min, [-0.8; 3]);
    assert_eq!(sdf.bounds_max, [0.8; 3]);
    assert!(sdf.validate().is_ok());
    assert!(sdf.program.uses(operandi_core::sdf::SdfRow::HalfThickness));
    assert!(!sdf.program.uses(operandi_core::sdf::SdfRow::Polyhedron));
    assert!(!sdf.program.uses(operandi_core::sdf::SdfRow::Offset));

    for edit in [
        SdfEdit::HalfThickness(0.0),
        SdfEdit::HalfThickness(-1.0),
        SdfEdit::HalfThickness(f64::NAN),
        SdfEdit::Iterations(0),
        SdfEdit::Iterations(65),
        SdfEdit::Power(2.0),
        SdfEdit::Bailout(2.0),
        SdfEdit::InversionRadius(1.0),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::HalfThickness(0.2),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Iterations(16),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.julia_c[0], 0.2);
    assert_eq!(sdf.iterations, 16);

    let dir = std::env::temp_dir().join(format!("operandi-koch-surface-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("koch-surface.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().iterations,
        12
    );
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().iterations,
        16
    );

    e.dispatch(Command::AddItem(AddItemKind::KochSurface))
        .unwrap();
    let second = e.scene.active().unwrap().id;
    assert_eq!(e.scene.item(second).unwrap().name, "Koch Surface (2)");
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_bicomplex_julia_and_saves_it() {
    use operandi_core::sdf::{BICOMPLEX_JULIA_NAME, SdfProgram, SdfRow};

    let mut e = Editor::default();
    let undo = e.history.undo.len();
    e.dispatch(Command::AddItem(AddItemKind::BicomplexJulia))
        .unwrap();
    assert_eq!(e.history.undo.len(), undo + 1);
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, BICOMPLEX_JULIA_NAME);
    assert_eq!(sdf.program, SdfProgram::BicomplexJulia);
    assert_eq!(sdf.program.number(), 16);
    assert_eq!(sdf.iterations, 12);
    // The whole four-part constant is c = 0.4i, and the slice lives in its
    // own field, so it never overwrites the constant's w.
    assert_eq!(sdf.julia_c, [0.0, 0.4, 0.0, 0.0]);
    assert_eq!(sdf.slice_w(), 0.1);
    assert_eq!(sdf.slice_w, 0.1);
    assert_eq!(sdf.step_scale, 0.6);
    assert_eq!(sdf.bounds_min, [-2.0; 3]);
    assert_eq!(sdf.bounds_max, [2.0; 3]);
    assert!(sdf.validate().is_ok());
    for row in [SdfRow::JuliaC, SdfRow::SliceW, SdfRow::Bailout] {
        assert!(sdf.program.uses(row), "{row:?}");
    }
    for row in [
        SdfRow::HalfThickness,
        SdfRow::Power,
        SdfRow::Offset,
        SdfRow::Polyhedron,
    ] {
        assert!(!sdf.program.uses(row), "{row:?}");
    }

    // The slice is the item's own Slice W row, not julia_c[3].
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::SliceW(0.35),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.slice_w, 0.35);
    assert_eq!(sdf.julia_c, [0.0, 0.4, 0.0, 0.0]);

    for edit in [
        SdfEdit::Iterations(0),
        SdfEdit::Iterations(65),
        SdfEdit::Bailout(0.0),
        SdfEdit::SliceW(f64::NAN),
        SdfEdit::JuliaC([0.0, f64::NAN, 0.0, 0.0]),
        SdfEdit::Power(2.0),
        SdfEdit::HalfThickness(0.1),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::JuliaC([-0.123, 0.745, 0.0, 0.0]),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Iterations(16),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.julia_c, [-0.123, 0.745, 0.0, 0.0]);
    assert_eq!(sdf.slice_w, 0.35);
    assert_eq!(sdf.iterations, 16);

    let dir = std::env::temp_dir().join(format!("operandi-bicomplex-julia-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("bicomplex-julia.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().iterations,
        12
    );
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().iterations,
        16
    );

    e.dispatch(Command::AddItem(AddItemKind::BicomplexJulia))
        .unwrap();
    let second = e.scene.active().unwrap().id;
    assert_eq!(e.scene.item(second).unwrap().name, "Bicomplex Julia (2)");
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_periodic_surface_and_saves_it() {
    use operandi_core::sdf::{PERIODIC_SURFACE_NAME, SdfPeriodicSurface, SdfProgram, SdfRow};

    let mut e = Editor::default();
    let undo = e.history.undo.len();
    e.dispatch(Command::AddItem(AddItemKind::PeriodicSurface))
        .unwrap();
    assert_eq!(e.history.undo.len(), undo + 1);
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, PERIODIC_SURFACE_NAME);
    assert_eq!(sdf.program, SdfProgram::PeriodicSurface);
    assert_eq!(sdf.program.number(), 17);
    // A gyroid at frequency 2, framed by a 3.2 box; the shell is thin so the
    // surface is visible, and the estimate's step stays cautious.
    assert_eq!(sdf.periodic_surface, SdfPeriodicSurface::Gyroid);
    assert_eq!(sdf.power, 2.0);
    assert_eq!(sdf.julia_c[0], 0.1);
    assert_eq!(sdf.step_scale, 0.5);
    assert_eq!(sdf.bounds_min, [-3.2; 3]);
    assert_eq!(sdf.bounds_max, [3.2; 3]);
    assert!(sdf.validate().is_ok());
    for row in [SdfRow::Surface, SdfRow::Frequency, SdfRow::HalfThickness] {
        assert!(sdf.program.uses(row), "{row:?}");
    }
    for row in [
        SdfRow::Power,
        SdfRow::JuliaC,
        SdfRow::Polyhedron,
        SdfRow::Offset,
        SdfRow::Iterations,
        SdfRow::Bailout,
    ] {
        assert!(!sdf.program.uses(row), "{row:?}");
    }

    for edit in [
        SdfEdit::Frequency(0.1),
        SdfEdit::Frequency(9.0),
        SdfEdit::Frequency(f64::NAN),
        SdfEdit::HalfThickness(0.0),
        SdfEdit::HalfThickness(-0.2),
        SdfEdit::Iterations(0),
        SdfEdit::Power(2.0),
        SdfEdit::JuliaC([0.0, 0.0, 0.0, 0.0]),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Surface(SdfPeriodicSurface::SchwarzD),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Frequency(3.5),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::HalfThickness(0.2),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.periodic_surface, SdfPeriodicSurface::SchwarzD);
    assert_eq!(sdf.power, 3.5);
    assert_eq!(sdf.julia_c[0], 0.2);

    let dir = std::env::temp_dir().join(format!("operandi-periodic-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("periodic.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c[0],
        0.1
    );
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c[0],
        0.2
    );

    // The channels carry the same rows: `frequency` lands in `power` and
    // `surface` chooses the kind, so a script never has to know the slots.
    ok(&mut e, &format!("item.channel frequency 4 item:{id}"));
    ok(&mut e, &format!("item.channel surface 0 item:{id}"));
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.power, 4.0);
    assert_eq!(sdf.periodic_surface, SdfPeriodicSurface::Gyroid);
    assert!(
        e.scene
            .item(id)
            .unwrap()
            .sdf
            .as_ref()
            .unwrap()
            .validate()
            .is_ok()
    );

    e.dispatch(Command::AddItem(AddItemKind::PeriodicSurface))
        .unwrap();
    let second = e.scene.active().unwrap().id;
    assert_eq!(e.scene.item(second).unwrap().name, "Periodic Surface (2)");
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn add_item_makes_a_defaulted_planar_relief_and_saves_it() {
    use operandi_core::sdf::{PLANAR_RELIEF_NAME, SdfPlanarRelief, SdfProgram, SdfRow};

    let mut e = Editor::default();
    let undo = e.history.undo.len();
    e.dispatch(Command::AddItem(AddItemKind::PlanarRelief))
        .unwrap();
    assert_eq!(e.history.undo.len(), undo + 1);
    let id = e.scene.active().unwrap().id;
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, PLANAR_RELIEF_NAME);
    assert_eq!(sdf.program, SdfProgram::PlanarRelief);
    assert_eq!(sdf.program.number(), 18);
    // The Mandelbrot set extruded into a thin slab, framed by its own box and
    // marched cautiously because the interior sign is only heuristic.
    assert_eq!(sdf.planar_relief, SdfPlanarRelief::Mandelbrot);
    assert_eq!(sdf.iterations, 32);
    assert_eq!(sdf.bailout, 2.0);
    assert_eq!(sdf.julia_c[0], 0.15);
    assert_eq!(sdf.step_scale, 0.5);
    assert_eq!(sdf.bounds_min, [-2.5, -2.0, -0.3]);
    assert_eq!(sdf.bounds_max, [1.5, 1.5, 0.3]);
    assert!(sdf.validate().is_ok());
    for row in [
        SdfRow::PlanarKind,
        SdfRow::Iterations,
        SdfRow::Bailout,
        SdfRow::HalfThickness,
    ] {
        assert!(sdf.program.uses(row), "{row:?}");
    }
    for row in [
        SdfRow::Power,
        SdfRow::Frequency,
        SdfRow::Surface,
        SdfRow::JuliaC,
        SdfRow::Polyhedron,
        SdfRow::Offset,
    ] {
        assert!(!sdf.program.uses(row), "{row:?}");
    }

    for edit in [
        SdfEdit::HalfThickness(0.0),
        SdfEdit::HalfThickness(-0.2),
        SdfEdit::Iterations(0),
        SdfEdit::Iterations(65),
        SdfEdit::Bailout(0.0),
        SdfEdit::Power(2.0),
        SdfEdit::Frequency(2.0),
        SdfEdit::JuliaC([0.0, 0.0, 0.0, 0.0]),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&sdf));
    }

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::PlanarKind(SdfPlanarRelief::BurningShip),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Iterations(48),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Bailout(3.0),
    })
    .unwrap();
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::HalfThickness(0.2),
    })
    .unwrap();
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.planar_relief, SdfPlanarRelief::BurningShip);
    assert_eq!(sdf.iterations, 48);
    assert_eq!(sdf.bailout, 3.0);
    assert_eq!(sdf.julia_c[0], 0.2);

    let dir = std::env::temp_dir().join(format!("operandi-planar-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("planar.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref(), Some(&sdf));

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c[0],
        0.15
    );
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().julia_c[0],
        0.2
    );

    // The channels carry the same rows: `planarKind` chooses the set and
    // `halfThickness` the slab, so a script never has to know the slots.
    ok(&mut e, &format!("item.channel planarKind 3 item:{id}"));
    ok(
        &mut e,
        &format!("item.channel halfThickness 0.05 item:{id}"),
    );
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf.planar_relief, SdfPlanarRelief::Celtic);
    assert_eq!(sdf.julia_c[0], 0.05);
    assert!(
        e.scene
            .item(id)
            .unwrap()
            .sdf
            .as_ref()
            .unwrap()
            .validate()
            .is_ok()
    );

    e.dispatch(Command::AddItem(AddItemKind::PlanarRelief))
        .unwrap();
    let second = e.scene.active().unwrap().id;
    assert_eq!(e.scene.item(second).unwrap().name, "Planar Relief (2)");
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn refused_parameters_leave_the_item_untouched_and_edits_undo() {
    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    let before = e.scene.item(id).unwrap().sdf.clone().unwrap();
    for edit in [
        SdfEdit::Power(0.0),
        SdfEdit::Iterations(0),
        SdfEdit::Iterations(65),
        SdfEdit::Bailout(0.0),
        SdfEdit::Epsilon(0.0),
        SdfEdit::MaxSteps(0),
        SdfEdit::MaxSteps(4097),
        SdfEdit::MaxDistance(0.0),
        SdfEdit::StepScale(0.05),
        SdfEdit::StepScale(1.5),
        SdfEdit::Scale(0.0),
        SdfEdit::BoundsMin([2.0, -1.5, -1.5]),
        SdfEdit::BoundsMax([-2.0, 1.5, 1.5]),
    ] {
        assert!(
            e.dispatch(Command::EditSdf {
                item: id,
                edit: edit.clone(),
            })
            .is_err(),
            "{edit:?}"
        );
        assert_eq!(e.scene.item(id).unwrap().sdf.as_ref(), Some(&before));
    }
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Power(8.8),
    })
    .unwrap();
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().power, 8.8);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().power, 8.0);
}

#[test]
fn power_and_uniform_scale_are_keyable() {
    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    ok(&mut e, &format!("operandi.key.set channels:{id}:power"));
    ok(&mut e, &format!("operandi.key.set channels:{id}:scl.X"));
    ok(&mut e, "operandi.time.set frame:48");
    ok(&mut e, &format!("item.channel power 8.8 item:{id}"));
    ok(&mut e, &format!("transform.channel scl.X 1.04 item:{id}"));
    // The edits are the value now; key them at frame 48.
    ok(&mut e, &format!("operandi.key.set channels:{id}:power"));
    ok(&mut e, &format!("operandi.key.set channels:{id}:scl.X"));

    ok(&mut e, "operandi.time.set frame:0");
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert!((sdf.power - 8.0).abs() < 1e-9);
    assert!((e.scene.item(id).unwrap().transform.scale.x - 1.0).abs() < 1e-9);

    ok(&mut e, "operandi.time.set frame:48");
    let sdf = e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert!((sdf.power - 8.8).abs() < 1e-9);
    assert!((e.scene.item(id).unwrap().transform.scale.x - 1.04).abs() < 1e-9);

    // The curve is a smooth ramp, not two steps: frame 24 sits between.
    ok(&mut e, "operandi.time.set frame:24");
    let mid = e.scene.item(id).unwrap().sdf.as_ref().unwrap().power;
    assert!(mid > 8.0 && mid < 8.8, "{mid}");
}

#[test]
fn a_rotated_or_stretched_item_reports_why_it_cannot_place_the_field() {
    let sdf = SdfItem::default();
    let mut transform = scene::Transform::default();
    assert_eq!(sdf.placement_problem(&transform), None);
    transform.translation = glam::DVec3::new(3.0, 0.0, 0.0);
    assert_eq!(sdf.placement_problem(&transform), None);
    transform.rotation.y = 0.3;
    assert!(
        sdf.placement_problem(&transform)
            .unwrap()
            .contains("rotation")
    );
    transform.rotation = glam::DVec3::ZERO;
    transform.scale = glam::DVec3::new(1.0, 2.0, 1.0);
    assert!(
        sdf.placement_problem(&transform)
            .unwrap()
            .contains("non-uniform")
    );
    transform.scale = glam::DVec3::splat(-1.0);
    assert!(
        sdf.placement_problem(&transform)
            .unwrap()
            .contains("zero or negative")
    );
    transform.scale = glam::DVec3::splat(2.5);
    assert_eq!(sdf.uniform_scale(&transform).unwrap(), 2.5);
}

#[test]
fn world_placement_uses_the_parent_hierarchy_and_reports_one_reason() {
    let mut scene = Scene::default();
    let parent = scene.add_mandelbulb(None).unwrap();
    let child = scene.add_mandelbulb(None).unwrap();
    scene.set_parent(child, Some(parent), false).unwrap();
    let sdf = scene.item(child).unwrap().sdf.clone().unwrap();
    scene.item_mut(parent).unwrap().transform.translation = glam::DVec3::new(4.0, 0.0, 0.0);
    scene.item_mut(parent).unwrap().transform.scale = glam::DVec3::splat(2.0);
    let placement = sdf.world_placement(scene.world_matrix(child).unwrap());
    assert_eq!(placement.problem, None);
    assert_eq!(placement.item_scale, 2.0);
    assert_eq!(placement.field_scale, 2.0);
    assert_eq!(placement.center, glam::DVec3::new(4.0, 0.0, 0.0));
    assert_eq!(placement.bounds_min, glam::DVec3::new(1.0, -3.0, -3.0));

    // A rotated parent refuses with the rotation reason even though the
    // child's own transform is clean.
    scene.item_mut(parent).unwrap().transform.rotation.y = 0.4;
    let placement = sdf.world_placement(scene.world_matrix(child).unwrap());
    assert!(
        placement
            .problem
            .as_deref()
            .is_some_and(|why| why.contains("rotation")),
        "{:?}",
        placement.problem
    );
    // The child's own transform is still clean: the refusal came from the
    // full world matrix, as it must for preview, box and picking alike.
    assert_eq!(
        sdf.placement_problem(&scene.item(child).unwrap().transform),
        None
    );

    scene.item_mut(parent).unwrap().transform.rotation = glam::DVec3::ZERO;
    scene.item_mut(parent).unwrap().transform.scale = glam::DVec3::new(1.0, 2.0, 1.0);
    let placement = sdf.world_placement(scene.world_matrix(child).unwrap());
    assert!(
        placement
            .problem
            .as_deref()
            .is_some_and(|why| why.contains("non-uniform")),
        "{:?}",
        placement.problem
    );

    scene.item_mut(parent).unwrap().transform.scale = glam::DVec3::splat(-2.0);
    let placement = sdf.world_placement(scene.world_matrix(child).unwrap());
    assert!(
        placement
            .problem
            .as_deref()
            .is_some_and(|why| why.contains("zero or negative")),
        "{:?}",
        placement.problem
    );

    scene.item_mut(parent).unwrap().transform.scale = glam::DVec3::ONE;
    scene.item_mut(parent).unwrap().transform.shear = glam::DVec3::new(0.5, 0.0, 0.0);
    let placement = sdf.world_placement(scene.world_matrix(child).unwrap());
    assert!(
        placement
            .problem
            .as_deref()
            .is_some_and(|why| why.contains("shear")),
        "{:?}",
        placement.problem
    );

    // Field Scale times a huge parent/item scale is reported, not passed on
    // as inf/NaN.
    scene.item_mut(parent).unwrap().transform.shear = glam::DVec3::ZERO;
    scene.item_mut(parent).unwrap().transform.scale = glam::DVec3::splat(1e200);
    let mut big = sdf;
    big.scale = 1e200;
    let placement = big.world_placement(scene.world_matrix(child).unwrap());
    assert!(
        placement
            .problem
            .as_deref()
            .is_some_and(|why| why.contains("not a finite positive")),
        "{:?}",
        placement.problem
    );
    assert!(placement.field_scale.is_finite() && placement.field_scale > 0.0);
    assert!(placement.epsilon.is_finite() && placement.max_distance.is_finite());
}

#[test]
fn field_scale_and_uniform_item_scale_undo_and_save_reopen() {
    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Scale(2.0),
    })
    .unwrap();
    let mut transform = e.scene.item(id).unwrap().transform.clone();
    transform.scale = glam::DVec3::splat(3.0);
    e.dispatch(Command::ItemTransform {
        item: id,
        transform,
    })
    .unwrap();
    let item = e.scene.item(id).unwrap();
    assert_eq!(item.sdf.as_ref().unwrap().scale, 2.0);
    assert_eq!(item.transform.scale, glam::DVec3::splat(3.0));
    let placement = item
        .sdf
        .as_ref()
        .unwrap()
        .world_placement(e.scene.world_matrix(id).unwrap());
    assert_eq!(placement.field_scale, 6.0);
    assert_eq!(placement.problem, None);

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().transform.scale, glam::DVec3::ONE);
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().scale, 2.0);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().scale, 1.0);
    e.dispatch(Command::Redo).unwrap();
    e.dispatch(Command::Redo).unwrap();

    let dir = std::env::temp_dir().join(format!("operandi-sdf-scale-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("scaled.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    let item = back.item(id).unwrap();
    assert_eq!(item.sdf.as_ref().unwrap().scale, 2.0);
    assert_eq!(item.transform.scale, glam::DVec3::splat(3.0));
    let placement = item
        .sdf
        .as_ref()
        .unwrap()
        .world_placement(back.world_matrix(id).unwrap());
    assert_eq!(placement.field_scale, 6.0);
    std::fs::remove_dir_all(&dir).ok();
}

/// Viewport transforms are off for SDF items for now: activating Move, Rotate,
/// Scale or Transform is refused without changing the scene or leaving a live
/// tool (which would grey out Properties), while Properties edits still work.
#[test]
fn viewport_transforms_refuse_sdf_items_while_properties_still_edit_them() {
    use glam::DVec3;
    use operandi_core::editor::SDF_NO_VIEWPORT_TRANSFORM;

    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    e.dispatch(Command::Mode(Mode::Item)).unwrap();
    let before = e.scene.clone();
    for tool in [Tool::Move, Tool::Rotate, Tool::Scale, Tool::Transform] {
        assert_eq!(
            e.dispatch(Command::Activate(tool)).unwrap_err(),
            SDF_NO_VIEWPORT_TRANSFORM,
            "{tool:?}"
        );
        assert!(e.session.live.is_none(), "{tool:?}");
        assert_eq!(e.scene, before, "{tool:?}");
    }

    // A mesh selected beside an SDF item doesn't sneak the transform past:
    // the whole selection is refused, so neither item moves.
    e.dispatch(Command::AddItem(AddItemKind::Mesh)).unwrap();
    let mesh = e.scene.selection.item.unwrap();
    e.dispatch(Command::SelectItems(vec![id, mesh])).unwrap();
    let before_mixed = e.scene.clone();
    for tool in [Tool::Move, Tool::Rotate, Tool::Scale, Tool::Transform] {
        assert_eq!(
            e.dispatch(Command::Activate(tool)).unwrap_err(),
            SDF_NO_VIEWPORT_TRANSFORM,
            "{tool:?}"
        );
        assert!(e.session.live.is_none(), "{tool:?}");
        assert_eq!(e.scene, before_mixed, "{tool:?}");
    }

    // Selecting an SDF item while a transform tool is live drops the tool
    // when it can't retarget, instead of keeping a live tool on the SDF item.
    e.dispatch(Command::SelectItem(Some(mesh))).unwrap();
    e.dispatch(Command::Activate(Tool::Move)).unwrap();
    assert!(e.session.live.is_some());
    e.dispatch(Command::SelectItem(Some(id))).unwrap();
    assert_eq!(e.scene.selection.item, Some(id));
    assert!(e.session.live.is_none());

    // Properties edits still go through the ordinary item commands: uniform
    // item scale and shape rows, each undoable.
    let mut transform = e.scene.item(id).unwrap().transform.clone();
    transform.translation = DVec3::new(1.0, 2.0, 3.0);
    transform.scale = DVec3::splat(2.0);
    e.dispatch(Command::ItemTransform {
        item: id,
        transform: transform.clone(),
    })
    .unwrap();
    let item = e.scene.item(id).unwrap();
    assert_eq!(item.transform.translation, transform.translation);
    assert_eq!(item.transform.scale, transform.scale);
    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Power(6.0),
    })
    .unwrap();
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().power, 6.0);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().power, 8.0);
    assert_eq!(e.scene.item(id).unwrap().transform.scale, transform.scale);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().transform.translation, DVec3::ZERO);
    assert_eq!(e.scene.item(id).unwrap().transform.scale, DVec3::ONE);
    e.dispatch(Command::Redo).unwrap();
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().transform.scale, transform.scale);
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().power, 6.0);

    // A mesh on its own still takes viewport transforms.
    e.dispatch(Command::SelectItem(Some(mesh))).unwrap();
    e.dispatch(Command::Activate(Tool::Move)).unwrap();
    assert!(e.session.live.is_some());
}

#[test]
fn rename_hide_delete_save_and_reopen_keep_the_mandelbulb() {
    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    e.scene.select_item(Some(id));
    ok(&mut e, "item.name Bulb");
    e.dispatch(Command::Visibility(id)).unwrap();
    assert_eq!(e.scene.item(id).unwrap().name, "Bulb");
    assert!(!e.scene.item(id).unwrap().visible);

    let dir = std::env::temp_dir().join(format!("operandi-sdf-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("bulb.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    let item = back.item(id).unwrap();
    assert_eq!(item.name, "Bulb");
    assert!(!item.visible);
    assert_eq!(item.sdf.as_ref(), Some(&SdfItem::default()));

    // A hidden item can still be deleted and brought back.
    e.scene.select_item(Some(id));
    e.dispatch(Command::DeleteItem).unwrap();
    assert!(e.scene.item(id).is_none());
    e.dispatch(Command::Undo).unwrap();
    assert!(e.scene.item(id).is_some_and(|i| i.is_sdf()));
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn a_material_tag_edits_undoes_and_survives_save_and_reopen() {
    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    // Defaults to the scene's Default material (the empty tag).
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().material, "");

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Material("  Wax  ".into()),
    })
    .unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().material,
        "Wax"
    );
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(e.scene.item(id).unwrap().sdf.as_ref().unwrap().material, "");
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(
        e.scene.item(id).unwrap().sdf.as_ref().unwrap().material,
        "Wax"
    );

    let dir = std::env::temp_dir().join(format!("operandi-sdf-material-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("wax.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref().unwrap().material, "Wax");

    // A second fractal can share the same tag, set through the channel.
    let second = add_bulb(&mut e);
    ok(&mut e, &format!("item.channel material Wax item:{second}"));
    assert_eq!(
        e.scene.item(second).unwrap().sdf.as_ref().unwrap().material,
        "Wax"
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn a_step_scale_edits_undoes_and_survives_save_and_reopen() {
    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    let sdf = |e: &Editor| e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf(&e).step_scale, 0.9);

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::StepScale(0.5),
    })
    .unwrap();
    assert_eq!(sdf(&e).step_scale, 0.5);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(sdf(&e).step_scale, 0.9);
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(sdf(&e).step_scale, 0.5);

    let dir = std::env::temp_dir().join(format!("operandi-sdf-step-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("cautious.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(back.item(id).unwrap().sdf.as_ref().unwrap().step_scale, 0.5);

    // The channel sets it too, and rides the same undo step.
    ok(&mut e, &format!("item.channel stepScale 0.7 item:{id}"));
    assert_eq!(sdf(&e).step_scale, 0.7);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(sdf(&e).step_scale, 0.5);
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn a_mandelbox_box_limit_and_rotation_edit_undo_and_survive_save_and_reopen() {
    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Mandelbox))
        .unwrap();
    let id = e.scene.active().unwrap().id;
    let sdf = |e: &Editor| e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf(&e).box_limit, 1.0);
    assert!(!sdf(&e).rotate);
    assert_eq!(sdf(&e).rotation_axis, [0.0, 0.0, 1.0]);
    assert_eq!(sdf(&e).rotation_angle, 0.0);

    for edit in [
        SdfEdit::BoxLimit(0.7),
        SdfEdit::Rotate(true),
        SdfEdit::RotationAxis([0.0, 0.0, 2.0]),
        SdfEdit::RotationAngle(30.0),
    ] {
        e.dispatch(Command::EditSdf { item: id, edit }).unwrap();
    }
    assert_eq!(sdf(&e).box_limit, 0.7);
    assert!(sdf(&e).rotate);
    assert_eq!(sdf(&e).rotation_axis, [0.0, 0.0, 2.0]);
    assert_eq!(sdf(&e).rotation_angle, 30.0);

    e.dispatch(Command::Undo).unwrap();
    assert_eq!(sdf(&e).rotation_angle, 0.0);
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(sdf(&e).rotation_angle, 30.0);

    // A zero box limit and a zero axis with rotation on are refused, leaving
    // the item untouched.
    assert!(
        e.dispatch(Command::EditSdf {
            item: id,
            edit: SdfEdit::BoxLimit(0.0),
        })
        .is_err()
    );
    assert!(
        e.dispatch(Command::EditSdf {
            item: id,
            edit: SdfEdit::RotationAxis([0.0, 0.0, 0.0]),
        })
        .is_err()
    );
    assert_eq!(sdf(&e).box_limit, 0.7);
    assert_eq!(sdf(&e).rotation_axis, [0.0, 0.0, 2.0]);

    let dir = std::env::temp_dir().join(format!("operandi-sdf-mandelbox-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("box.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    let saved = back.item(id).unwrap().sdf.as_ref().unwrap();
    assert_eq!(saved.box_limit, 0.7);
    assert!(saved.rotate);
    assert_eq!(saved.rotation_axis, [0.0, 0.0, 2.0]);
    assert_eq!(saved.rotation_angle, 30.0);
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn a_quaternion_variant_edits_undoes_and_survives_save_and_reopen() {
    let mut e = Editor::default();
    e.dispatch(Command::AddItem(AddItemKind::Quaternion))
        .unwrap();
    let id = e.scene.active().unwrap().id;
    let sdf = |e: &Editor| e.scene.item(id).unwrap().sdf.clone().unwrap();
    assert_eq!(sdf(&e).variant, SdfVariant::Standard);

    e.dispatch(Command::EditSdf {
        item: id,
        edit: SdfEdit::Variant(SdfVariant::Abs),
    })
    .unwrap();
    assert_eq!(sdf(&e).variant, SdfVariant::Abs);
    e.dispatch(Command::Undo).unwrap();
    assert_eq!(sdf(&e).variant, SdfVariant::Standard);
    e.dispatch(Command::Redo).unwrap();
    assert_eq!(sdf(&e).variant, SdfVariant::Abs);

    let dir = std::env::temp_dir().join(format!("operandi-sdf-variant-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("variant.opscene");
    persistence::save(&path, &e.scene).unwrap();
    let back = persistence::load(&path).unwrap();
    assert_eq!(
        back.item(id).unwrap().sdf.as_ref().unwrap().variant,
        SdfVariant::Abs
    );
    std::fs::remove_dir_all(&dir).ok();
}

#[test]
fn a_keyed_power_curve_breathes_and_its_loop_seam_closes() {
    use operandi_core::evaluate::Purpose;

    let mut e = Editor::default();
    let id = add_bulb(&mut e);
    // Frame 0 keeps the default 8; key the top and the return.
    ok(&mut e, &format!("operandi.key.set channels:{id}:power"));
    for (frame, power) in [(48, 8.8), (96, 8.0)] {
        ok(&mut e, &format!("operandi.time.set frame:{frame}"));
        ok(&mut e, &format!("item.channel power {power} item:{id}"));
        ok(&mut e, &format!("operandi.key.set channels:{id}:power"));
    }
    ok(&mut e, "operandi.time.range start:0 end:96");
    ok(&mut e, &format!("operandi.curve.cycle channels:{id}:power"));

    // The value a renderer reads (`scene_sdfs` takes the posed item): three
    // different frames give three different values, and the loop's frame 96
    // is its frame 0.
    let mut powers = Vec::new();
    for frame in [0, 24, 48, 96] {
        ok(&mut e, &format!("operandi.time.set frame:{frame}"));
        let scene = e.evaluated(Purpose::Final);
        powers.push(scene.item(id).unwrap().sdf.as_ref().unwrap().power);
    }
    assert!((powers[0] - 8.0).abs() < 1e-9, "{powers:?}");
    assert!((powers[2] - 8.8).abs() < 1e-9, "{powers:?}");
    assert!(powers[1] > 8.0 && powers[1] < 8.8, "{powers:?}");
    assert!(
        (powers[0] - powers[3]).abs() < 1e-9,
        "cycle seam: {powers:?}"
    );
}
