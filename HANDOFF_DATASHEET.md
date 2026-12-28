# OSRAM OPTOTRONIC DALI Controller — Datasheet & Project Handoff

This document summarizes everything discovered, verified, and built for controlling the **OSRAM OPTOTRONIC OT 165/170-240/1A0 4DIMLT2 E** LED driver from an **ESP32 + MikroE DALI 2 Click**.

---

## 1. Driver Datasheet Summary (Measured & Verified)

| Parameter | Value | Source |
|---|---|---|
| **Model** | OSRAM OPTOTRONIC `OT 165/170-240/1A0 4DIMLT2 E` (`AA67486`) | Label |
| **GTIN (EAN)** | `4052899925212` | Live DALI Bank 0 |
| **Firmware Version** | `2.14` | Live DALI Bank 0 |
| **Serial Number** | `0x3228E0A0480A0139` (`3614385679972827449`) | Live DALI Bank 0 |
| **Mains Input** | `220–240 V AC` (op. `170–264 V`), `50/60 Hz`, $\lambda \ge 0.95$ | Label |
| **Output Power** | `150 W` (`350–680 mA`) / `165 W` (`680–1050 mA`) | Label |
| **Output Voltage** | `90–285 V DC` (max `300 V DC`, constant current) | Label |
| **Output Current Range** | `70–1050 mA` (programmable via LEDset / DALI) | Label |
| **Configured Current (this unit)** | **`490 mA` nominal** (`70 mA` min) | Live DALI Bank 4 (`0x0C`) |
| **DALI Standard** | **DALI-1** (`Version = 1`), **Device Type 6** (LED module/driver) | Live DALI Query |
| **Dimming Curve** | Logarithmic (`DT6 Dimming Curve = 0`) | Live DT6 Query (`0xEE`) |
| **Active Dimming Range** | **`189 .. 254`** (`0` = OFF), **Physical Min = `169`** | Live DALI Query |
| **Default Address State** | **Unaddressed** (`Short Address Missing = YES`, `Random Addr = 0xFFFFFF`) | Live DALI Query |
| **Accessible Memory Banks** | `0 .. 14` (OSRAM proprietary banks `2..14`) | Live DALI Bank 0 |
| **DALI-2 Energy / Telemetry Banks (`202–208`)** | **Not supported** (DALI-1 hardware; no live V/A/W metering) | Live DALI Probe |

### Live Telemetry Capabilities vs. Limitations
- **What the driver DOES report live over DALI:**
  - Lamp ON/OFF state and exact **Actual Arc Level** (`0` or `189..254`).
  - **DALI Status Byte (`0x90`)**: Control gear failure, lamp failure, lamp on, limit error, fade running, reset state, short address missing, power cycle seen.
  - **DT6 LED Failure Status (`0xF1`)**: Short circuit, open circuit, load decrease, load increase, current protector active, thermal shutdown, thermal overload.
  - **Memory Bank 0**: GTIN, firmware version, serial number.
  - **OSRAM Banks `2–14`**: Configured target current (`490 mA` in Bank 4), Bank 7 internal counter/sensor (`0x0F23`/`0x0F38`), AstroDIM (Bank 10) & MainsDIM (Bank 13) curves.
- **What the driver does NOT report over DALI:**
  - Real-time mains voltage (V), live LED voltage (V), live LED current (mA), or live power/energy (W / Wh).
  - *To add live power metering to the ESP32:* use an isolated AC meter such as a **PZEM-004T v3** on the 220–240 V AC mains input, or a galvanically isolated Hall-effect current sensor rated for **300 V DC** on `LED+`/`LED-`.

---

## 2. Hardware Wiring & Critical Polarity Finding

### ESP32 ↔ MikroE DALI 2 Click ↔ OSRAM Driver

| ESP32 Pin | MikroE DALI 2 Click | Notes |
|---|---|---|
| `GPIO17` (TX2) | `TX` (mikroBUS) | Manchester-encoded DALI TX (software-timed at 1200 bit/s) |
| `GPIO16` (RX2) | `RX` (mikroBUS) | Manchester-decoded DALI RX |
| `3V3` / `GND` | `3V3` / `GND` | Logic supply |
| `GPIO5` (D5) | *(optional)* | Continuous 1200 Hz, 50% duty PWM output |

| OSRAM Driver Terminal | Connection | Notes |
|---|---|---|
| `L` / `N` | `220–240 V AC` mains | Primary power |
| `DA` / `DA` | Click DALI bus terminals + `~16 V DC` DALI bus PSU | Polarity-independent |
| `SD2` | **Leave unconnected** | 230 V StepDIM input — overrides DALI if wired |
| `LED +` / `LED -` | LED load (`90–285 V DC`) | Without a valid load, driver reports `lamp failure = YES` |
| `LEDset` / `NTCset` | Optional resistor inputs | Leave open for programmed current (`490 mA`) |

### Key Hardware Discovery: Polarity (`DALI_TX_INVERTED=1`)
During troubleshooting, the driver did not respond with `DALI_TX_INVERTED=0`. Running `scanall` across all 4 `(txInv, rxInv)` combinations proved that this hardware requires **`txInv=1, rxInv=1`**:
- `platformio.ini` is now pre-configured with `-D DALI_TX_INVERTED=1`.
- At boot, `dali.begin()` automatically detects `rxInv=1` and verifies the physical bus with a TX→RX loopback test (`RX raw idle=0, active=1 -> OK`).

