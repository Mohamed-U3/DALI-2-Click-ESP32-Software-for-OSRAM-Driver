#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use eframe::egui;
use std::io::{BufRead, BufReader, Write};
use std::sync::mpsc::{self, Receiver, Sender};
use std::thread;
use std::time::{Duration, Instant};

const LOGO_PNG: &[u8] = include_bytes!("../assets/logo.png");

// ---------------------------------------------------------------------------
// Messages between UI thread and background Serial worker thread
// ---------------------------------------------------------------------------

enum UiCmd {
    Connect(String),
    Disconnect,
    SendLine(String),
}

enum SerialEvent {
    Connected(String),
    Disconnected(String),
    Line(String),
    Error(String),
}

// ---------------------------------------------------------------------------
// Parsed Driver State from ESP32 Serial output
// ---------------------------------------------------------------------------

#[derive(Default, Clone)]
struct DriverState {
    lamp_on: Option<bool>,
    brightness_pct: Option<u8>,
    actual_level: Option<u8>,
    min_level: u8,
    max_level: u8,
    configured_ma: Option<u16>,
    min_ma: Option<u16>,
    op_counter: Option<u32>,
    dt6_faults: String,
    status_byte: Option<u8>,
    last_updated: Option<Instant>,
}

impl DriverState {
    fn new() -> Self {
        Self {
            min_level: 189,
            max_level: 254,
            dt6_faults: "Unknown".to_string(),
            ..Default::default()
        }
    }

    fn parse_line(&mut self, raw: &str) {
        let line = raw.trim();
        if line.is_empty() {
            return;
        }

        // Example: "Lamp                 : ON | 100% (DALI level 254, range 189..254)"
        if let Some(rest) = line.strip_prefix("Lamp") {
            if let Some((_, val)) = rest.split_once(':') {
                let val = val.trim();
                if val.starts_with("ON") {
                    self.lamp_on = Some(true);
                } else if val.starts_with("OFF") {
                    self.lamp_on = Some(false);
                }
                if let Some(pct_str) = extract_before(val, '%') {
                    if let Ok(p) = pct_str.trim().parse::<u8>() {
                        self.brightness_pct = Some(p);
                    }
                }
                if let Some(lvl) = extract_u8_after(val, "DALI level ") {
                    self.actual_level = Some(lvl);
                }
                if let Some(range_idx) = val.find("range ") {
                    let r = &val[range_idx + 6..];
                    if let Some((a, b)) = r.split_once("..") {
                        if let Ok(mn) = a.trim().parse::<u8>() {
                            self.min_level = mn;
                        }
                        let b_clean = b.trim_end_matches(')');
                        if let Ok(mx) = b_clean.trim().parse::<u8>() {
                            self.max_level = mx;
                        }
                    }
                }
                self.last_updated = Some(Instant::now());
            }
        }

        // Example: "Configured current   : 490 mA nominal (min 70 mA)"
        if let Some(rest) = line.strip_prefix("Configured current") {
            if let Some((_, val)) = rest.split_once(':') {
                if let Some(ma_str) = extract_before(val, " mA") {
                    if let Ok(ma) = ma_str.trim().parse::<u16>() {
                        self.configured_ma = Some(ma);
                    }
                }
                if let Some(min_ma) = extract_u16_after(val, "min ") {
                    self.min_ma = Some(min_ma);
                }
                self.last_updated = Some(Instant::now());
            }
        }

        // Example: "Operating counter    : 3875"
        if let Some(rest) = line.strip_prefix("Operating counter") {
            if let Some((_, val)) = rest.split_once(':') {
                if let Ok(c) = val.trim().parse::<u32>() {
                    self.op_counter = Some(c);
                    self.last_updated = Some(Instant::now());
                }
            }
        }

        // Example: "DT6 LED faults       : OK (none, 0x00)"
        if line.starts_with("DT6 LED faults") {
            if let Some((_, val)) = line.split_once(':') {
                self.dt6_faults = val.trim().to_string();
                self.last_updated = Some(Instant::now());
            }
        }

        // Example: "Status: 68 (0x44)"
        if let Some(rest) = line.strip_prefix("Status:") {
            if let Some(num) = rest.trim().split_whitespace().next() {
                if let Ok(st) = num.parse::<u8>() {
                    self.status_byte = Some(st);
                    self.lamp_on = Some((st & 0x04) != 0);
                    self.last_updated = Some(Instant::now());
                }
            }
        }

        // Example: "Actual level: 221 (0xDD)"
        if let Some(rest) = line.strip_prefix("Actual level:") {
            if let Some(num) = rest.trim().split_whitespace().next() {
                if let Ok(lvl) = num.parse::<u8>() {
                    self.actual_level = Some(lvl);
                    self.lamp_on = Some(lvl > 0);
                    self.brightness_pct = Some(level_to_pct(lvl, self.min_level, self.max_level));
                    self.last_updated = Some(Instant::now());
                }
            }
        }

        // Example: "-> 50% (DALI level 221, range 189..254) to broadcast (all)"
        if line.starts_with("-> ") && line.contains("DALI level ") {
            if let Some(lvl) = extract_u8_after(line, "DALI level ") {
                self.actual_level = Some(lvl);
                self.lamp_on = Some(lvl > 0);
                self.brightness_pct = Some(level_to_pct(lvl, self.min_level, self.max_level));
                self.last_updated = Some(Instant::now());
            }
        }
    }
}

