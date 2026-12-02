use snow_draw_engine_core::{
    ColorRgba8, Point,
    arrow::{ArrowPathCommand, ArrowType, StrokeStyle},
};
use snow_draw_engine_document::*;
fn brace(points: [Point<f64>; 3]) -> ArrowData {
    let mut a = ArrowData::from_global_points(
        &points,
        ColorRgba8 {
            r: 245,
            g: 34,
            b: 45,
            a: 255,
        },
        2.0,
        StrokeStyle::Solid,
        ArrowType::Straight,
        None,
        None,
    )
    .unwrap();
    a.linear_kind = LinearElementKind::Bracket;
    a.fill = Default::default();
    a
}
fn point(x: f64, y: f64) -> Point<f64> {
    Point::new(x, y)
}
#[test]
fn bracket_snap_points_preserve_exact_canvas_controls_without_stroke_or_bounds() {
    for mirror in [-1.0, 1.0] {
        let points = [
            point(120. * mirror, 20.),
            point(40. * mirror, 90.),
            point(100. * mirror, 200.),
        ];
        let mut arrow = brace(points);
        arrow.stroke_width = 72.;
        assert_eq!(bracket_snap_points(&arrow), Some(points));
        arrow.linear_kind = LinearElementKind::Line;
        assert!(bracket_snap_points(&arrow).is_none());
        arrow.linear_kind = LinearElementKind::Bracket;
        arrow.points.pop();
        assert!(bracket_snap_points(&arrow).is_none());
    }
    let mut arrow = brace([point(0., 0.), point(80., 100.), point(0., 200.)]);
    arrow.x = f64::INFINITY;
    assert!(bracket_snap_points(&arrow).is_none());
}
#[test]
fn bracket_path_has_four_cubics_exact_controls_and_tight_bounds() {
    let a = brace([point(0., 0.), point(80., 100.), point(0., 200.)]);
    validate_arrow(&a).unwrap();
    assert!(a.is_linear_annotation());
    assert!(
        !a.is_generated_annotation(),
        "brackets have no generated label"
    );
    let commands = a.path_commands();
    assert_eq!(commands.len(), 5);
    assert!(
        commands[1..]
            .iter()
            .all(|c| matches!(c, ArrowPathCommand::CubicTo { .. }))
    );
    let bounds = arrow_bounds(&a);
    assert_eq!(bounds.min_x, -1.);
    assert_eq!(bounds.max_x, 81.);
    assert_eq!(bounds.min_y, -1.);
    assert_eq!(bounds.max_y, 201.);
    assert!(arrow_hit_test(&a, point(40., 50.), 0.1));
    assert!(
        !arrow_hit_test(&a, point(0., 100.), 2.),
        "the editing guide is not a painted stroke"
    );
    assert!(
        !arrow_hit_test(&a, point(20., 25.), 0.1),
        "do not hit the control polygon"
    );
}
#[test]
fn bracket_geometry_is_covariant_under_rotation_mirroring_and_extreme_apices() {
    for depth in [-80., 0., 0.001, 80., 10000.] {
        for height in [-100., 0., 100., 200., 350.] {
            for rotation in [
                0_f64,
                0.37,
                std::f64::consts::FRAC_PI_2,
                std::f64::consts::PI,
            ] {
                let transform = |p: Point<f64>| {
                    point(
                        30. + p.x * rotation.cos() - p.y * rotation.sin(),
                        -20. + p.x * rotation.sin() + p.y * rotation.cos(),
                    )
                };
                let a = brace([point(0., 0.), point(depth, height), point(0., 200.)]);
                let b = brace(
                    a.global_points()
                        .try_into()
                        .unwrap_or([point(0., 0.); 3])
                        .map(transform),
                );
                validate_arrow(&b).unwrap();
                let sa = bracket_segments(&a).unwrap();
                let sb = bracket_segments(&b).unwrap();
                for (left, right) in sa.into_iter().flatten().zip(sb.into_iter().flatten()) {
                    let expected = transform(left);
                    assert!(
                        (right.x - expected.x).abs() < 1e-8 && (right.y - expected.y).abs() < 1e-8
                    );
                }
                let bounds = bracket_bounds(&b);
                let state = ElementData::Arrow(b.clone()).state_rect();
                assert_eq!(state.min_x, bounds.min_x + 1.0);
                assert_eq!(state.max_y, bounds.max_y - 1.0);
                for segment in sb {
                    for step in 0..=100 {
                        let t = f64::from(step) / 100.;
                        let u = 1. - t;
                        let p = point(
                            u * u * u * segment[0].x
                                + 3. * u * u * t * segment[1].x
                                + 3. * u * t * t * segment[2].x
                                + t * t * t * segment[3].x,
                            u * u * u * segment[0].y
                                + 3. * u * u * t * segment[1].y
                                + 3. * u * t * t * segment[2].y
                                + t * t * t * segment[3].y,
                        );
                        assert!(
                            p.x >= bounds.min_x
                                && p.x <= bounds.max_x
                                && p.y >= bounds.min_y
                                && p.y <= bounds.max_y
                        );
                        assert!(bracket_hit_test(&b, p, 0.1));
                    }
                }
            }
        }
    }
}
#[test]
fn bracket_edits_preserve_unmoved_points_and_reject_coincident_endpoints() {
    let a = brace([point(10., 20.), point(80., 100.), point(10., 200.)]);
    let b = bracket_with_moved_points(&a, &[0, 2], point(20., 30.)).unwrap();
    assert_eq!(
        b.global_points(),
        vec![point(30., 50.), point(80., 100.), point(30., 230.)]
    );
    assert!(bracket_with_moved_points(&a, &[0], point(0., 180.)).is_none());
    assert_eq!(
        bracket_with_moved_points(&a, &[0], point(0., 0.)).unwrap(),
        a
    );
    for width in [0., 73., f64::NAN] {
        let mut b = a.clone();
        b.stroke_width = width;
        assert!(validate_arrow(&b).is_err());
    }
    let serialized = serde_json::to_string(&b).unwrap();
    assert_eq!(serde_json::from_str::<ArrowData>(&serialized).unwrap(), b);
}

