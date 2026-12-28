#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use eframe::egui;
use std::fs;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::Command;

const APP_NAME: &str = "OSRAM OPTOTRONIC DALI Controller";
const APP_VERSION: &str = "0.1.0";
const APP_EXE_NAME: &str = "dali-gui.exe";
const REG_KEY: &str = r"HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\OSRAM-DALI-Controller";
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

const LOGO_PNG: &[u8] = include_bytes!("../../assets/logo.png");
const APP_EXE_BYTES: &[u8] = include_bytes!("../../target/release/dali-gui.exe");
const DATASHEET_BYTES: &[u8] = include_bytes!("../../../HANDOFF_DATASHEET.md");

enum Step {
    Ready,
    Installed(String),
    Uninstalled(String),
    Error(String),
}

struct SetupApp {
    install_dir: String,
    create_desktop: bool,
    create_start_menu: bool,
    launch_after: bool,
    step: Step,
    logo_texture: Option<egui::TextureHandle>,
}

impl SetupApp {
    fn new(cc: &eframe::CreationContext<'_>, auto_uninstall: bool) -> Self {
        let local_app = std::env::var("LOCALAPPDATA").unwrap_or_else(|_| r"C:\Users\Public".into());
        let default_dir = PathBuf::from(local_app)
            .join("Programs")
            .join("OSRAM DALI Controller")
            .to_string_lossy()
            .to_string();

        let logo_texture = eframe::icon_data::from_png_bytes(LOGO_PNG).ok().map(|icon| {
            let color_image = egui::ColorImage::from_rgba_unmultiplied(
                [icon.width as usize, icon.height as usize],
                &icon.rgba,
            );
            cc.egui_ctx.load_texture(
                "setup_logo",
                color_image,
                egui::TextureOptions::LINEAR,
            )
        });

        let mut app = Self {
            install_dir: default_dir,
            create_desktop: true,
            create_start_menu: true,
            launch_after: true,
            step: Step::Ready,
            logo_texture,
        };

        if auto_uninstall {
            app.run_uninstall();
        }
        app
    }

    fn run_install(&mut self) {
        let dir = PathBuf::from(self.install_dir.trim());
        if dir.as_os_str().is_empty() {
            self.step = Step::Error("Install directory cannot be empty.".into());
            return;
        }

        if let Err(e) = fs::create_dir_all(&dir) {
            self.step = Step::Error(format!("Failed to create directory: {e}"));
            return;
        }

        let exe_path = dir.join(APP_EXE_NAME);
        if let Err(e) = fs::write(&exe_path, APP_EXE_BYTES) {
            self.step = Step::Error(format!(
                "Failed to write {APP_EXE_NAME} (is it currently running?): {e}"
            ));
            return;
        }

        let _ = fs::write(dir.join("HANDOFF_DATASHEET.md"), DATASHEET_BYTES);

        // Copy self as uninstaller so Windows Settings -> Apps can uninstall cleanly
        let uninst_path = dir.join("uninstall.exe");
        if let Ok(self_exe) = std::env::current_exe() {
            let _ = fs::copy(self_exe, &uninst_path);
        }

        if self.create_desktop {
            if let Ok(profile) = std::env::var("USERPROFILE") {
                let lnk = PathBuf::from(profile)
                    .join("Desktop")
                    .join(format!("{APP_NAME}.lnk"));
                let _ = create_shortcut(&lnk, &exe_path, &dir);
            }
        }

        if self.create_start_menu {
            if let Ok(appdata) = std::env::var("APPDATA") {
                let lnk = PathBuf::from(appdata)
                    .join(r"Microsoft\Windows\Start Menu\Programs")
                    .join(format!("{APP_NAME}.lnk"));
                let _ = create_shortcut(&lnk, &exe_path, &dir);
            }
        }

        register_uninstaller(&dir, &exe_path, &uninst_path);

        if self.launch_after {
            let _ = Command::new(&exe_path).current_dir(&dir).spawn();
        }

        self.step = Step::Installed(format!(
            "Successfully installed to:\n{}",
            dir.display()
        ));
    }

