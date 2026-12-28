use std::env;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=assets/app.rc");
    println!("cargo:rerun-if-changed=assets/logo.ico");

    if env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }

    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR not set"));
    let target_env = env::var("CARGO_CFG_TARGET_ENV").unwrap_or_default();

    if target_env == "msvc" {
        let res_path = out_dir.join("app.res");
        let status = Command::new("rc.exe")
            .args([
                "/I",
                "assets",
                "/fo",
                res_path.to_str().expect("valid utf-8 path"),
                "assets/app.rc",
            ])
            .status();
        if let Ok(s) = status {
            if s.success() {
                println!("cargo:rustc-link-arg={}", res_path.display());
            }
        }
    } else {
        let res_path = out_dir.join("app.res");
        let candidates = ["windres", "x86_64-w64-mingw32-windres"];
        for tool in candidates {
            if let Ok(status) = Command::new(tool)
                .args([
                    "-I",
                    "assets",
                    "-O",
                    "coff",
                    "assets/app.rc",
                    res_path.to_str().expect("valid utf-8 path"),
                ])
                .status()
            {
                if status.success() {
                    println!("cargo:rustc-link-arg={}", res_path.display());
                    return;
                }
            }
        }
        panic!("failed to compile Windows icon resource with windres");
    }
}
