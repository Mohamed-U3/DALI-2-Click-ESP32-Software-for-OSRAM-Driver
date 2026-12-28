# DALI test – ESP32 + MikroE DALI 2 Click

PlatformIO project that sends DALI / DALI-2 commands from an ESP32 to a DALI LED
driver through a MikroE **DALI 2 Click**, using the ESP32's UART2 RX/TX pins.

## How it works

DALI is not a normal UART protocol. It is Manchester encoded at 1200 bit/s, and
the bus idles at about 16 V. The DALI 2 Click only isolates the bus and shifts
the levels, so the ESP32 builds the DALI frames itself. The code drives the TX
pin and reads the RX pin as plain GPIOs, with timing from the 1 µs `esp_timer`.
You can see this in `lib/Dali/Dali.cpp`.

## Wiring

| ESP32                | DALI 2 Click (mikroBUS) |
|----------------------|-------------------------|
| GPIO17 (UART2 TX)    | TX                      |
| GPIO16 (UART2 RX)    | RX                      |
| 3V3                  | 3V3                     |
| GND                  | GND                     |

| DALI 2 Click terminal | Connect to                                    |
|-----------------------|-----------------------------------------------|
| DALI bus (2 wires)    | DA / DA terminals of the LED driver           |
| (same bus)            | **DALI bus power supply** (~16 V, ≤ 250 mA)   |

> The DALI bus needs its own bus power supply. The Click does not power the
> bus. Without it the bus stays at 0 V and nothing works.

You can change the pins in `platformio.ini` (`DALI_TX_PIN`, `DALI_RX_PIN`).
GPIO16 and GPIO17 are used for PSRAM on WROVER modules, so pick other pins there.

## Polarity

* **TX**: `DALI_TX_INVERTED=0` (the default) means an ESP32 LOW pulls the bus
  LOW. That matches the DALI PHY circuit: TX LOW turns on the OK2 LED, which
  switches on T1 and shorts the bus. The LTspice simulation in
  `../DALI PHY simulation` confirms this. If your interface is wired the other
  way round and the bus is stuck LOW (`bus` shows LOW, or the lamp goes to its
  failure level), set it to `1`.
* **RX**: at startup the code detects the polarity automatically from the idle
  bus, so the bus must be powered when the ESP32 boots.

## Build and upload

```powershell
pio run -t upload
```

```powershell
pio device monitor
```

At startup the ESP32 sends a broadcast **RECALL MAX LEVEL**, so every driver
should go to full brightness. It then queries the actual level.

## Serial commands (115200 baud)

| Command                | Action                                       |
|------------------------|----------------------------------------------|
| `on [addr]`            | RECALL MAX LEVEL                             |
| `off [addr]`           | OFF                                          |
| `level <0-254> [addr]` | Direct Arc Power Control (set brightness)    |
| `min [addr]`           | RECALL MIN LEVEL                             |
| `up` / `down [addr]`   | Dim up / down                                |
| `scene <0-15> [addr]`  | Go to scene                                  |
| `query [addr]`         | Query actual level                           |
| `status [addr]`        | Query status (decoded)                       |
| `type [addr]`          | Query device type (6 = LED driver)           |
| `scan`                 | Find drivers on short addresses 0..63        |
| `raw <hex> <hex>`      | Send a raw frame, e.g. `raw FE 80` = 50 %    |
| `demo`                 | Start or stop a broadcast fade loop          |
| `bus`                  | Show the bus level seen on RX                |

If you leave out `[addr]`, the command is a broadcast to all drivers. A new
driver usually has no short address yet, so broadcast always works.
