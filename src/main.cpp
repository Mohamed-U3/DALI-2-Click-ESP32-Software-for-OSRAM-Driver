/*
 * DALI test
 * ESP32 -> MikroE DALI 2 Click -> DALI LED driver
 *
 * Wiring (see README.md):
 *   ESP32 GPIO17 (UART2 TX) -> DALI 2 Click TX pin (mikroBUS TX)
 *   ESP32 GPIO16 (UART2 RX) <- DALI 2 Click RX pin (mikroBUS RX)
 *   ESP32 3V3 / GND         -> Click 3V3 / GND
 *   Click DALI terminals    -> DALI bus (DA+/DA-) + DALI bus power supply (~16 V)
 *
 * Open the serial monitor at 115200 baud and type "help".
 */

#include <Arduino.h>
#include "Dali.h"

#ifndef DALI_TX_PIN
#define DALI_TX_PIN 17
#endif
#ifndef DALI_RX_PIN
#define DALI_RX_PIN 16
#endif
#ifndef DALI_TX_INVERTED
#define DALI_TX_INVERTED 0
#endif
#ifndef PWM_PIN
#define PWM_PIN 5
#endif
#ifndef PWM_FREQ_HZ
#define PWM_FREQ_HZ 1200
#endif
#ifndef PWM_CHANNEL
#define PWM_CHANNEL 0
#endif
#ifndef PWM_RES_BITS
#define PWM_RES_BITS 8
#endif

Dali dali(DALI_TX_PIN, DALI_RX_PIN, DALI_TX_INVERTED);

static bool demoRunning = false;
static bool watchRunning = false;
static uint32_t watchIntervalMs = 2000;
static uint8_t watchTarget = Dali::BROADCAST;
static uint8_t cachedMinLevel = 189;  // updated from driver at boot / info
static uint8_t cachedMaxLevel = 254;
static int cachedNominalMa = -1;      // read from OSRAM Bank 4 (0x0C)

// ---------------------------------------------------------------------------

static void printHelp() {
    Serial.println();
    Serial.println(F("=== OSRAM OPTOTRONIC DALI Controller - commands ==="));
    Serial.println(F("  [addr] = 0..63 (short), g0..g15 (group), unaddr/u, or omit for broadcast"));
    Serial.println(F("  --- Basic Control ---"));
    Serial.println(F("  on [addr]                full brightness (RECALL MAX LEVEL)"));
    Serial.println(F("  off [addr]               turn OFF"));
    Serial.println(F("  min [addr]               minimum brightness (RECALL MIN LEVEL)"));
    Serial.println(F("  pct <0-100> [addr]       set brightness 0% (off) .. 100% (min..max range)"));
    Serial.println(F("  level <0-254> [addr]     raw DALI Direct Arc Power Control"));
    Serial.println(F("  up [addr] / down [addr]  step brightness up / down"));
    Serial.println(F("  scene <0-15> [addr]      GO TO SCENE"));
    Serial.println(F("  demo                     start/stop smooth fade loop (min..max)"));
    Serial.println(F("  --- Driver Configuration ---"));
    Serial.println(F("  fade <0-15> [addr]       set fade time (0=instant, 1=0.7s, 4=2s, 6=4s..15=90s)"));
    Serial.println(F("  setmin <1-254> [addr]    set driver MIN level (OSRAM phys min = 169)"));
    Serial.println(F("  setmax <1-254> [addr]    set driver MAX level"));
    Serial.println(F("  assign <0-63>            program short address onto single connected driver"));
    Serial.println(F("  unassign [addr]          erase short address (back to unaddressed)"));
    Serial.println(F("  --- Diagnostics & Scanning ---"));
    Serial.println(F("  status [addr]            print full current driver state & faults"));
    Serial.println(F("  watch [sec] [addr]       live-print driver state every N sec (default 2s)"));
    Serial.println(F("  info [addr]              dump all DALI queries for target"));
    Serial.println(F("  query [addr]             QUERY ACTUAL LEVEL"));
    Serial.println(F("  type [addr]              QUERY DEVICE TYPE"));
    Serial.println(F("  scan / scanall / search  scan addresses, polarity modes, or random addr"));
    Serial.println(F("  mode [txInv] [rxInv]     show or set TX/RX polarity (0 or 1)"));
    Serial.println(F("  loopback / bus           check DALI bus physical layer"));
    Serial.println(F("  raw <hex> <hex>          send raw 16-bit forward frame"));
    Serial.println(F("  raw24 <hex> <hex> <hex>  send raw 24-bit DALI-2 frame"));
    Serial.println(F("  help"));
    Serial.println();
}

static void printAnswer(const char* what, int r) {
    Serial.print(what);
    if (r == Dali::NO_ANSWER) {
        Serial.println(F(": no answer"));
    } else if (r == Dali::FRAME_ERROR) {
        Serial.println(F(": frame error (collision / several drivers answered?)"));
    } else {
        Serial.printf(": %d (0x%02X)\n", r, r);
    }
}

static const char* deviceTypeName(int dt) {
    switch (dt) {
        case 0: return "Fluorescent lamp";
        case 1: return "Self-contained emergency";
        case 2: return "Discharge (HID) lamp";
        case 3: return "Low voltage halogen";
        case 4: return "Incandescent dimmer";
        case 5: return "DC voltage converter (0-10V)";
        case 6: return "LED module / LED driver";
        case 7: return "Switching function";
        case 8: return "Colour control (DT8)";
        case 9: return "Sequencer";
        case 10: return "Optical control";
        case 255: return "Multiple device types (query next)";
        default: return "Other / vendor-specific";
    }
}

static int levelToPct(int level, int minL, int maxL) {
    if (level <= 0) return 0;
    if (level >= maxL) return 100;
    if (level <= minL) return 1;
    return (int)(1 + ((long)(level - minL) * 99 + (maxL - minL) / 2) / (maxL - minL));
}

