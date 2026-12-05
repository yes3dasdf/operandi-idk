//! Inline OSL surfaces, stored per polygon material tag.
//!
//! This is the document side of the tetopath OSL path. tetopath compiles an
//! `OslShader` scene item and a `Material.osl` link; Operandi keeps the
//! source and its authored parameters on the material tag so a scene can be
//! saved and reopened without a sidecar file. The adapter in
//! `operandi-tetopath` turns this into that item/link pair.
//!
//! Cycles has no OSL interpreter. A material carrying one still has its
//! ordinary Principled values; Cycles renders those and the UI reports that
//! the OSL surface is tetopath-only. That keeps the fallback visible instead
//! of silently pretending the two renderers agree.

use std::collections::BTreeMap;

use serde::{Deserialize, Serialize};

/// What an OSL program produces. tetopath's three implemented roles; its
/// volume, displacement and SDF roles are named refusals, so they are not
/// offered here yet.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum OslRole {
    /// Writes `OslSurface` slots such as albedo and roughness.
    #[default]
    Surface,
    /// Writes a closure packet (the full BSDF).
    Closure,
    /// Writes arbitrary pattern outputs.
    Pattern,
}

impl OslRole {
    /// The `role` channel tetopath reads.
    pub fn channel_name(self) -> &'static str {
        match self {
            OslRole::Surface => "surface",
            OslRole::Closure => "closure",
            OslRole::Pattern => "pattern",
        }
    }

    pub const ALL: [OslRole; 3] = [OslRole::Surface, OslRole::Closure, OslRole::Pattern];

    pub fn label(self) -> &'static str {
        match self {
            OslRole::Surface => "Surface",
            OslRole::Closure => "Closure",
            OslRole::Pattern => "Pattern",
        }
    }
}

/// One authored OSL input. The variant picks the tetopath channel type:
/// `param.<name>` as a float, int, colour or string.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(tag = "type", content = "value", rename_all = "lowercase")]
pub enum OslParameter {
    Float(f64),
    Int(i64),
    Color([f64; 3]),
    String(String),
}

impl OslParameter {
    fn validate(&self) -> Result<(), String> {
        match self {
            OslParameter::Float(v) if !v.is_finite() => Err("must be a finite number".into()),
            OslParameter::Color(c) if !c.iter().all(|v| v.is_finite()) => {
                Err("colour components must be finite".into())
            }
            OslParameter::String(s) if s.len() > 4096 => {
                Err("a string is limited to 4096 bytes".into())
            }
            _ => Ok(()),
        }
    }
}

/// An inline OSL shader attached to a material tag.
#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct OslShader {
    /// OSL source text sent as `sourceInline`. Empty means no shader.
    pub source: String,
    #[serde(default)]
    pub role: OslRole,
    /// Values for the shader's reflected parameters, by authored name
    /// (dotted struct fields use their dotted name).
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pub parameters: BTreeMap<String, OslParameter>,
}

/// A source larger than this is almost certainly a mistake (or a file the
/// editor should stream instead of storing per tag).
const MAX_SOURCE_BYTES: usize = 1024 * 1024;

impl OslShader {
    pub fn is_empty(&self) -> bool {
        self.source.trim().is_empty()
    }

    pub fn validate(&self) -> Result<(), String> {
        if self.is_empty() {
            return Err("OSL source is empty".into());
        }
        if self.source.len() > MAX_SOURCE_BYTES {
            return Err(format!("OSL source is limited to {MAX_SOURCE_BYTES} bytes"));
        }
        for (name, value) in &self.parameters {
            if name.trim().is_empty()
                || name.len() > 256
                || name.chars().any(|c| c.is_control() || c.is_whitespace())
            {
                return Err(format!("invalid OSL parameter name {name:?}"));
            }
            value
                .validate()
                .map_err(|e| format!("OSL parameter {name:?}: {e}"))?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn role_names_match_tetopath_channels() {
        assert_eq!(OslRole::Surface.channel_name(), "surface");
        assert_eq!(OslRole::Closure.channel_name(), "closure");
        assert_eq!(OslRole::Pattern.channel_name(), "pattern");
    }

    #[test]
    fn rejects_empty_source_and_bad_parameters() {
        assert!(OslShader::default().validate().is_err());
        let mut shader = OslShader {
            source: "shader s() { }".into(),
            ..Default::default()
        };
        shader
            .parameters
            .insert("gain".into(), OslParameter::Float(f64::NAN));
        assert!(shader.validate().is_err());
        shader
            .parameters
            .insert("gain".into(), OslParameter::Float(1.0));
        assert!(shader.validate().is_ok());
    }

    #[test]
    fn inline_source_survives_a_json_round_trip() {
        let shader = OslShader {
            source: "shader s(output color c = 0) { c = color(0.2, 0.4, 0.6); }".into(),
            role: OslRole::Closure,
            parameters: BTreeMap::from([
                ("gain".into(), OslParameter::Float(2.0)),
                ("tint".into(), OslParameter::Color([1.0, 0.5, 0.25])),
            ]),
        };
        let text = serde_json::to_string(&shader).unwrap();
        assert_eq!(serde_json::from_str::<OslShader>(&text).unwrap(), shader);
    }

    #[test]
    fn a_material_keeps_its_osl_through_save_and_reopen() {
        let material = crate::Material {
            osl: Some(OslShader {
                source: "shader m(output color c = 0) { c = color(0.1); }".into(),
                ..Default::default()
            }),
            ..Default::default()
        };
        let text = serde_json::to_string(&material).unwrap();
        assert_eq!(
            serde_json::from_str::<crate::Material>(&text).unwrap(),
            material
        );
        // A tag without OSL writes no field, so old scenes stay as they were.
        let plain = serde_json::to_string(&crate::Material::default()).unwrap();
        assert!(!plain.contains("osl"));
    }
}