fn level_to_pct(level: u8, min_l: u8, max_l: u8) -> u8 {
    if level == 0 {
        return 0;
    }
    if level >= max_l {
        return 100;
    }
    if level <= min_l {
        return 1;
    }
    let span = (max_l - min_l) as u32;
    let pos = (level - min_l) as u32;
    (1 + (pos * 99 + span / 2) / span) as u8
}

fn extract_before<'a>(s: &'a str, pat: impl Into<Pattern<'a>>) -> Option<&'a str> {
    match pat.into() {
        Pattern::Char(c) => {
            let idx = s.find(c)?;
            let prefix = &s[..idx];
            Some(prefix.split_whitespace().last().unwrap_or(prefix))
        }
        Pattern::Str(p) => {
            let idx = s.find(p)?;
            let prefix = &s[..idx];
            Some(prefix.split_whitespace().last().unwrap_or(prefix))
        }
    }
}

enum Pattern<'a> {
    Char(char),
    Str(&'a str),
}
impl From<char> for Pattern<'_> {
    fn from(c: char) -> Self {
        Pattern::Char(c)
    }
}
impl<'a> From<&'a str> for Pattern<'a> {
    fn from(s: &'a str) -> Self {
        Pattern::Str(s)
    }
}

fn extract_u8_after(s: &str, marker: &str) -> Option<u8> {
    let idx = s.find(marker)?;
    let rest = &s[idx + marker.len()..];
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse::<u8>().ok()
}

fn extract_u16_after(s: &str, marker: &str) -> Option<u16> {
    let idx = s.find(marker)?;
    let rest = &s[idx + marker.len()..];
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse::<u16>().ok()
}

// ---------------------------------------------------------------------------
// Background Serial Worker Thread
// ---------------------------------------------------------------------------