static void printDt6Faults(int f) {
    if (f < 0) {
        Serial.println(F("  DT6 LED faults       : not supported"));
        return;
    }
    if (f == 0) {
        Serial.println(F("  DT6 LED faults       : OK (none, 0x00)"));
        return;
    }
    Serial.printf("  DT6 LED faults (0x%02X):", f);
    if (f & 0x01) Serial.print(F(" SHORT_CIRCUIT"));
    if (f & 0x02) Serial.print(F(" OPEN_CIRCUIT"));
    if (f & 0x04) Serial.print(F(" LOAD_DECREASE"));
    if (f & 0x08) Serial.print(F(" LOAD_INCREASE"));
    if (f & 0x10) Serial.print(F(" CURRENT_PROTECTOR"));
    if (f & 0x20) Serial.print(F(" THERMAL_SHUTDOWN"));
    if (f & 0x40) Serial.print(F(" THERMAL_OVERLOAD"));
    if (f & 0x80) Serial.print(F(" REF_MEAS_FAILED"));
    Serial.println();
}

static void printStatus(int r) {
    printAnswer("Status", r);
    if (r < 0) return;
    Serial.printf("  control gear failure : %s\n", (r & 0x01) ? "YES" : "no");
    Serial.printf("  lamp failure         : %s\n", (r & 0x02) ? "YES" : "no");
    Serial.printf("  lamp on              : %s\n", (r & 0x04) ? "yes" : "no");
    Serial.printf("  limit error          : %s\n", (r & 0x08) ? "YES" : "no");
    Serial.printf("  fade running         : %s\n", (r & 0x10) ? "yes" : "no");
    Serial.printf("  reset state          : %s\n", (r & 0x20) ? "yes" : "no");
    Serial.printf("  short address missing: %s\n", (r & 0x40) ? "YES" : "no");
    Serial.printf("  power cycle seen     : %s\n", (r & 0x80) ? "yes" : "no");
}

// Parses a strict base-10 integer within [minVal, maxVal].
static bool parseIntStrict(const String& s, long& out, long minVal, long maxVal) {
    String t = s;
    t.trim();
    if (t.length() == 0) return false;
    char* end = nullptr;
    long v = strtol(t.c_str(), &end, 10);
    if (end == t.c_str() || *end != '\0') return false;
    if (v < minVal || v > maxVal) return false;
    out = v;
    return true;
}

// Parses a strict hex byte (00..FF, optional 0x prefix).
static bool parseHexByteStrict(const String& s, uint8_t& out) {
    String t = s;
    t.trim();
    if (t.length() == 0) return false;
    char* end = nullptr;
    unsigned long v = strtoul(t.c_str(), &end, 16);
    if (end == t.c_str() || *end != '\0' || v > 0xFF) return false;
    out = (uint8_t)v;
    return true;
}

// Splits the first whitespace-separated token from `in` into `tok` and puts the trimmed remainder in `rest`.
static void splitFirstToken(const String& in, String& tok, String& rest) {
    String s = in;
    s.trim();
    int idx = -1;
    for (int i = 0; i < (int)s.length(); ++i) {
        if (s[i] == ' ' || s[i] == '\t') { idx = i; break; }
    }
    if (idx < 0) {
        tok = s;
        rest = "";
    } else {
        tok = s.substring(0, idx);
        rest = s.substring(idx + 1);
        rest.trim();
    }
}

// Parses an optional address argument:
//   empty / "all" / "bc" -> BROADCAST
//   "unaddr" / "u"       -> BROADCAST_UNADDRESSED
//   "g0".."g15"          -> GROUP_BASE + 0..15
//   "0".."63"            -> short address 0..63
static bool parseAddr(const String& s, uint8_t& addr) {
    String t = s;
    t.trim();
    t.toLowerCase();
    if (t.length() == 0 || t == "all" || t == "bc" || t == "broadcast") {
        addr = Dali::BROADCAST;
        return true;
    }
    if (t == "unaddr" || t == "u" || t == "unaddressed") {
        addr = Dali::BROADCAST_UNADDRESSED;
        return true;
    }
    if (t[0] == 'g' && t.length() >= 2) {
        long g = 0;
        if (!parseIntStrict(t.substring(1), g, 0, 15)) {
            Serial.println(F("Group must be g0..g15"));
            return false;
        }
        addr = (uint8_t)(Dali::GROUP_BASE + g);
        return true;
    }
    long v = 0;
    if (!parseIntStrict(t, v, 0, 63)) {
        Serial.println(F("Address must be 0..63, g0..g15, unaddr, or all"));
        return false;
    }
    addr = (uint8_t)v;
    return true;
}

static void printTarget(uint8_t addr) {
    if (addr == Dali::BROADCAST) {
        Serial.print(F("broadcast (all)"));
    } else if (addr == Dali::BROADCAST_UNADDRESSED) {
        Serial.print(F("broadcast (unaddressed)"));
    } else if ((addr & 0xF0) == Dali::GROUP_BASE) {
        Serial.printf("group %u", addr & 0x0F);
    } else {
        Serial.printf("short address %u", addr);
    }
}

static void printDriverState(uint8_t target) {
    int st  = dali.query(target, DaliCmd::QUERY_STATUS);
    int lvl = dali.query(target, DaliCmd::QUERY_ACTUAL_LEVEL);
    int minL = dali.query(target, DaliCmd::QUERY_MIN_LEVEL);
    int maxL = dali.query(target, DaliCmd::QUERY_MAX_LEVEL);
    int dt6f = dali.queryDeviceTypeExt(target, 6, DaliCmd::DT6_QUERY_FAILURE_STATUS);

    if (minL >= 1 && minL <= 254) cachedMinLevel = (uint8_t)minL;
    else minL = cachedMinLevel;
    if (maxL >= minL && maxL <= 254) cachedMaxLevel = (uint8_t)maxL;
    else maxL = cachedMaxLevel;

    // Read OSRAM Bank 4 (configured nominal/min current) & Bank 7 (operating counter)
    uint8_t b4[12] = {};
    int nomMa = -1, minMa = -1;
    if (dali.readMemoryBank(target, 4, 0, b4, sizeof(b4)) == sizeof(b4) && b4[3] == 0x0C) {
        nomMa = ((int)b4[7] << 8) | b4[8];
        minMa = ((int)b4[10] << 8) | b4[11];
        cachedNominalMa = nomMa;
    }
    uint8_t b7[9] = {};
    int32_t opCounter = -1;
    if (dali.readMemoryBank(target, 7, 0, b7, sizeof(b7)) == sizeof(b7) && b7[3] == 0x03) {
        opCounter = ((int32_t)b7[6] << 16) | ((int32_t)b7[7] << 8) | b7[8];
    }

    Serial.println();
    Serial.print(F("=== Driver Current State (")); printTarget(target); Serial.println(F(") ==="));
    if (st < 0 && lvl < 0) {
        Serial.println(F("  Driver: NO ANSWER (check bus power / wiring)"));
        return;
    }
    bool lampOn = (st >= 0) ? ((st & 0x04) != 0) : (lvl > 0);
    int pct = (lvl >= 0) ? levelToPct(lvl, minL, maxL) : -1;
    Serial.printf("  Lamp                 : %s", lampOn ? "ON" : "OFF");
    if (lvl >= 0) {
        Serial.printf(" | %d%% (DALI level %d, range %d..%d)\n", pct, lvl, minL, maxL);
    } else {
        Serial.println(F(" | level: no answer"));
    }
    if (nomMa >= 0) {
        Serial.printf("  Configured current   : %d mA nominal (min %d mA)\n", nomMa, minMa);
    }
    if (opCounter >= 0) {
        Serial.printf("  Operating counter    : %ld\n", (long)opCounter);
    }
    printDt6Faults(dt6f);
    printStatus(st);
}