    fn run_uninstall(&mut self) {
        let dir = PathBuf::from(self.install_dir.trim());

        if let Ok(profile) = std::env::var("USERPROFILE") {
            let _ = fs::remove_file(
                PathBuf::from(profile)
                    .join("Desktop")
                    .join(format!("{APP_NAME}.lnk")),
            );
        }
        if let Ok(appdata) = std::env::var("APPDATA") {
            let _ = fs::remove_file(
                PathBuf::from(appdata)
                    .join(r"Microsoft\Windows\Start Menu\Programs")
                    .join(format!("{APP_NAME}.lnk")),
            );
        }

        let _ = fs::remove_file(dir.join(APP_EXE_NAME));
        let _ = fs::remove_file(dir.join("HANDOFF_DATASHEET.md"));
        let _ = fs::remove_dir(&dir);

        let _ = Command::new("reg")
            .args(["delete", REG_KEY, "/f"])
            .creation_flags(CREATE_NO_WINDOW)
            .status();

        self.step = Step::Uninstalled(format!(
            "Uninstalled {APP_NAME} and removed shortcuts."
        ));
    }
}

fn create_shortcut(lnk_path: &Path, target_exe: &Path, work_dir: &Path) -> std::io::Result<()> {
    let ps_script = format!(
        "$ws = New-Object -ComObject WScript.Shell; \
         $s = $ws.CreateShortcut('{}'); \
         $s.TargetPath = '{}'; \
         $s.WorkingDirectory = '{}'; \
         $s.IconLocation = '{},0'; \
         $s.Description = '{}'; \
         $s.Save()",
        lnk_path.display().to_string().replace('\'', "''"),
        target_exe.display().to_string().replace('\'', "''"),
        work_dir.display().to_string().replace('\'', "''"),
        target_exe.display().to_string().replace('\'', "''"),
        APP_NAME,
    );
    let status = Command::new("powershell")
        .args(["-NoProfile", "-WindowStyle", "Hidden", "-Command", &ps_script])
        .creation_flags(CREATE_NO_WINDOW)
        .status()?;
    if status.success() {
        Ok(())
    } else {
        Err(std::io::Error::new(
            std::io::ErrorKind::Other,
            "shortcut creation failed",
        ))
    }
}

fn register_uninstaller(install_dir: &Path, exe_path: &Path, uninst_path: &Path) {
    let uninst_cmd = format!("\"{}\" --uninstall", uninst_path.display());
    let entries = [
        ("DisplayName", APP_NAME.to_string()),
        ("DisplayVersion", APP_VERSION.to_string()),
        ("Publisher", "OSRAM DALI Test".to_string()),
        ("InstallLocation", install_dir.display().to_string()),
        ("DisplayIcon", exe_path.display().to_string()),
        ("UninstallString", uninst_cmd),
    ];
    for (name, val) in entries {
        let _ = Command::new("reg")
            .args(["add", REG_KEY, "/v", name, "/t", "REG_SZ", "/d", &val, "/f"])
            .creation_flags(CREATE_NO_WINDOW)
            .status();
    }
}