fn spawn_serial_worker(rx_cmd: Receiver<UiCmd>, tx_evt: Sender<SerialEvent>) {
    thread::spawn(move || {
        let mut port_writer: Option<Box<dyn serialport::SerialPort>> = None;
        let mut reader_stop: Option<Sender<()>> = None;

        while let Ok(cmd) = rx_cmd.recv() {
            match cmd {
                UiCmd::Connect(port_name) => {
                    // Close any existing connection first
                    if let Some(stop) = reader_stop.take() {
                        let _ = stop.send(());
                    }
                    port_writer = None;

                    match serialport::new(&port_name, 115_200)
                        .timeout(Duration::from_millis(100))
                        .open()
                    {
                        Ok(mut port) => {
                            let _ = port.write_data_terminal_ready(false);
                            let _ = port.write_request_to_send(false);
                            match port.try_clone() {
                                Ok(read_port) => {
                                    let (stop_tx, stop_rx) = mpsc::channel::<()>();
                                    reader_stop = Some(stop_tx);
                                    port_writer = Some(port);
                                    let _ = tx_evt.send(SerialEvent::Connected(port_name.clone()));

                                    let tx_read = tx_evt.clone();
                                    thread::spawn(move || {
                                        let mut reader = BufReader::new(read_port);
                                        let mut line = String::new();
                                        loop {
                                            if stop_rx.try_recv().is_ok() {
                                                break;
                                            }
                                            line.clear();
                                            match reader.read_line(&mut line) {
                                                Ok(0) => break,
                                                Ok(_) => {
                                                    let clean = line
                                                        .trim_end_matches(&['\r', '\n'][..])
                                                        .to_string();
                                                    if !clean.is_empty() {
                                                        let _ = tx_read.send(SerialEvent::Line(clean));
                                                    }
                                                }
                                                Err(ref e)
                                                    if e.kind() == std::io::ErrorKind::TimedOut => {}
                                                Err(e) => {
                                                    let _ = tx_read.send(SerialEvent::Disconnected(
                                                        format!("Port read error: {e}"),
                                                    ));
                                                    break;
                                                }
                                            }
                                        }
                                    });
                                }
                                Err(e) => {
                                    let _ = tx_evt.send(SerialEvent::Error(format!(
                                        "Failed to clone serial handle: {e}"
                                    )));
                                }
                            }
                        }
                        Err(e) => {
                            let _ = tx_evt.send(SerialEvent::Error(format!(
                                "Could not open {port_name}: {e}"
                            )));
                        }
                    }
                }
                UiCmd::Disconnect => {
                    if let Some(stop) = reader_stop.take() {
                        let _ = stop.send(());
                    }
                    port_writer = None;
                    let _ = tx_evt.send(SerialEvent::Disconnected("Disconnected".to_string()));
                }
                UiCmd::SendLine(text) => {
                    if let Some(ref mut port) = port_writer {
                        let payload = format!("{text}\n");
                        if let Err(e) = port.write_all(payload.as_bytes()) {
                            let _ = tx_evt.send(SerialEvent::Error(format!("Write failed: {e}")));
                        } else {
                            let _ = port.flush();
                        }
                    } else {
                        let _ = tx_evt.send(SerialEvent::Error("Not connected to ESP32".to_string()));
                    }
                }
            }
        }
    });
}

// ---------------------------------------------------------------------------
// Target Addressing Mode
// ---------------------------------------------------------------------------

#[derive(PartialEq, Clone, Copy)]
enum TargetMode {
    Broadcast,
    ShortAddr,
    Group,
}

// ---------------------------------------------------------------------------
// Main egui Application
// ---------------------------------------------------------------------------

struct DaliApp {
    tx_cmd: Sender<UiCmd>,
    rx_evt: Receiver<SerialEvent>,

    ports: Vec<String>,
    selected_port: String,
    connected_port: Option<String>,
    last_error: Option<String>,

    target_mode: TargetMode,
    short_addr: u8,
    group_addr: u8,

    slider_pct: u8,
    slider_raw_level: u8,
    fade_time: u8,
    min_level_input: u8,
    max_level_input: u8,
    assign_addr: u8,
    demo_active: bool,

    auto_poll: bool,
    poll_interval_secs: u64,
    last_poll: Instant,

    state: DriverState,
    console_log: Vec<String>,
    raw_input: String,
    logo_texture: Option<egui::TextureHandle>,
}

impl DaliApp {
    fn new(cc: &eframe::CreationContext<'_>) -> Self {
        let (tx_cmd, rx_cmd) = mpsc::channel();
        let (tx_evt, rx_evt) = mpsc::channel();
        spawn_serial_worker(rx_cmd, tx_evt);

        let logo_texture = eframe::icon_data::from_png_bytes(LOGO_PNG).ok().map(|icon| {
            let color_image = egui::ColorImage::from_rgba_unmultiplied(
                [icon.width as usize, icon.height as usize],
                &icon.rgba,
            );
            cc.egui_ctx.load_texture(
                "dali_app_logo",
                color_image,
                egui::TextureOptions::LINEAR,
            )
        });

        let ports = list_ports();
        let selected_port = ports
            .iter()
            .find(|p| p.eq_ignore_ascii_case("COM10"))
            .or_else(|| ports.first())
            .cloned()
            .unwrap_or_else(|| "COM10".to_string());

        Self {
            tx_cmd,
            rx_evt,
            ports,
            selected_port,
            connected_port: None,
            last_error: None,
            target_mode: TargetMode::Broadcast,
            short_addr: 0,
            group_addr: 0,
            slider_pct: 100,
            slider_raw_level: 254,
            fade_time: 2,
            min_level_input: 189,
            max_level_input: 254,
            assign_addr: 0,
            demo_active: false,
            auto_poll: true,
            poll_interval_secs: 3,
            last_poll: Instant::now(),
            state: DriverState::new(),
            console_log: vec![
                "OSRAM OPTOTRONIC DALI Controller ready.".to_string(),
                "Select your ESP32 COM port (e.g. COM10) and click Connect.".to_string(),
            ],
            raw_input: String::new(),
            logo_texture,
        }
    }