static void printWatchLine() {
    int st   = dali.query(watchTarget, DaliCmd::QUERY_STATUS);
    int lvl  = dali.query(watchTarget, DaliCmd::QUERY_ACTUAL_LEVEL);
    int dt6f = dali.queryDeviceTypeExt(watchTarget, 6, DaliCmd::DT6_QUERY_FAILURE_STATUS);

    uint32_t sec = millis() / 1000;
    if (st < 0 && lvl < 0) {
        Serial.printf("[%4lus] NO ANSWER (bus=%s)\n", (unsigned long)sec,
                      dali.busIsHigh() ? "HIGH" : "LOW");
        return;
    }
    bool lampOn = (st >= 0) ? ((st & 0x04) != 0) : (lvl > 0);
    int pct = (lvl >= 0) ? levelToPct(lvl, cachedMinLevel, cachedMaxLevel) : -1;
    Serial.printf("[%4lus] %-3s | %3d%% (lvl %3d/%u) | status=0x%02X | dt6_fault=0x%02X",
                  (unsigned long)sec,
                  lampOn ? "ON" : "OFF",
                  pct,
                  lvl >= 0 ? lvl : 0,
                  cachedMaxLevel,
                  st >= 0 ? st : 0,
                  dt6f >= 0 ? dt6f : 0);
    if (cachedNominalMa >= 0) {
        Serial.printf(" | cfg=%dmA", cachedNominalMa);
    }
    if (st >= 0) {
        if (st & 0x01) Serial.print(F(" [GEAR_FAIL]"));
        if (st & 0x02) Serial.print(F(" [LAMP_FAIL]"));
        if (st & 0x10) Serial.print(F(" [FADING]"));
    }
    Serial.println();
}

static void runWatch() {
    static uint32_t lastPrint = 0;
    if (millis() - lastPrint < watchIntervalMs) return;
    lastPrint = millis();
    printWatchLine();
}

static void printLoopback() {
    auto lb = dali.testBusLoopback();
    Serial.printf("Loopback (TX inv=%d, RX inv=%d): RX raw idle=%d, active=%d -> %s\n",
                  dali.txInverted() ? 1 : 0, dali.rxInverted() ? 1 : 0,
                  lb.rawIdle, lb.rawActive,
                  lb.changed ? "OK (TX reaches RX)" : "FAIL (TX did NOT change RX!)");
    if (!lb.changed) {
        Serial.println(F("  Check: 1) DALI bus ~16V PSU powered? 2) DA+/DA- wired? 3) TX/RX pins?"));
    }
}

static void printInfo(uint8_t target) {
    Serial.print(F("=== Info for ")); printTarget(target); Serial.println(F(" ==="));
    printAnswer("  Control gear present ", dali.query(target, DaliCmd::QUERY_CONTROL_GEAR));
    printStatus(dali.query(target, DaliCmd::QUERY_STATUS));
    printAnswer("  Actual level         ", dali.query(target, DaliCmd::QUERY_ACTUAL_LEVEL));
    printAnswer("  Min level            ", dali.query(target, DaliCmd::QUERY_MIN_LEVEL));
    printAnswer("  Max level            ", dali.query(target, DaliCmd::QUERY_MAX_LEVEL));
    printAnswer("  Physical min         ", dali.query(target, DaliCmd::QUERY_PHYSICAL_MINIMUM));
    int dt = dali.query(target, DaliCmd::QUERY_DEVICE_TYPE);
    printAnswer("  Device type          ", dt);
    if (dt >= 0) Serial.printf("    (%s)\n", deviceTypeName(dt));
    printAnswer("  Version number       ", dali.query(target, DaliCmd::QUERY_VERSION_NUMBER));
    printAnswer("  Operating mode       ", dali.query(target, DaliCmd::QUERY_OPERATING_MODE));
    printAnswer("  Light source type    ", dali.query(target, DaliCmd::QUERY_LIGHT_SOURCE_TYPE));
    printAnswer("  Missing short addr   ", dali.query(target, DaliCmd::QUERY_MISSING_SHORT_ADDRESS));
    printAnswer("  Groups 0..7  mask    ", dali.query(target, DaliCmd::QUERY_GROUPS_0_7));
    printAnswer("  Groups 8..15 mask    ", dali.query(target, DaliCmd::QUERY_GROUPS_8_15));
    int rh = dali.query(target, DaliCmd::QUERY_RANDOM_ADDR_H);
    int rm = dali.query(target, DaliCmd::QUERY_RANDOM_ADDR_M);
    int rl = dali.query(target, DaliCmd::QUERY_RANDOM_ADDR_L);
    if (rh >= 0 && rm >= 0 && rl >= 0) {
        Serial.printf("  Random address       : 0x%02X%02X%02X\n", rh, rm, rl);
    }
}