---

## 3. Project Structure

```text
d:\Claude Code\DALI test\
├── platformio.ini          # ESP32 build config (DALI_TX_PIN=17, DALI_RX_PIN=16, DALI_TX_INVERTED=1)
├── lib\Dali\
│   ├── Dali.h              # DALI-1/DALI-2 master API (16-bit & 24-bit frames, DT6, memory banks)
│   └── Dali.cpp            # Manchester encoder/decoder (esp_timer 1 us precision)
├── src\main.cpp            # Interactive Serial CLI, status dashboard, live watch, scanner
├── HANDOFF_DATASHEET.md    # This datasheet & handoff document
└── dali-gui\               # Native Rust desktop GUI (eframe/egui + serialport)
    ├── Cargo.toml
    └── src\main.rs
```

---

## 4. Using the ESP32 Firmware from Serial Monitor

1. **Build & Upload (PlatformIO):**
   ```powershell
   pio run -t upload --upload-port COM10
   ```
2. **Open Serial Monitor:** Port **`COM10`**, Baud **`115200`**, Line Ending **`LF`** (or `CRLF`).
3. **Target Addressing (`[addr]`):**
   - Omit `[addr]` (or use `all` / `bc`) → **Broadcast** (works even when driver is unaddressed).
   - `0..63` → Short address (after running `assign <0-63>`).
   - `g0..g15` → Group address `0..15`.
   - `unaddr` or `u` → DALI-2 broadcast unaddressed (`0xFD`).

### Command Reference

| Command | Description | Example |
|---|---|---|
| `on [addr]` | Full brightness (`RECALL MAX LEVEL` = `254`) | `on` |
| `off [addr]` | Turn OFF (`0`) | `off` |
| `min [addr]` | Minimum active brightness (`189`) | `min` |
| `pct <0-100> [addr]` | Brightness in percent mapped to driver's `min..max` (`189..254`, `0` = OFF) | `pct 50` |
| `level <0-254> [addr]` | Raw DALI Direct Arc Power Control | `level 221` |
| `up [addr]` / `down [addr]` | Step brightness up / down | `up` |
| `scene <0-15> [addr]` | Recall stored DALI scene `0..15` | `scene 0` |
| `demo` | Start / stop smooth fade loop between `min` and `max` | `demo` |
| `fade <0-15> [addr]` | Set hardware fade time (`0`=instant, `1`=0.7s, `4`=2s, `6`=4s, `15`=90.5s) | `fade 4` |
| `setmin <1-254> [addr]` | Set driver minimum level (clamped to physical min `169`) | `setmin 169` |
| `setmax <1-254> [addr]` | Set driver maximum level | `setmax 254` |
| `assign <0-63>` | Program a short address onto a single connected driver & verify | `assign 0` |
| `unassign [addr]` | Erase short address back to unaddressed (`0xFF`) | `unassign` |
| `status [addr]` | Print full current state (Lamp, %, level, mA config, DT6 faults, flags) | `status` |
| `watch [sec] [addr]` | Live-print 1-line status every `sec` seconds (default `2s`; `watch` or `Ctrl+C` stops) | `watch 1` |
| `info [addr]` | Dump all standard DALI queries | `info` |
| `query [addr]` | Read actual arc level (`0..254`) | `query` |
| `type [addr]` | Read device type (`6` = LED) | `type` |
| `scan` | Scan broadcast, unaddressed, short `0..63`, groups `g0..g15`, 24-bit random, & DALI-2 | `scan` |
| `scanall` | Sweep all 4 TX/RX polarity modes + full scan | `scanall` |
| `search [all\|unaddr]` | 24-bit random address binary search | `search` |
| `mode [txInv] [rxInv]` | View or change TX/RX polarity at runtime (`0` or `1`) | `mode 1 1` |
| `loopback` / `bus` | Test physical TX→RX loopback and idle bus level | `loopback` |
| `raw <hex> <hex>` | Send raw 16-bit DALI forward frame | `raw FF 91` |
| `raw24 <hex> <hex> <hex>` | Send raw 24-bit DALI-2 forward frame | `raw24 FF FE 30` |

---

## 5. Using the Rust Desktop GUI (`dali-gui`)

Make sure any Serial Monitor on `COM10` is closed before connecting from the GUI.

```powershell
cd "d:\Claude Code\DALI test\dali-gui"
cargo run --release
```

- **Top bar:** Pick your COM port (e.g. `COM10`), click **Connect**, and optionally toggle **Auto-Refresh** (`2s`).
- **Light Control:** Big **ON / OFF / MIN** buttons, live **0–100% Brightness Slider**, **Fade Time** selector, **Demo Fade** toggle, and **Short Address** assignment.
- **Live Feedback Panel:** Displays real-time Lamp state, Brightness %, raw DALI level (`189..254`), Configured Current (`490 mA`), DT6 LED Fault status badges, and all 8 DALI status flags.
- **Serial Console:** Live log of ESP32 traffic plus a command input box for raw/advanced commands (`info`, `scan`, `raw ...`).
