//! With `--features tetopath`, lets the studio binary find
//! liboperandi_tetopath at run time in the development install folder
//! (the tetopath crate's build script names it `DEP_OPERANDI_TETOPATH_ROOT`).
fn main() {
    println!("cargo:rerun-if-env-changed=DEP_OPERANDI_TETOPATH_ROOT");
    let Ok(dir) = std::env::var("DEP_OPERANDI_TETOPATH_ROOT") else {
        return;
    };
    match std::env::var("CARGO_CFG_TARGET_OS").as_deref() {
        Ok("macos") => println!("cargo:rustc-link-arg=-Wl,-rpath,{dir}"),
        Ok("linux") => println!("cargo:rustc-link-arg=-Wl,-rpath,{dir}"),
        _ => {}
    }
}