// 24-bit Random Address Binary Search (IEC 62386-102).
// Works even for brand-new / unaddressed drivers with no short address!
static int runRandomSearch(bool unaddressedOnly, bool randomize) {
    Serial.printf("Running 24-bit random address search (%s) ...\n",
                  unaddressedOnly ? "unaddressed only" : "all control gear");

    dali.sendForward(DaliSpecial::TERMINATE, 0x00);
    delay(20);
    dali.sendForwardTwice(DaliSpecial::INITIALISE, unaddressedOnly ? 0xFF : 0x00);
    delay(50);
    if (randomize) {
        dali.sendForwardTwice(DaliSpecial::RANDOMISE, 0x00);
        delay(120);  // DALI spec: wait >= 100 ms after RANDOMISE
    }

    int found = 0;
    for (int dev = 0; dev < 64; ++dev) {
        uint8_t lastH = 0xFF, lastM = 0xFF, lastL = 0xFF;
        dali.sendForward(DaliSpecial::SEARCHADDRH, 0xFF);
        dali.sendForward(DaliSpecial::SEARCHADDRM, 0xFF);
        dali.sendForward(DaliSpecial::SEARCHADDRL, 0xFF);

        // Quick check: does ANY remaining device have randomAddr <= 0xFFFFFF?
        int any = dali.sendForwardAndReceive(DaliSpecial::COMPARE, 0x00);
        if (any == Dali::NO_ANSWER) {
            break;
        }

        uint32_t low = 0x000000;
        uint32_t high = 0xFFFFFF;
        while (low < high) {
            uint32_t mid = low + ((high - low) / 2);
            uint8_t h = (uint8_t)((mid >> 16) & 0xFF);
            uint8_t m = (uint8_t)((mid >> 8) & 0xFF);
            uint8_t l = (uint8_t)(mid & 0xFF);
            if (h != lastH) { dali.sendForward(DaliSpecial::SEARCHADDRH, h); lastH = h; }
            if (m != lastM) { dali.sendForward(DaliSpecial::SEARCHADDRM, m); lastM = m; }
            if (l != lastL) { dali.sendForward(DaliSpecial::SEARCHADDRL, l); lastL = l; }

            int cmp = dali.sendForwardAndReceive(DaliSpecial::COMPARE, 0x00);
            if (cmp != Dali::NO_ANSWER) {
                high = mid;      // YES (0xFF) or collision -> at least one device <= mid
            } else {
                low = mid + 1;
            }
        }

        // Set exact found address
        uint8_t h = (uint8_t)((low >> 16) & 0xFF);
        uint8_t m = (uint8_t)((low >> 8) & 0xFF);
        uint8_t l = (uint8_t)(low & 0xFF);
        if (h != lastH) dali.sendForward(DaliSpecial::SEARCHADDRH, h);
        if (m != lastM) dali.sendForward(DaliSpecial::SEARCHADDRM, m);
        if (l != lastL) dali.sendForward(DaliSpecial::SEARCHADDRL, l);

        int sa = dali.sendForwardAndReceive(DaliSpecial::QUERY_SHORT_ADDR, 0x00);
        Serial.printf("  Found random addr 0x%06lX -> ", (unsigned long)low);
        if (sa == Dali::NO_ANSWER) {
            Serial.println(F("short addr: no answer"));
        } else if (sa == Dali::FRAME_ERROR) {
            Serial.println(F("short addr: frame error"));
        } else if (sa == 0xFF) {
            Serial.println(F("UNADDRESSED (no short address assigned)"));
        } else {
            Serial.printf("short addr %d (raw 0x%02X)\n", (sa >> 1) & 0x3F, sa);
        }

        dali.sendForward(DaliSpecial::WITHDRAW, 0x00);
        ++found;
    }

    dali.sendForward(DaliSpecial::TERMINATE, 0x00);
    Serial.printf("  Random search done: %d device(s) found.\n", found);
    return found;
}