    fn target_suffix(&self) -> String {
        match self.target_mode {
            TargetMode::Broadcast => String::new(),
            TargetMode::ShortAddr => format!(" {}", self.short_addr),
            TargetMode::Group => format!(" g{}", self.group_addr),
        }
    }

    fn send_cmd(&mut self, cmd: String) {
        self.push_log(format!("> {cmd}"));
        let _ = self.tx_cmd.send(UiCmd::SendLine(cmd));
    }

    fn push_log(&mut self, line: String) {
        self.console_log.push(line);
        if self.console_log.len() > 400 {
            let drain = self.console_log.len() - 400;
            self.console_log.drain(0..drain);
        }
    }

    fn poll_events(&mut self) {
        while let Ok(evt) = self.rx_evt.try_recv() {
            match evt {
                SerialEvent::Connected(p) => {
                    self.connected_port = Some(p.clone());
                    self.last_error = None;
                    self.push_log(format!("[CONNECTED] {p} @ 115200 baud"));
                    self.last_poll = Instant::now();
                    // Ask ESP32 for initial status
                    let _ = self.tx_cmd.send(UiCmd::SendLine(format!(
                        "status{}",
                        self.target_suffix()
                    )));
                }
                SerialEvent::Disconnected(reason) => {
                    self.connected_port = None;
                    self.demo_active = false;
                    self.push_log(format!("[DISCONNECTED] {reason}"));
                }
                SerialEvent::Line(line) => {
                    self.state.parse_line(&line);
                    if let Some(pct) = self.state.brightness_pct {
                        self.slider_pct = pct;
                    }
                    if let Some(lvl) = self.state.actual_level {
                        self.slider_raw_level = lvl;
                    }
                    self.min_level_input = self.state.min_level;
                    self.max_level_input = self.state.max_level;
                    self.push_log(line);
                }
                SerialEvent::Error(err) => {
                    self.last_error = Some(err.clone());
                    self.push_log(format!("[ERROR] {err}"));
                }
            }
        }
    }
}

fn list_ports() -> Vec<String> {
    serialport::available_ports()
        .map(|list| list.into_iter().map(|p| p.port_name).collect())
        .unwrap_or_default()
}

// ---------------------------------------------------------------------------
// UI Rendering
// ---------------------------------------------------------------------------

