//! Control-point curves for the Curve post layer (PFX-4): tetopath's
//! `"x,y x,y ..."` point lists, validated host-side before a packet is
//! built. Absent or empty lists are the exact identity.
use serde::{Deserialize, Serialize};

/// Most points in one curve (tetopath `kCurveMaxPoints`).
pub const CURVE_MAX_POINTS: usize = 32;
/// Largest x/y coordinate for a value curve (tetopath `kCurveMaxCoordinate`).
pub const CURVE_MAX_COORDINATE: f64 = 1.0e6;
/// Largest hue-curve x (degrees).
pub const CURVE_MAX_HUE_X: f64 = 360.0;
/// Hue-curve y (shift in degrees) range.
pub const CURVE_HUE_Y_RANGE: std::ops::RangeInclusive<f64> = -360.0..=360.0;

/// A curve's control points: `(x, y)` pairs with strictly increasing x.
/// Empty is the identity.
#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(transparent)]
pub struct CurvePoints(pub Vec<[f64; 2]>);

impl CurvePoints {
    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }

    /// Check finiteness, strict x increase, the point cap and the coordinate
    /// bounds (`x_lo..=x_hi`, `y_lo..=y_hi`).
    pub fn validate(&self, x_lo: f64, x_hi: f64, y_lo: f64, y_hi: f64) -> crate::Result<()> {
        if self.0.len() > CURVE_MAX_POINTS {
            return Err(format!(
                "Curve points are capped at {CURVE_MAX_POINTS} points"
            ));
        }
        let mut last_x = f64::NEG_INFINITY;
        for [x, y] in &self.0 {
            if !(x.is_finite() && y.is_finite()) {
                return Err("Curve point coordinates must be finite numbers".into());
            }
            if *x <= last_x {
                return Err("Curve point x values must strictly increase".into());
            }
            if !(x_lo..=x_hi).contains(x) || !(y_lo..=y_hi).contains(y) {
                return Err(format!(
                    "Curve points must have x in {x_lo}..{x_hi} and y in {y_lo}..{y_hi}"
                ));
            }
            last_x = *x;
        }
        Ok(())
    }

    pub fn validate_value_curve(&self) -> crate::Result<()> {
        self.validate(0.0, CURVE_MAX_COORDINATE, 0.0, CURVE_MAX_COORDINATE)
    }

    pub fn validate_hue_curve(&self) -> crate::Result<()> {
        self.validate(
            0.0,
            CURVE_MAX_HUE_X,
            *CURVE_HUE_Y_RANGE.start(),
            *CURVE_HUE_Y_RANGE.end(),
        )
    }

    /// Read tetopath's `"x,y x,y ..."` text form (whitespace-separated
    /// point pairs, finite numbers, strictly increasing x, point cap).
    pub fn parse(text: &str) -> crate::Result<Self> {
        let mut points = Vec::new();
        for token in text.split_whitespace() {
            let mut parts = token.split(',');
            let (Some(xs), Some(ys), None) = (parts.next(), parts.next(), parts.next()) else {
                return Err(format!("Expected 'x,y' point pairs, got '{token}'"));
            };
            let x: f64 = xs
                .trim()
                .parse()
                .map_err(|_| format!("Expected a finite number in point '{token}'"))?;
            let y: f64 = ys
                .trim()
                .parse()
                .map_err(|_| format!("Expected a finite number in point '{token}'"))?;
            if !(x.is_finite() && y.is_finite()) {
                return Err(format!("Expected finite numbers in point '{token}'"));
            }
            if let Some(last) = points.last() {
                let last: &[f64; 2] = last;
                if x <= last[0] {
                    return Err("Curve point x values must strictly increase".into());
                }
            }
            points.push([x, y]);
            if points.len() > CURVE_MAX_POINTS {
                return Err(format!("Too many curve points (cap {CURVE_MAX_POINTS})"));
            }
        }
        Ok(Self(points))
    }

    /// The scene/packet text form; empty for an identity curve.
    pub fn format_text(&self) -> String {
        self.0
            .iter()
            .map(|[x, y]| format!("{x},{y}"))
            .collect::<Vec<_>>()
            .join(" ")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_format_round_trips() {
        let c = CurvePoints::parse("0,0 0.5,0.25 1,1").unwrap();
        assert_eq!(c.0, vec![[0.0, 0.0], [0.5, 0.25], [1.0, 1.0]]);
        assert_eq!(c.format_text(), "0,0 0.5,0.25 1,1");
        assert!(c.validate_value_curve().is_ok());
        assert!(CurvePoints::parse("").unwrap().is_empty());
    }

    #[test]
    fn malformed_points_are_rejected() {
        for bad in [
            "0,0 0.5", "0,0,1", "a,b", "NaN,1", "inf,1", "1,1 0,0", "1,1 1,2", ",1", "1,",
        ] {
            assert!(CurvePoints::parse(bad).is_err(), "{bad}");
        }
        let too_many: String = (0..=CURVE_MAX_POINTS)
            .map(|i| format!("{i},0"))
            .collect::<Vec<_>>()
            .join(" ");
        assert!(CurvePoints::parse(&too_many).is_err());
        assert!(
            CurvePoints(vec![[0.0; 2]; CURVE_MAX_POINTS + 1])
                .validate_value_curve()
                .is_err()
        );
        assert!(
            CurvePoints(vec![[400.0, 0.0]])
                .validate_hue_curve()
                .is_err()
        );
        assert!(
            CurvePoints(vec![[10.0, 361.0]])
                .validate_hue_curve()
                .is_err()
        );
        assert!(
            CurvePoints(vec![[10.0, -361.0]])
                .validate_hue_curve()
                .is_err()
        );
    }
}