// Runs a full scan across ALL DALI addressing modes & frame types on the current TX/RX polarity.
// Returns total number of responses detected across all modes.
static int runFullScanOnCurrentMode(bool includeRandomSearch) {
    int totalHits = 0;

    Serial.printf("\n--- Full DALI Scan (TX inv=%d, RX inv=%d) ---\n",
                  dali.txInverted() ? 1 : 0, dali.rxInverted() ? 1 : 0);
    printLoopback();

    // 1) 16-bit Control Gear: Broadcast (all) & Broadcast Unaddressed
    Serial.println(F("\n[1/5] 16-bit Control Gear - Broadcast (0xFF) & Unaddressed (0xFD):"));
    const uint8_t bcTargets[2] = { Dali::BROADCAST, Dali::BROADCAST_UNADDRESSED };
    const char* bcNames[2]     = { "Broadcast ALL (0xFF)   ", "Broadcast UNADDR (0xFD)" };
    for (int i = 0; i < 2; ++i) {
        int cg  = dali.query(bcTargets[i], DaliCmd::QUERY_CONTROL_GEAR);
        int st  = dali.query(bcTargets[i], DaliCmd::QUERY_STATUS);
        int lvl = dali.query(bcTargets[i], DaliCmd::QUERY_ACTUAL_LEVEL);
        int ver = dali.query(bcTargets[i], DaliCmd::QUERY_VERSION_NUMBER);
        int dt  = dali.query(bcTargets[i], DaliCmd::QUERY_DEVICE_TYPE);
        int om  = dali.query(bcTargets[i], DaliCmd::QUERY_OPERATING_MODE);
        int msa = dali.query(bcTargets[i], DaliCmd::QUERY_MISSING_SHORT_ADDRESS);

        bool any = (cg != Dali::NO_ANSWER || st != Dali::NO_ANSWER || lvl != Dali::NO_ANSWER ||
                    ver != Dali::NO_ANSWER || dt != Dali::NO_ANSWER || om != Dali::NO_ANSWER ||
                    msa != Dali::NO_ANSWER);
        if (any) {
            ++totalHits;
            Serial.printf("  %s: RESPONDED! cg=%d status=0x%02X level=%d ver=%d dt=%d mode=%d missingSA=%d\n",
                          bcNames[i], cg, st >= 0 ? st : 0, lvl, ver, dt, om, msa);
        } else {
            Serial.printf("  %s: no answer\n", bcNames[i]);
        }
    }

    // 2) 16-bit Control Gear: Short Addresses 0..63
    Serial.println(F("\n[2/5] 16-bit Control Gear - Short Addresses 0..63:"));
    int shortFound = 0;
    for (uint8_t a = 0; a < 64; ++a) {
        int cg  = dali.query(a, DaliCmd::QUERY_CONTROL_GEAR);
        int lvl = (cg == Dali::NO_ANSWER) ? dali.query(a, DaliCmd::QUERY_ACTUAL_LEVEL) : Dali::NO_ANSWER;
        if (cg != Dali::NO_ANSWER || lvl != Dali::NO_ANSWER) {
            if (lvl == Dali::NO_ANSWER) lvl = dali.query(a, DaliCmd::QUERY_ACTUAL_LEVEL);
            int st  = dali.query(a, DaliCmd::QUERY_STATUS);
            int dt  = dali.query(a, DaliCmd::QUERY_DEVICE_TYPE);
            int ver = dali.query(a, DaliCmd::QUERY_VERSION_NUMBER);
            int om  = dali.query(a, DaliCmd::QUERY_OPERATING_MODE);
            Serial.printf("  short %2u -> cg=%d level=%d status=0x%02X dt=%d (%s) ver=%d mode=%d\n",
                          a, cg, lvl, st >= 0 ? st : 0, dt,
                          dt >= 0 ? deviceTypeName(dt) : "?", ver, om);
            ++shortFound;
            ++totalHits;
        }
    }
    if (shortFound == 0) Serial.println(F("  (none)"));

    // 3) 16-bit Control Gear: Group Addresses 0..15
    Serial.println(F("\n[3/5] 16-bit Control Gear - Group Addresses g0..g15:"));
    int groupFound = 0;
    for (uint8_t g = 0; g < 16; ++g) {
        uint8_t target = (uint8_t)(Dali::GROUP_BASE + g);
        int cg = dali.query(target, DaliCmd::QUERY_CONTROL_GEAR);
        if (cg != Dali::NO_ANSWER) {
            int lvl = dali.query(target, DaliCmd::QUERY_ACTUAL_LEVEL);
            Serial.printf("  group g%u -> cg=%d level=%d\n", g, cg, lvl);
            ++groupFound;
            ++totalHits;
        }
    }
    if (groupFound == 0) Serial.println(F("  (none)"));

    // 4) 16-bit Control Gear: 24-bit Random Address Search (finds unaddressed devices!)
    Serial.println(F("\n[4/5] 16-bit Control Gear - 24-bit Random Address Search:"));
    if (includeRandomSearch) {
        int rFound = runRandomSearch(false, false);
        if (rFound == 0) {
            // Try again with RANDOMISE in case the driver's random address was uninitialized (0xFFFFFF)
            rFound = runRandomSearch(false, true);
        }
        totalHits += rFound;
    } else {
        Serial.println(F("  (skipped)"));
    }

    // 5) 24-bit DALI-2 Control Devices (IEC 62386-103: sensors, switches, input devices)
    Serial.println(F("\n[5/5] 24-bit DALI-2 Control Devices (IEC 62386-103):"));
    int dev24Found = 0;
    const uint8_t d24Bc[2] = { 0xFF, 0xFD };
    const char* d24BcName[2] = { "24-bit Broadcast ALL (0xFF)   ", "24-bit Broadcast UNADDR (0xFD)" };
    for (int i = 0; i < 2; ++i) {
        int st  = dali.sendForward24AndReceive(d24Bc[i], Dali2DeviceCmd::INSTANCE_DEVICE, Dali2DeviceCmd::QUERY_DEVICE_STATUS);
        int ver = dali.sendForward24AndReceive(d24Bc[i], Dali2DeviceCmd::INSTANCE_DEVICE, Dali2DeviceCmd::QUERY_VERSION_NUMBER);
        if (st != Dali::NO_ANSWER || ver != Dali::NO_ANSWER) {
            Serial.printf("  %s: RESPONDED! status=%d ver=%d\n", d24BcName[i], st, ver);
            ++dev24Found;
            ++totalHits;
        }
    }
    for (uint8_t a = 0; a < 64; ++a) {
        uint8_t ab = Dali::device24ShortAddrByte(a);
        int st = dali.sendForward24AndReceive(ab, Dali2DeviceCmd::INSTANCE_DEVICE, Dali2DeviceCmd::QUERY_DEVICE_STATUS);
        if (st != Dali::NO_ANSWER) {
            int ver  = dali.sendForward24AndReceive(ab, Dali2DeviceCmd::INSTANCE_DEVICE, Dali2DeviceCmd::QUERY_VERSION_NUMBER);
            int inst = dali.sendForward24AndReceive(ab, Dali2DeviceCmd::INSTANCE_DEVICE, Dali2DeviceCmd::QUERY_NUMBER_OF_INSTANCES);
            Serial.printf("  24-bit short %2u -> status=%d ver=%d instances=%d\n", a, st, ver, inst);
            ++dev24Found;
            ++totalHits;
        }
    }
    for (uint8_t g = 0; g < 32; ++g) {
        uint8_t ab = Dali::device24GroupAddrByte(g);
        int st = dali.sendForward24AndReceive(ab, Dali2DeviceCmd::INSTANCE_DEVICE, Dali2DeviceCmd::QUERY_DEVICE_STATUS);
        if (st != Dali::NO_ANSWER) {
            Serial.printf("  24-bit group %2u -> status=%d\n", g, st);
            ++dev24Found;
            ++totalHits;
        }
    }
    if (dev24Found == 0) Serial.println(F("  (none)"));

    Serial.printf("\nScan summary: %d total response(s) found.\n", totalHits);
    return totalHits;
}