impl eframe::App for DaliApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.poll_events();

        // Auto-poll driver status periodically when connected & not in demo mode
        if self.connected_port.is_some()
            && self.auto_poll
            && !self.demo_active
            && self.last_poll.elapsed() >= Duration::from_secs(self.poll_interval_secs)
        {
            self.last_poll = Instant::now();
            let _ = self.tx_cmd.send(UiCmd::SendLine(format!(
                "status{}",
                self.target_suffix()
            )));
        }

        // Keep repainting smoothly so live serial events appear immediately
        ctx.request_repaint_after(Duration::from_millis(100));

        // Top Connection Bar
        egui::TopBottomPanel::top("top_bar").show(ctx, |ui| {
            ui.add_space(4.0);
            ui.horizontal_wrapped(|ui| {
                if let Some(ref tex) = self.logo_texture {
                    ui.add(
                        egui::Image::new(tex)
                            .fit_to_exact_size(egui::vec2(28.0, 28.0))
                            .rounding(6.0),
                    );
                }
                ui.heading(
                    egui::RichText::new("OSRAM OPTOTRONIC DALI Controller")
                        .color(egui::Color32::from_rgb(255, 200, 87))
                        .strong(),
                );
                ui.separator();

                let is_connected = self.connected_port.is_some();
                let (dot_color, status_text) = if let Some(ref p) = self.connected_port {
                    (egui::Color32::from_rgb(60, 220, 120), format!("Connected ({p})"))
                } else {
                    (egui::Color32::from_rgb(160, 160, 170), "Disconnected".to_string())
                };
                ui.colored_label(dot_color, format!("● {status_text}"));

                ui.separator();
                ui.label("Port:");
                egui::ComboBox::from_id_salt("port_select")
                    .selected_text(&self.selected_port)
                    .width(90.0)
                    .show_ui(ui, |ui| {
                        for p in &self.ports {
                            ui.selectable_value(&mut self.selected_port, p.clone(), p);
                        }
                    });

                if ui.button("↻").on_hover_text("Refresh COM ports").clicked() {
                    self.ports = list_ports();
                    if !self.ports.contains(&self.selected_port) {
                        if let Some(first) = self.ports.first() {
                            self.selected_port = first.clone();
                        }
                    }
                }

                if !is_connected {
                    if ui
                        .button(egui::RichText::new("Connect").strong())
                        .clicked()
                    {
                        self.last_error = None;
                        let _ = self
                            .tx_cmd
                            .send(UiCmd::Connect(self.selected_port.clone()));
                    }
                } else if ui.button("Disconnect").clicked() {
                    let _ = self.tx_cmd.send(UiCmd::Disconnect);
                }

                ui.separator();
                ui.checkbox(&mut self.auto_poll, "Auto-poll");
                if self.auto_poll {
                    ui.add(
                        egui::DragValue::new(&mut self.poll_interval_secs)
                            .range(1..=30)
                            .suffix("s"),
                    );
                }
            });

            if let Some(ref err) = self.last_error {
                ui.colored_label(egui::Color32::from_rgb(255, 100, 100), format!("⚠ {err}"));
            }
            ui.add_space(4.0);
        });

        // Bottom Serial Console
        egui::TopBottomPanel::bottom("console_panel")
            .resizable(true)
            .min_height(140.0)
            .default_height(190.0)
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    ui.strong("Serial Console");
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.small_button("Clear").clicked() {
                            self.console_log.clear();
                        }
                    });
                });
                ui.separator();

                let avail_h = (ui.available_height() - 30.0).max(60.0);
                egui::ScrollArea::vertical()
                    .max_height(avail_h)
                    .stick_to_bottom(true)
                    .show(ui, |ui| {
                        for line in &self.console_log {
                            let color = if line.starts_with('>') {
                                egui::Color32::from_rgb(130, 200, 255)
                            } else if line.starts_with("[ERROR]") {
                                egui::Color32::from_rgb(255, 110, 110)
                            } else if line.starts_with("[CONNECTED]") {
                                egui::Color32::from_rgb(80, 220, 130)
                            } else {
                                egui::Color32::from_rgb(210, 215, 225)
                            };
                            ui.label(egui::RichText::new(line).monospace().size(12.0).color(color));
                        }
                    });

                ui.horizontal(|ui| {
                    let resp = ui.add_sized(
                        [ui.available_width() - 65.0, 22.0],
                        egui::TextEdit::singleline(&mut self.raw_input)
                            .hint_text("Type any command (e.g. info, scan, raw FF 91) and press Enter..."),
                    );
                    let send_now = ui.button("Send").clicked()
                        || (resp.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter)));
                    if send_now && !self.raw_input.trim().is_empty() {
                        let c = self.raw_input.trim().to_string();
                        self.raw_input.clear();
                        self.send_cmd(c);
                    }
                });
            });

        // Main Split Panel: Left = Lighting Control, Right = Live Feedback & Diagnostics
        egui::CentralPanel::default().show(ctx, |ui| {
            let connected = self.connected_port.is_some();

            ui.columns(2, |cols| {
                // ================= LEFT COLUMN: LIGHT CONTROL =================
                cols[0].group(|ui| {
                    ui.set_min_height(ui.available_height() - 8.0);
                    ui.heading("Light Control");
                    ui.separator();

                    // Target selector
                    ui.horizontal(|ui| {
                        ui.label("Target:");
                        ui.radio_value(&mut self.target_mode, TargetMode::Broadcast, "Broadcast");
                        ui.radio_value(&mut self.target_mode, TargetMode::ShortAddr, "Short");
                        if self.target_mode == TargetMode::ShortAddr {
                            ui.add(egui::DragValue::new(&mut self.short_addr).range(0..=63));
                        }
                        ui.radio_value(&mut self.target_mode, TargetMode::Group, "Group");
                        if self.target_mode == TargetMode::Group {
                            ui.add(
                                egui::DragValue::new(&mut self.group_addr)
                                    .range(0..=15)
                                    .prefix("g"),
                            );
                        }
                    });

                    ui.add_space(10.0);

                    // Visual Lamp Glow Indicator
                    let is_on = self.state.lamp_on.unwrap_or(false);
                    let pct = self.state.brightness_pct.unwrap_or(if is_on { 100 } else { 0 });
                    let glow_intensity = if is_on {
                        0.25 + 0.75 * (pct as f32 / 100.0)
                    } else {
                        0.0
                    };
                    let lamp_color = if is_on {
                        egui::Color32::from_rgb(
                            (255.0 * glow_intensity) as u8,
                            (210.0 * glow_intensity) as u8,
                            (90.0 * glow_intensity) as u8,
                        )
                    } else {
                        egui::Color32::from_rgb(55, 60, 70)
                    };

                    ui.horizontal(|ui| {
                        let (rect, _) =
                            ui.allocate_exact_size(egui::vec2(56.0, 56.0), egui::Sense::hover());
                        ui.painter()
                            .circle_filled(rect.center(), 24.0, lamp_color);
                        ui.painter().circle_stroke(
                            rect.center(),
                            24.0,
                            egui::Stroke::new(2.0_f32, egui::Color32::from_rgb(120, 125, 135)),
                        );

                        ui.vertical(|ui| {
                            ui.label(
                                egui::RichText::new(if is_on {
                                    format!("LAMP ON — {pct}%")
                                } else {
                                    "LAMP OFF".to_string()
                                })
                                .size(20.0)
                                .strong()
                                .color(if is_on {
                                    egui::Color32::from_rgb(255, 215, 100)
                                } else {
                                    egui::Color32::from_rgb(160, 165, 175)
                                }),
                            );
                            let lvl_txt = self
                                .state
                                .actual_level
                                .map(|l| format!("DALI level {l} (range {}..{})", self.state.min_level, self.state.max_level))
                                .unwrap_or_else(|| "DALI level: —".to_string());
                            ui.label(lvl_txt);
                        });
                    });

                    ui.add_space(12.0);

                    // Primary Action Buttons
                    ui.add_enabled_ui(connected, |ui| {
                        ui.horizontal(|ui| {
                            let btn_size = egui::vec2(82.0, 36.0);
                            if ui
                                .add_sized(
                                    btn_size,
                                    egui::Button::new(egui::RichText::new("ON (100%)").strong())
                                        .fill(egui::Color32::from_rgb(45, 135, 75)),
                                )
                                .clicked()
                            {
                                let cmd = format!("on{}", self.target_suffix());
                                self.send_cmd(cmd);
                                self.send_cmd(format!("query{}", self.target_suffix()));
                            }
                            if ui
                                .add_sized(
                                    btn_size,
                                    egui::Button::new(egui::RichText::new("OFF").strong())
                                        .fill(egui::Color32::from_rgb(155, 50, 50)),
                                )
                                .clicked()
                            {
                                let cmd = format!("off{}", self.target_suffix());
                                self.send_cmd(cmd);
                                self.send_cmd(format!("query{}", self.target_suffix()));
                            }
                            if ui
                                .add_sized(btn_size, egui::Button::new("MIN (1%)"))
                                .clicked()
                            {
                                let cmd = format!("min{}", self.target_suffix());
                                self.send_cmd(cmd);
                                self.send_cmd(format!("query{}", self.target_suffix()));
                            }
                            let demo_lbl = if self.demo_active { "Stop Demo" } else { "Demo Fade" };
                            if ui
                                .add_sized(egui::vec2(92.0, 36.0), egui::Button::new(demo_lbl))
                                .clicked()
                            {
                                self.demo_active = !self.demo_active;
                                self.send_cmd("demo".to_string());
                            }
                        });

                        ui.add_space(12.0);

                        // Brightness Percentage Slider
                        ui.label(egui::RichText::new("Brightness (%)").strong());
                        let pct_resp = ui.add(
                            egui::Slider::new(&mut self.slider_pct, 0..=100)
                                .suffix("%")
                                .show_value(true),
                        );
                        if pct_resp.drag_stopped() || (pct_resp.changed() && !pct_resp.dragged()) {
                            let cmd = format!("pct {}{}", self.slider_pct, self.target_suffix());
                            self.send_cmd(cmd);
                        }

                        ui.horizontal(|ui| {
                            for preset in [0u8, 10, 25, 50, 75, 100] {
                                if ui.small_button(format!("{preset}%")).clicked() {
                                    self.slider_pct = preset;
                                    let cmd = format!("pct {preset}{}", self.target_suffix());
                                    self.send_cmd(cmd);
                                }
                            }
                        });

                        ui.add_space(8.0);

                        // Raw DALI Level Slider
                        ui.label("Raw DALI Arc Level (0 = OFF, 189..254 active):");
                        let raw_resp = ui.add(egui::Slider::new(&mut self.slider_raw_level, 0..=254));
                        if raw_resp.drag_stopped() || (raw_resp.changed() && !raw_resp.dragged()) {
                            let cmd =
                                format!("level {}{}", self.slider_raw_level, self.target_suffix());
                            self.send_cmd(cmd);
                            self.send_cmd(format!("query{}", self.target_suffix()));
                        }

                        ui.add_space(10.0);
                        ui.separator();
                        ui.label(egui::RichText::new("Driver Configuration").strong());

                        ui.horizontal(|ui| {
                            ui.label("Fade Time (0..15):");
                            ui.add(egui::DragValue::new(&mut self.fade_time).range(0..=15));
                            if ui.button("Set Fade").clicked() {
                                let cmd =
                                    format!("fade {}{}", self.fade_time, self.target_suffix());
                                self.send_cmd(cmd);
                            }
                        });

                        ui.horizontal(|ui| {
                            ui.label("Min:");
                            ui.add(egui::DragValue::new(&mut self.min_level_input).range(1..=254));
                            if ui.button("Set Min").clicked() {
                                let cmd = format!(
                                    "setmin {}{}",
                                    self.min_level_input,
                                    self.target_suffix()
                                );
                                self.send_cmd(cmd);
                            }
                            ui.label("Max:");
                            ui.add(egui::DragValue::new(&mut self.max_level_input).range(1..=254));
                            if ui.button("Set Max").clicked() {
                                let cmd = format!(
                                    "setmax {}{}",
                                    self.max_level_input,
                                    self.target_suffix()
                                );
                                self.send_cmd(cmd);
                            }
                        });

                        ui.horizontal(|ui| {
                            ui.label("Short Addr:");
                            ui.add(egui::DragValue::new(&mut self.assign_addr).range(0..=63));
                            if ui.button("Assign").clicked() {
                                self.send_cmd(format!("assign {}", self.assign_addr));
                            }
                            if ui.button("Unassign").clicked() {
                                let cmd = format!("unassign{}", self.target_suffix());
                                self.send_cmd(cmd);
                            }
                        });
                    });
                });

                // ================= RIGHT COLUMN: LIVE FEEDBACK =================
                cols[1].group(|ui| {
                    ui.set_min_height(ui.available_height() - 8.0);
                    ui.horizontal(|ui| {
                        ui.heading("Driver Feedback & Diagnostics");
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            ui.add_enabled_ui(connected, |ui| {
                                if ui.button("Scan").clicked() {
                                    self.send_cmd("scan".to_string());
                                }
                                if ui.button("Full Info").clicked() {
                                    let cmd = format!("info{}", self.target_suffix());
                                    self.send_cmd(cmd);
                                }
                                if ui.button("↻ Status").clicked() {
                                    let cmd = format!("status{}", self.target_suffix());
                                    self.send_cmd(cmd);
                                }
                            });
                        });
                    });
                    ui.separator();

                    egui::Grid::new("metrics_grid")
                        .num_columns(2)
                        .spacing([16.0, 6.0])
                        .striped(true)
                        .show(ui, |ui| {
                            ui.label("Driver Model");
                            ui.strong("OSRAM OT 165 4DIMLT2 E (DALI-1, DT6)");
                            ui.end_row();

                            ui.label("Configured Current");
                            let ma_txt = match (self.state.configured_ma, self.state.min_ma) {
                                (Some(n), Some(m)) => format!("{n} mA nominal (min {m} mA)"),
                                (Some(n), None) => format!("{n} mA nominal"),
                                _ => "—".to_string(),
                            };
                            ui.strong(ma_txt);
                            ui.end_row();

                            ui.label("Dimming Range");
                            ui.strong(format!(
                                "{} .. {} (phys min 169)",
                                self.state.min_level, self.state.max_level
                            ));
                            ui.end_row();

                            ui.label("Bank 7 Counter");
                            ui.strong(
                                self.state
                                    .op_counter
                                    .map(|c| c.to_string())
                                    .unwrap_or_else(|| "—".to_string()),
                            );
                            ui.end_row();

                            ui.label("DT6 LED Faults");
                            let fault_ok = self.state.dt6_faults.starts_with("OK");
                            let fault_color = if fault_ok {
                                egui::Color32::from_rgb(80, 220, 130)
                            } else if self.state.dt6_faults == "Unknown" {
                                egui::Color32::from_rgb(170, 175, 185)
                            } else {
                                egui::Color32::from_rgb(255, 100, 100)
                            };
                            ui.colored_label(fault_color, &self.state.dt6_faults);
                            ui.end_row();

                            ui.label("Status Byte");
                            ui.strong(
                                self.state
                                    .status_byte
                                    .map(|b| format!("{b} (0x{b:02X})"))
                                    .unwrap_or_else(|| "—".to_string()),
                            );
                            ui.end_row();

                            ui.label("Last Updated");
                            let age = self
                                .state
                                .last_updated
                                .map(|t| format!("{}s ago", t.elapsed().as_secs()))
                                .unwrap_or_else(|| "Never".to_string());
                            ui.label(age);
                            ui.end_row();
                        });

                    ui.add_space(10.0);
                    ui.label(egui::RichText::new("DALI Status Flags").strong());
                    ui.add_space(4.0);

                    let st = self.state.status_byte.unwrap_or(0);
                    let has_st = self.state.status_byte.is_some();
                    let flags: [(&str, u8, bool); 8] = [
                        ("Control Gear Failure", 0x01, true),
                        ("Lamp Failure", 0x02, true),
                        ("Lamp ON", 0x04, false),
                        ("Limit Error", 0x08, true),
                        ("Fade Running", 0x10, false),
                        ("Reset State", 0x20, false),
                        ("Short Addr Missing", 0x40, false),
                        ("Power Cycle Seen", 0x80, false),
                    ];

                    egui::Grid::new("flags_grid")
                        .num_columns(2)
                        .spacing([12.0, 5.0])
                        .show(ui, |ui| {
                            for (i, (label, mask, is_error)) in flags.iter().enumerate() {
                                let active = has_st && (st & mask) != 0;
                                let color = if !has_st {
                                    egui::Color32::from_rgb(120, 125, 135)
                                } else if active {
                                    if *is_error {
                                        egui::Color32::from_rgb(255, 95, 95)
                                    } else {
                                        egui::Color32::from_rgb(90, 210, 140)
                                    }
                                } else {
                                    egui::Color32::from_rgb(130, 135, 145)
                                };
                                let badge = if !has_st {
                                    "○"
                                } else if active {
                                    "●"
                                } else {
                                    "○"
                                };
                                ui.colored_label(color, format!("{badge} {label}"));
                                if i % 2 == 1 {
                                    ui.end_row();
                                }
                            }
                        });

                    ui.add_space(10.0);
                    ui.label(
                        egui::RichText::new(
                            "Note: This DALI-1 driver does not support DALI-2 live V/A/W metering (Banks 202–208). Configured current is read from OSRAM Bank 4.",
                        )
                        .small()
                        .italics()
                        .color(egui::Color32::from_rgb(150, 155, 165)),
                    );
                });
            });
        });
    }
}

fn main() -> eframe::Result<()> {
    let mut viewport = egui::ViewportBuilder::default()
        .with_inner_size([920.0, 680.0])
        .with_min_inner_size([760.0, 540.0])
        .with_title("OSRAM OPTOTRONIC DALI Controller");

    if let Ok(icon) = eframe::icon_data::from_png_bytes(LOGO_PNG) {
        viewport = viewport.with_icon(std::sync::Arc::new(icon));
    }

    let options = eframe::NativeOptions {
        viewport,
        ..Default::default()
    };

    eframe::run_native(
        "OSRAM OPTOTRONIC DALI Controller",
        options,
        Box::new(|cc| {
            cc.egui_ctx.set_visuals(egui::Visuals::dark());
            Ok(Box::new(DaliApp::new(cc)))
        }),
    )
}
