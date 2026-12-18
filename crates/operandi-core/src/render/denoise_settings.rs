//! Denoiser choice and knobs shared by the Render item and the Preview
//! Settings (PFX-2). The names mirror tetopath's `Denoise` post item, so
//! a saved value reaches the packet unchanged and tetopath's own reader
//! accepts it without translation.
use serde::{Deserialize, Serialize};

/// Default OIDN blend weight (tetopath `Denoise.strength`, 0..1).
pub const DEFAULT_DENOISE_STRENGTH: f64 = 0.5;

/// Which denoiser the Denoise step asks for.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum DenoiseMethod {
    /// The engine's own choice: OIDN when compiled in, the bilateral
    /// fallback otherwise (tetopath's historical behaviour).
    #[default]
    Auto,
    /// OpenImageDenoise explicitly.
    Oidn,
    /// tetopath's clean-room guided à-trous filter.
    Atrous,
    /// Opt-in MetalFX temporal denoiser (macOS 26+ and M3 or newer).
    MetalFx,
}

impl DenoiseMethod {
    pub const ALL: [Self; 4] = [Self::Auto, Self::Oidn, Self::Atrous, Self::MetalFx];
    pub fn label(self) -> &'static str {
        match self {
            Self::Auto => "Auto",
            Self::Oidn => "OIDN",
            Self::Atrous => "À-trous",
            Self::MetalFx => "MetalFX",
        }
    }
    /// The exact name tetopath's `Denoise.method` channel takes.
    pub fn tetopath_name(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::Oidn => "oidn",
            Self::Atrous => "atrous",
            Self::MetalFx => "metalfx",
        }
    }
    pub fn is_auto(self) -> bool {
        self == Self::Auto
    }
}

/// OIDN filter quality (tetopath `Denoise.quality`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum DenoiseQuality {
    #[default]
    Fast,
    Balanced,
    High,
}

impl DenoiseQuality {
    pub const ALL: [Self; 3] = [Self::Fast, Self::Balanced, Self::High];
    pub fn label(self) -> &'static str {
        match self {
            Self::Fast => "Fast",
            Self::Balanced => "Balanced",
            Self::High => "High",
        }
    }
    pub fn tetopath_name(self) -> &'static str {
        match self {
            Self::Fast => "fast",
            Self::Balanced => "balanced",
            Self::High => "high",
        }
    }
}

/// OIDN compute device (tetopath `Denoise.device`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum DenoiseDevice {
    #[default]
    Auto,
    Cpu,
    Metal,
}

impl DenoiseDevice {
    pub const ALL: [Self; 3] = [Self::Auto, Self::Cpu, Self::Metal];
    pub fn label(self) -> &'static str {
        match self {
            Self::Auto => "Auto",
            Self::Cpu => "CPU",
            Self::Metal => "Metal",
        }
    }
    pub fn tetopath_name(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::Cpu => "cpu",
            Self::Metal => "metal",
        }
    }
}

/// Whether the denoiser uses the albedo/normal guides (tetopath
/// `Denoise.guides`): "auto" keeps the historical behaviour, "on" asks
/// explicitly and "off" forces the colour-only filter.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum DenoiseGuides {
    #[default]
    Auto,
    On,
    Off,
}

impl DenoiseGuides {
    pub const ALL: [Self; 3] = [Self::Auto, Self::On, Self::Off];
    pub fn label(self) -> &'static str {
        match self {
            Self::Auto => "Auto",
            Self::On => "On",
            Self::Off => "Off",
        }
    }
    pub fn tetopath_name(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::On => "on",
            Self::Off => "off",
        }
    }
}

/// The denoise knobs (everything except the master switch). Defaults are
/// tetopath's own, so a scene without these rows renders as before.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct DenoiseSettings {
    /// Which denoiser the step asks for.
    pub method: DenoiseMethod,
    /// OIDN blend weight, 0..1 (0 raw, 1 full denoised output).
    pub strength: f64,
    /// OIDN filter quality.
    pub quality: DenoiseQuality,
    /// OIDN compute device.
    pub device: DenoiseDevice,
    /// Albedo/normal guide policy.
    pub guides: DenoiseGuides,
}

impl Default for DenoiseSettings {
    fn default() -> Self {
        Self {
            method: DenoiseMethod::Auto,
            strength: DEFAULT_DENOISE_STRENGTH,
            quality: DenoiseQuality::Fast,
            device: DenoiseDevice::Auto,
            guides: DenoiseGuides::Auto,
        }
    }
}

impl DenoiseSettings {
    pub fn is_default(&self) -> bool {
        *self == Self::default()
    }

    pub fn validate(&self) -> crate::Result<()> {
        if !(self.strength.is_finite() && (0.0..=1.0).contains(&self.strength)) {
            return Err("Denoise Strength must be 0 to 100 %".into());
        }
        Ok(())
    }

    /// The packet channels for a `Denoise` item: always the method, then
    /// every knob that leaves tetopath's default (so a default scene's
    /// packet is unchanged).
    pub fn packet_channels(&self) -> Vec<(&'static str, String)> {
        let d = Self::default();
        let mut out = vec![("method", self.method.tetopath_name().to_string())];
        if self.strength != d.strength {
            out.push(("strength", format!("{}", self.strength)));
        }
        if self.quality != d.quality {
            out.push(("quality", self.quality.tetopath_name().to_string()));
        }
        if self.device != d.device {
            out.push(("device", self.device.tetopath_name().to_string()));
        }
        if self.guides != d.guides {
            out.push(("guides", self.guides.tetopath_name().to_string()));
        }
        out
    }
}