// Sweeps all 4 (txInverted, rxInverted) combinations to find the working hardware mode.
static void runPolaritySweepAndScan() {
    bool origTx = dali.txInverted();
    bool origRx = dali.rxInverted();

    Serial.println(F("\n=== Sweeping ALL 4 TX/RX Polarity Modes ==="));
    int bestTx = -1, bestRx = -1;
    int bestScore = 0;

    for (int txInv = 0; txInv <= 1; ++txInv) {
        for (int rxInv = 0; rxInv <= 1; ++rxInv) {
            dali.setTxInverted(txInv != 0);
            dali.setRxInverted(rxInv != 0);
            delay(30);

            bool busHigh = dali.busIsHigh();
            auto lb = dali.testBusLoopback();
            int cg = Dali::NO_ANSWER, st = Dali::NO_ANSWER, lvl = Dali::NO_ANSWER, d24 = Dali::NO_ANSWER;
            if (busHigh) {
                cg  = dali.query(Dali::BROADCAST, DaliCmd::QUERY_CONTROL_GEAR);
                st  = dali.query(Dali::BROADCAST, DaliCmd::QUERY_STATUS);
                lvl = dali.query(Dali::BROADCAST, DaliCmd::QUERY_ACTUAL_LEVEL);
                d24 = dali.sendForward24AndReceive(0xFF, Dali2DeviceCmd::INSTANCE_DEVICE,
                                                   Dali2DeviceCmd::QUERY_DEVICE_STATUS);
            }

            int validAnswers = (cg >= 0) + (st >= 0) + (lvl >= 0) + (d24 >= 0);
            int frameErrors  = (cg == Dali::FRAME_ERROR) + (st == Dali::FRAME_ERROR) +
                               (lvl == Dali::FRAME_ERROR) + (d24 == Dali::FRAME_ERROR);
            int score = busHigh ? (validAnswers * 10 + frameErrors) : 0;

            Serial.printf("  Mode txInv=%d rxInv=%d | bus=%s | loopback=%s (idle=%d act=%d) | "
                          "cg=%d st=%d lvl=%d d24=%d %s\n",
                          txInv, rxInv,
                          busHigh ? "HIGH" : "LOW ",
                          lb.changed ? "OK  " : "FAIL",
                          lb.rawIdle, lb.rawActive,
                          cg, st, lvl, d24,
                          validAnswers > 0 ? "<-- VALID RESPONSE!" :
                          (score > 0 ? "<-- collision/frame error" : ""));

            if (score > bestScore) {
                bestScore = score;
                bestTx = txInv;
                bestRx = rxInv;
            }
        }
    }

    if (bestTx >= 0) {
        Serial.printf("\nWorking mode detected: txInv=%d, rxInv=%d! Switching to it and running full scan...\n",
                      bestTx, bestRx);
        dali.setTxInverted(bestTx != 0);
        dali.setRxInverted(bestRx != 0);
        runFullScanOnCurrentMode(true);
    } else {
        Serial.println(F("\nNo device responded in ANY of the 4 TX/RX polarity modes."));
        Serial.println(F("Hardware checklist:"));
        Serial.println(F("  1. Measure DALI bus voltage across DA+/DA-: must be ~14-18 V DC at idle."));
        Serial.println(F("  2. Check loopback above: if all modes show loopback=FAIL, TX is not reaching RX."));
        Serial.println(F("  3. Verify ESP32 TX=GPIO17 -> Click TX, ESP32 RX=GPIO16 <- Click RX, 3V3 & GND."));
        Serial.println(F("  4. Verify the LED driver is mains-powered and its DALI terminals are connected."));
        dali.setTxInverted(origTx);
        dali.setRxInverted(origRx);
    }
}

