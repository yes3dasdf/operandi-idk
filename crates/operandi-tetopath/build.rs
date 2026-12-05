//! Links liboperandi_tetopath when the `tetopath` feature is on.
//!
//! The library comes from scripts/build-tetopath.sh, which installs it under
//! development/tetopath/install/lib. OPERANDI_TETOPATH_LIB_DIR overrides that.
use std::path::PathBuf;

fn main() {
    println!("cargo:rerun-if-env-changed=OPERANDI_TETOPATH_LIB_DIR");
    if std::env::var_os("CARGO_FEATURE_TETOPATH").is_none() {
        return;
    }
    let dir = std::env::var_os("OPERANDI_TETOPATH_LIB_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| {
            PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../development/tetopath/install/lib")
        });
    let dir = dir.canonicalize().unwrap_or_else(|_| {
        panic!(
            "tetopath library folder {} not found: run scripts/build-tetopath.sh \
             or set OPERANDI_TETOPATH_LIB_DIR",
            dir.display()
        )
    });
    println!("cargo:rustc-link-search=native={}", dir.display());
    println!("cargo:rustc-link-lib=dylib=operandi_tetopath");
    // Lets this crate's own tests find the library at run time; operandi-app
    // reads `root` (DE_OPERANDI_TETOPATH_ROOT) to do the same.
    if !cfg!(windows) {
        println!("cargo:rustc-link-arg=-Wl,-rpath,{}", dir.display());
    }
    println!("cargo:root={}", dir.display());
    // Metal kernels and the shader manifest, installed next to the library.
    let resources = dir.join("../share/tetopath");
    if let Ok(resources) = resources.canonicalize() {
        println!(
            "cargo:rustc-env=OPERANDI_TETOPATH_DEV_RESOURCES={}",
            resources.display()
        );
    }
}