impl eframe::App for SetupApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        egui::CentralPanel::default().show(ctx, |ui| {
            ui.add_space(10.0);
            ui.horizontal(|ui| {
                if let Some(ref tex) = self.logo_texture {
                    ui.add(
                        egui::Image::new(tex)
                            .fit_to_exact_size(egui::vec2(56.0, 56.0))
                            .rounding(10.0),
                    );
                }
                ui.add_space(8.0);
                ui.vertical(|ui| {
                    ui.heading(
                        egui::RichText::new(APP_NAME)
                            .color(egui::Color32::from_rgb(255, 200, 87))
                            .strong(),
                    );
                    ui.label(format!("Setup Wizard — v{APP_VERSION}"));
                });
            });

            ui.add_space(12.0);
            ui.separator();
            ui.add_space(10.0);

            match &self.step {
                Step::Ready => {
                    ui.label(egui::RichText::new("Destination Folder:").strong());
                    ui.add_space(4.0);
                    ui.add(
                        egui::TextEdit::singleline(&mut self.install_dir)
                            .desired_width(ui.available_width()),
                    );

                    ui.add_space(12.0);
                    ui.checkbox(&mut self.create_desktop, "Create Desktop shortcut");
                    ui.checkbox(&mut self.create_start_menu, "Create Start Menu shortcut");
                    ui.checkbox(
                        &mut self.launch_after,
                        "Launch OSRAM OPTOTRONIC DALI Controller after installation",
                    );

                    ui.add_space(20.0);
                    ui.separator();
                    ui.add_space(10.0);

                    let already_installed =
                        PathBuf::from(self.install_dir.trim()).join(APP_EXE_NAME).exists();

                    ui.horizontal(|ui| {
                        let btn_text = if already_installed {
                            "Reinstall / Update"
                        } else {
                            "Install"
                        };
                        if ui
                            .add_sized(
                                egui::vec2(150.0, 36.0),
                                egui::Button::new(egui::RichText::new(btn_text).strong())
                                    .fill(egui::Color32::from_rgb(45, 135, 75)),
                            )
                            .clicked()
                        {
                            self.run_install();
                        }

                        if already_installed {
                            if ui
                                .add_sized(
                                    egui::vec2(110.0, 36.0),
                                    egui::Button::new("Uninstall")
                                        .fill(egui::Color32::from_rgb(150, 50, 50)),
                                )
                                .clicked()
                            {
                                self.run_uninstall();
                            }
                        }

                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            if ui.add_sized(egui::vec2(90.0, 36.0), egui::Button::new("Cancel")).clicked() {
                                ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                            }
                        });
                    });
                }
                Step::Installed(msg) => {
                    ui.colored_label(
                        egui::Color32::from_rgb(80, 220, 130),
                        egui::RichText::new("✓ Installation Complete").size(18.0).strong(),
                    );
                    ui.add_space(8.0);
                    ui.label(msg.clone());
                    ui.add_space(20.0);
                    if ui
                        .add_sized(egui::vec2(120.0, 36.0), egui::Button::new("Finish"))
                        .clicked()
                    {
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                }
                Step::Uninstalled(msg) => {
                    ui.colored_label(
                        egui::Color32::from_rgb(255, 200, 87),
                        egui::RichText::new("✓ Uninstalled").size(18.0).strong(),
                    );
                    ui.add_space(8.0);
                    ui.label(msg.clone());
                    ui.add_space(20.0);
                    if ui
                        .add_sized(egui::vec2(120.0, 36.0), egui::Button::new("Close"))
                        .clicked()
                    {
                        ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                }
                Step::Error(err) => {
                    ui.colored_label(
                        egui::Color32::from_rgb(255, 100, 100),
                        egui::RichText::new("⚠ Setup Error").size(18.0).strong(),
                    );
                    ui.add_space(8.0);
                    ui.label(err.clone());
                    ui.add_space(20.0);
                    if ui
                        .add_sized(egui::vec2(120.0, 36.0), egui::Button::new("Back"))
                        .clicked()
                    {
                        self.step = Step::Ready;
                    }
                }
            }
        });
    }
}

fn main() -> eframe::Result<()> {
    let auto_uninstall = std::env::args().any(|a| a == "--uninstall");

    let mut viewport = egui::ViewportBuilder::default()
        .with_inner_size([520.0, 310.0])
        .with_resizable(false)
        .with_title(format!("{APP_NAME} Setup"));

    if let Ok(icon) = eframe::icon_data::from_png_bytes(LOGO_PNG) {
        viewport = viewport.with_icon(std::sync::Arc::new(icon));
    }

    let options = eframe::NativeOptions {
        viewport,
        ..Default::default()
    };

    eframe::run_native(
        "OSRAM DALI Controller Setup",
        options,
        Box::new(move |cc| {
            cc.egui_ctx.set_visuals(egui::Visuals::dark());
            Ok(Box::new(SetupApp::new(cc, auto_uninstall)))
        }),
    )
}
