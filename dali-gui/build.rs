use std::env;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=assets/app.rc");
    println!("cargo:rerun-if-changed=assets/logo.ico");

    if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR not set"));
        let res_path = out_dir.join("app.res");

        let status = Command::new("windres")
            .args([
                "-I",
                "assets",
                "-O",
                "coff",
                "assets/app.rc",
                res_path.to_str().expect("valid utf-8 path"),
            ])
            .status()
            .expect("failed to execute windres");

        assert!(status.success(), "windres failed with status: {status}");
        println!("cargo:rustc-link-arg={}", res_path.display());
    }
}