static void handleLine(String line) {
    line.trim();
    if (line.length() == 0) return;

    String cmd, rest;
    splitFirstToken(line, cmd, rest);
    cmd.toLowerCase();

    uint8_t addr;

    if (cmd == "help" || cmd == "?") {
        printHelp();
    } else if (cmd == "on") {
        if (!parseAddr(rest, addr)) return;
        dali.command(addr, DaliCmd::RECALL_MAX_LEVEL);
        Serial.print(F("-> RECALL MAX to ")); printTarget(addr); Serial.println();
    } else if (cmd == "off") {
        if (!parseAddr(rest, addr)) return;
        dali.command(addr, DaliCmd::OFF);
        Serial.print(F("-> OFF to ")); printTarget(addr); Serial.println();
    } else if (cmd == "min") {
        if (!parseAddr(rest, addr)) return;
        dali.command(addr, DaliCmd::RECALL_MIN_LEVEL);
        Serial.print(F("-> RECALL MIN to ")); printTarget(addr); Serial.println();
    } else if (cmd == "up" || cmd == "down") {
        if (!parseAddr(rest, addr)) return;
        dali.command(addr, cmd == "up" ? DaliCmd::UP : DaliCmd::DOWN);
        Serial.printf("-> %s to ", cmd == "up" ? "UP" : "DOWN"); printTarget(addr); Serial.println();
    } else if (cmd == "pct") {
        String valStr, addrStr;
        splitFirstToken(rest, valStr, addrStr);
        long pct = 0;
        if (!parseIntStrict(valStr, pct, 0, 100)) {
            Serial.println(F("Usage: pct <0-100> [addr]"));
            return;
        }
        if (!parseAddr(addrStr, addr)) return;
        if (pct == 0) {
            dali.setLevel(addr, 0);
            Serial.print(F("-> 0% (OFF) to ")); printTarget(addr); Serial.println();
        } else {
            int minL = dali.query(addr, DaliCmd::QUERY_MIN_LEVEL);
            int maxL = dali.query(addr, DaliCmd::QUERY_MAX_LEVEL);
            if (minL < 1 || minL > 254) minL = cachedMinLevel;
            else cachedMinLevel = (uint8_t)minL;
            if (maxL < minL || maxL > 254) maxL = cachedMaxLevel;
            else cachedMaxLevel = (uint8_t)maxL;
            uint8_t lvl = (uint8_t)(minL + ((long)(maxL - minL) * (pct - 1) + 49) / 99);
            dali.setLevel(addr, lvl);
            Serial.printf("-> %ld%% (DALI level %u, range %d..%d) to ", pct, lvl, minL, maxL);
            printTarget(addr); Serial.println();
        }
    } else if (cmd == "fade") {
        String valStr, addrStr;
        splitFirstToken(rest, valStr, addrStr);
        long ft = 0;
        if (!parseIntStrict(valStr, ft, 0, 15)) {
            Serial.println(F("Usage: fade <0-15> [addr]  (0=instant, 1=0.7s, 4=2s, 6=4s, 15=90.5s)"));
            return;
        }
        if (!parseAddr(addrStr, addr)) return;
        dali.setDtr0((uint8_t)ft);
        dali.commandTwice(addr, DaliCmd::STORE_DTR_AS_FADE_TIME);
        Serial.printf("-> FADE TIME %ld stored to ", ft); printTarget(addr); Serial.println();
    } else if (cmd == "setmin" || cmd == "setmax") {
        String valStr, addrStr;
        splitFirstToken(rest, valStr, addrStr);
        long v = 0;
        if (!parseIntStrict(valStr, v, 1, 254)) {
            Serial.println(F("Value must be 1..254"));
            return;
        }
        if (!parseAddr(addrStr, addr)) return;
        dali.setDtr0((uint8_t)v);
        if (cmd == "setmin") {
            dali.commandTwice(addr, DaliCmd::STORE_DTR_AS_MIN_LEVEL);
            int actualMin = dali.query(addr, DaliCmd::QUERY_MIN_LEVEL);
            if (actualMin >= 1 && actualMin <= 254) cachedMinLevel = (uint8_t)actualMin;
            Serial.printf("-> MIN LEVEL set to %ld (driver reports %d) on ", v, actualMin);
        } else {
            dali.commandTwice(addr, DaliCmd::STORE_DTR_AS_MAX_LEVEL);
            int actualMax = dali.query(addr, DaliCmd::QUERY_MAX_LEVEL);
            if (actualMax >= 1 && actualMax <= 254) cachedMaxLevel = (uint8_t)actualMax;
            Serial.printf("-> MAX LEVEL set to %ld (driver reports %d) on ", v, actualMax);
        }
        printTarget(addr); Serial.println();
    } else if (cmd == "assign") {
        long sa = 0;
        if (!parseIntStrict(rest, sa, 0, 63)) {
            Serial.println(F("Usage: assign <0-63>  (programs short address onto single driver on bus)"));
            return;
        }
        uint8_t encoded = (uint8_t)((sa << 1) | 0x01);
        dali.setDtr0(encoded);
        dali.commandTwice(Dali::BROADCAST, DaliCmd::STORE_DTR_AS_SHORT_ADDR);
        delay(50);
        int verify = dali.query((uint8_t)sa, DaliCmd::QUERY_CONTROL_GEAR);
        Serial.printf("-> Assigned short address %ld: verify = %s\n",
                      sa, (verify == 0xFF) ? "OK (driver answered!)" : "NO ANSWER");
    } else if (cmd == "unassign") {
        if (!parseAddr(rest, addr)) return;
        dali.setDtr0(0xFF);
        dali.commandTwice(addr, DaliCmd::STORE_DTR_AS_SHORT_ADDR);
        Serial.print(F("-> Short address erased on ")); printTarget(addr); Serial.println();
    } else if (cmd == "level" || cmd == "scene") {
        String valStr, addrStr;
        splitFirstToken(rest, valStr, addrStr);
        if (valStr.length() == 0) { Serial.println(F("Missing value")); return; }
        long v = 0;
        if (cmd == "level") {
            if (!parseIntStrict(valStr, v, 0, 254)) { Serial.println(F("Level must be 0..254")); return; }
            if (!parseAddr(addrStr, addr)) return;
            dali.setLevel(addr, (uint8_t)v);
            Serial.printf("-> LEVEL %ld to ", v);
        } else {
            if (!parseIntStrict(valStr, v, 0, 15)) { Serial.println(F("Scene must be 0..15")); return; }
            if (!parseAddr(addrStr, addr)) return;
            dali.command(addr, DaliCmd::GO_TO_SCENE_0 + (uint8_t)v);
            Serial.printf("-> GO TO SCENE %ld to ", v);
        }
        printTarget(addr); Serial.println();
    } else if (cmd == "query") {
        if (!parseAddr(rest, addr)) return;
        printAnswer("Actual level", dali.query(addr, DaliCmd::QUERY_ACTUAL_LEVEL));
    } else if (cmd == "status") {
        if (!parseAddr(rest, addr)) return;
        printDriverState(addr);
    } else if (cmd == "watch" || cmd == "monitor") {
        if (watchRunning && rest.length() == 0) {
            watchRunning = false;
            Serial.println(F("Live status watch stopped."));
            return;
        }
        String secStr, addrStr;
        splitFirstToken(rest, secStr, addrStr);
        long sec = 2;
        if (secStr.length() > 0) {
            if (!parseIntStrict(secStr, sec, 1, 3600)) {
                Serial.println(F("Usage: watch [seconds 1..3600] [addr]"));
                return;
            }
        }
        if (!parseAddr(addrStr, addr)) return;
        watchIntervalMs = (uint32_t)sec * 1000UL;
        watchTarget = addr;
        watchRunning = true;
        Serial.printf("Live status watch started (every %lds, type 'watch' or Ctrl+C to stop):\n", sec);
        printWatchLine();
    } else if (cmd == "type") {
        if (!parseAddr(rest, addr)) return;
        int r = dali.query(addr, DaliCmd::QUERY_DEVICE_TYPE);
        printAnswer("Device type", r);
        if (r >= 0) Serial.printf("  (%s)\n", deviceTypeName(r));
    } else if (cmd == "info") {
        if (!parseAddr(rest, addr)) return;
        printInfo(addr);
    } else if (cmd == "scan") {
        int hits = runFullScanOnCurrentMode(true);
        if (hits == 0) {
            Serial.println(F("\nNo response on current polarity - checking all 4 TX/RX polarity modes..."));
            runPolaritySweepAndScan();
        }
    } else if (cmd == "scanall") {
        runPolaritySweepAndScan();
    } else if (cmd == "search") {
        String arg = rest;
        arg.trim();
        arg.toLowerCase();
        bool unaddrOnly = (arg == "unaddr" || arg == "u");
        int found = runRandomSearch(unaddrOnly, false);
        if (found == 0) {
            Serial.println(F("Retrying with RANDOMISE..."));
            runRandomSearch(unaddrOnly, true);
        }
    } else if (cmd == "mode") {
        if (rest.length() == 0) {
            Serial.printf("Current mode: txInv=%d, rxInv=%d, bus=%s (RX raw=%d)\n",
                          dali.txInverted() ? 1 : 0, dali.rxInverted() ? 1 : 0,
                          dali.busIsHigh() ? "HIGH" : "LOW", digitalRead(DALI_RX_PIN));
            return;
        }
        String txStr, rxStr;
        splitFirstToken(rest, txStr, rxStr);
        long txV = 0, rxV = 0;
        if (!parseIntStrict(txStr, txV, 0, 1)) {
            Serial.println(F("Usage: mode <txInv 0|1> [rxInv 0|1]"));
            return;
        }
        dali.setTxInverted(txV != 0);
        if (rxStr.length() > 0) {
            if (!parseIntStrict(rxStr, rxV, 0, 1)) {
                Serial.println(F("Usage: mode <txInv 0|1> [rxInv 0|1]"));
                return;
            }
            dali.setRxInverted(rxV != 0);
        } else {
            dali.autoDetectRxPolarity();
        }
        Serial.printf("Updated mode: txInv=%d, rxInv=%d, bus=%s\n",
                      dali.txInverted() ? 1 : 0, dali.rxInverted() ? 1 : 0,
                      dali.busIsHigh() ? "HIGH" : "LOW");
    } else if (cmd == "loopback") {
        printLoopback();
    } else if (cmd == "raw") {
        String aStr, dStr;
        splitFirstToken(rest, aStr, dStr);
        uint8_t a = 0, d = 0;
        if (!parseHexByteStrict(aStr, a) || !parseHexByteStrict(dStr, d)) {
            Serial.println(F("Usage: raw <addrByte hex> <dataByte hex>  (e.g. raw FF 91)"));
            return;
        }
        Serial.printf("-> RAW16 0x%02X 0x%02X\n", a, d);
        printAnswer("Answer", dali.sendForwardAndReceive(a, d));
    } else if (cmd == "raw24") {
        String aStr, rem, iStr, oStr;
        splitFirstToken(rest, aStr, rem);
        splitFirstToken(rem, iStr, oStr);
        uint8_t a = 0, inst = 0, op = 0;
        if (!parseHexByteStrict(aStr, a) || !parseHexByteStrict(iStr, inst) || !parseHexByteStrict(oStr, op)) {
            Serial.println(F("Usage: raw24 <addrHex> <instHex> <opHex>  (e.g. raw24 FF FE 30)"));
            return;
        }
        Serial.printf("-> RAW24 0x%02X 0x%02X 0x%02X\n", a, inst, op);
        printAnswer("Answer", dali.sendForward24AndReceive(a, inst, op));
    } else if (cmd == "demo") {
        demoRunning = !demoRunning;
        Serial.println(demoRunning ? F("Demo started (type 'demo' to stop)") : F("Demo stopped"));
    } else if (cmd == "bus") {
        Serial.printf("DALI bus is %s (RX pin raw = %d, TX inv = %d, RX inv = %d)\n",
                      dali.busIsHigh() ? "HIGH (idle, powered)" : "LOW (no power or shorted!)",
                      digitalRead(DALI_RX_PIN),
                      dali.txInverted() ? 1 : 0,
                      dali.rxInverted() ? 1 : 0);
    } else {
        Serial.print(F("Unknown command: "));
        Serial.println(cmd);
        Serial.println(F("Type 'help' for the list."));
    }
}