#[test]
fn symbol_conversion_uses_curve_extrema_and_carries_only_an_unedited_brackets_width() {
    for controls in [
        [point(0., 0.), point(80., 100.), point(0., 200.)],
        [point(10., -20.), point(-105., 135.), point(190., 80.)],
    ] {
        let mut bracket = brace(controls);
        bracket.rotation = 0.9;
        bracket.opacity = 0.65;
        let bounds = bracket_geometry_bounds(&bracket);
        let width = bounds.width().min(bounds.height());
        for stroke in [1., 72.] {
            bracket.stroke_width = stroke;
            let check = converted_symbol(&bracket, SymbolType::CheckMark).unwrap();
            validate_arrow(&check).unwrap();
            let rect = ElementData::Arrow(check.clone()).state_rect();
            assert!(
                (rect.center_x() - bounds.center_x()).abs() < 1e-8
                    && (rect.center_y() - bounds.center_y()).abs() < 1e-8
            );
            assert!(
                (rect.width() - width).abs() < 1e-8 && (rect.height() - width * 0.75).abs() < 1e-8
            );
            assert_eq!(check.rotation, 0.);
            assert_eq!(check.opacity, 0.65);
            let fitted = converted_symbol(&check, SymbolType::Bracket).unwrap();
            let fitted: ArrowData =
                serde_json::from_slice(&serde_json::to_vec(&fitted).unwrap()).unwrap();
            let moved = bracket_with_moved_points(&fitted, &[0, 1, 2], point(11., -7.)).unwrap();
            let cross = converted_symbol(&moved, SymbolType::Cross).unwrap();
            assert!((ElementData::Arrow(cross).state_rect().width() - width).abs() < 1e-8);
            let edited = bracket_with_moved_points(&moved, &[1], point(14., 5.)).unwrap();
            assert_eq!(edited.symbol_reference_width, None);
            let updated = bracket_geometry_bounds(&edited);
            let cross = converted_symbol(&edited, SymbolType::Cross).unwrap();
            assert!(
                (ElementData::Arrow(cross).state_rect().width()
                    - updated.width().min(updated.height()))
                .abs()
                    < 1e-8
            );
        }
    }
    let flat = brace([point(0., 0.), point(0., 30.), point(0., 80.)]);
    assert!(converted_symbol(&flat, SymbolType::Cross).is_none());
}

#[test]
fn symbol_cross_hits_only_its_two_visible_diagonals() {
    let cross = new_symbol_mark(
        SymbolType::Cross,
        point(0., 0.),
        80.,
        0.,
        ColorRgba8 {
            r: 0,
            g: 0,
            b: 0,
            a: 255,
        },
        2.,
    )
    .unwrap();
    for x in [-32., 0., 32.] {
        for y in [x, -x] {
            assert!(arrow_hit_test(&cross, point(x, y), 0.));
        }
    }
    for p in [
        point(0., -40.),
        point(0., 40.),
        point(-40., 0.),
        point(40., 0.),
    ] {
        assert!(!arrow_hit_test(&cross, p, 1.));
    }
}