static void runDemo() {
    static uint32_t lastStep = 0;
    static int level = -1;
    static int dir = 1;
    if (millis() - lastStep < 60) return;
    lastStep = millis();

    int minL = cachedMinLevel;
    int maxL = cachedMaxLevel;
    if (level < minL || level > maxL) level = minL;

    level += dir * 2;
    if (level >= maxL) { level = maxL; dir = -1; }
    if (level <= minL) { level = minL; dir = 1; }
    dali.setLevel(Dali::BROADCAST, (uint8_t)level);
}

// ---------------------------------------------------------------------------

void setup() {
    // Continuous hardware PWM on D5 (GPIO5) at 1200 Hz, 50% duty cycle.
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcAttach(PWM_PIN, PWM_FREQ_HZ, PWM_RES_BITS);
    ledcWrite(PWM_PIN, 1 << (PWM_RES_BITS - 1));
#else
    ledcSetup(PWM_CHANNEL, PWM_FREQ_HZ, PWM_RES_BITS);
    ledcAttachPin(PWM_PIN, PWM_CHANNEL);
    ledcWrite(PWM_CHANNEL, 1 << (PWM_RES_BITS - 1));
#endif

    Serial.begin(115200);
    delay(500);
    Serial.println();
    Serial.println(F("DALI test - ESP32 + DALI 2 Click"));
    Serial.printf("TX pin GPIO%d, RX pin GPIO%d, TX inverted: %s\n",
                  DALI_TX_PIN, DALI_RX_PIN, DALI_TX_INVERTED ? "yes" : "no");
    Serial.printf("PWM pin GPIO%d (D5): %d Hz, 50%% duty (continuous)\n",
                  PWM_PIN, PWM_FREQ_HZ);

    bool ok = dali.begin();
    Serial.printf("RX polarity detected: %s\n", dali.rxInverted() ? "inverted" : "normal");
    if (!ok) {
        Serial.println(F("WARNING: RX line is not stable - is the DALI bus powered (~16 V)?"));
    }
    printLoopback();

    // Send a first message: switch every driver on the bus to max, then print full state.
    Serial.println(F("Sending broadcast RECALL MAX LEVEL ..."));
    dali.command(Dali::BROADCAST, DaliCmd::RECALL_MAX_LEVEL);
    delay(500);
    printDriverState(Dali::BROADCAST);

    printHelp();
    Serial.print(F("> "));
}

void loop() {
    static String line;
    static bool lastWasCR = false;

    while (Serial.available()) {
        char c = (char)Serial.read();

        if (c == '\n' && lastWasCR) {
            // Second byte of a CRLF sequence; already handled on CR.
            lastWasCR = false;
            continue;
        }

        if (c == '\r' || c == '\n') {
            lastWasCR = (c == '\r');
            Serial.print(F("\r\n"));
            handleLine(line);
            line = "";
            Serial.print(F("> "));
        } else if (c == '\b' || c == 0x7F) {
            lastWasCR = false;
            if (line.length() > 0) {
                line.remove(line.length() - 1);
                Serial.print(F("\b \b"));
            }
        } else if (c == 0x03) {  // Ctrl+C
            lastWasCR = false;
            line = "";
            if (demoRunning || watchRunning) {
                demoRunning = false;
                watchRunning = false;
                Serial.print(F("^C\r\nStopped\r\n> "));
            } else {
                Serial.print(F("^C\r\n> "));
            }
        } else if (c >= 0x20 && c <= 0x7E) {
            lastWasCR = false;
            if (line.length() < 64) {
                line += c;
                Serial.write(c);
            }
        } else {
            lastWasCR = false;
        }
    }

    if (demoRunning) runDemo();
    if (watchRunning) runWatch();
}
