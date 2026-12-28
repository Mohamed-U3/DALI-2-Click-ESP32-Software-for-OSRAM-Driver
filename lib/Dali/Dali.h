#pragma once
/*
 * Minimal DALI / DALI-2 master for ESP32 (Arduino framework).
 *
 * DALI is NOT a normal UART protocol: it is Manchester (bi-phase) encoded
 * at 1200 bit/s on a 2-wire bus. The DALI 2 Click only level-shifts and
 * isolates the bus, so the ESP32 must generate / decode the Manchester bits
 * itself. This driver uses the UART RX/TX pins as plain GPIOs and does the
 * timing in software with the 1 us esp_timer.
 *
 *   Bit time  = 833.33 us, half bit (Te) = 416.67 us
 *   Forward frame (16-bit, Control Gear):   1 start + 16 data + 2 stop bits
 *   Forward frame (24-bit, Control Device): 1 start + 24 data + 2 stop bits
 *   Backward frame (device -> master):      1 start +  8 data + 2 stop bits
 *   Logical 1 = bus LOW -> HIGH in the middle of the bit
 *   Logical 0 = bus HIGH -> LOW in the middle of the bit
 *   Idle bus  = HIGH (~16 V)
 */

#include <Arduino.h>

namespace DaliCmd {
// Standard Control Gear commands (IEC 62386-102), sent with the "command" address byte.
constexpr uint8_t OFF                 = 0x00;
constexpr uint8_t UP                  = 0x01;
constexpr uint8_t DOWN                = 0x02;
constexpr uint8_t STEP_UP             = 0x03;
constexpr uint8_t STEP_DOWN           = 0x04;
constexpr uint8_t RECALL_MAX_LEVEL    = 0x05;
constexpr uint8_t RECALL_MIN_LEVEL    = 0x06;
constexpr uint8_t STEP_DOWN_AND_OFF   = 0x07;
constexpr uint8_t ON_AND_STEP_UP      = 0x08;
constexpr uint8_t GO_TO_SCENE_0       = 0x10;  // + scene number 0..15

// Configuration commands (IEC 62386-102, MUST be sent twice within 100 ms)
constexpr uint8_t STORE_DTR_AS_MAX_LEVEL   = 0x2A;
constexpr uint8_t STORE_DTR_AS_MIN_LEVEL   = 0x2B;
constexpr uint8_t STORE_DTR_AS_FADE_TIME   = 0x2E;
constexpr uint8_t STORE_DTR_AS_SHORT_ADDR  = 0x80;

// Standard Control Gear queries (driver answers with an 8-bit backward frame)
constexpr uint8_t QUERY_STATUS                = 0x90;
constexpr uint8_t QUERY_CONTROL_GEAR          = 0x91;
constexpr uint8_t QUERY_LAMP_FAILURE          = 0x92;
constexpr uint8_t QUERY_LAMP_POWER_ON         = 0x93;
constexpr uint8_t QUERY_LIMIT_ERROR           = 0x94;
constexpr uint8_t QUERY_RESET_STATE           = 0x95;
constexpr uint8_t QUERY_MISSING_SHORT_ADDRESS = 0x96;
constexpr uint8_t QUERY_VERSION_NUMBER        = 0x97;
constexpr uint8_t QUERY_CONTENT_DTR0          = 0x98;
constexpr uint8_t QUERY_DEVICE_TYPE           = 0x99;
constexpr uint8_t QUERY_PHYSICAL_MINIMUM      = 0x9A;
constexpr uint8_t QUERY_POWER_FAILURE         = 0x9B;
constexpr uint8_t QUERY_OPERATING_MODE        = 0x9E;
constexpr uint8_t QUERY_LIGHT_SOURCE_TYPE     = 0x9F;
constexpr uint8_t QUERY_ACTUAL_LEVEL          = 0xA0;
constexpr uint8_t QUERY_MAX_LEVEL             = 0xA1;
constexpr uint8_t QUERY_MIN_LEVEL             = 0xA2;
constexpr uint8_t QUERY_NEXT_DEVICE_TYPE      = 0xA7;
constexpr uint8_t QUERY_GROUPS_0_7            = 0xC0;
constexpr uint8_t QUERY_GROUPS_8_15           = 0xC1;
constexpr uint8_t QUERY_RANDOM_ADDR_H         = 0xC2;
constexpr uint8_t QUERY_RANDOM_ADDR_M         = 0xC3;
constexpr uint8_t QUERY_RANDOM_ADDR_L         = 0xC4;
constexpr uint8_t READ_MEMORY_LOCATION        = 0xC5;

// DT6 (Device Type 6 - LED) extended queries (precede with ENABLE_DEVICE_TYPE 6)
constexpr uint8_t DT6_QUERY_GEAR_TYPE         = 0xED;
constexpr uint8_t DT6_QUERY_DIMMING_CURVE     = 0xEE;
constexpr uint8_t DT6_QUERY_FAILURE_STATUS    = 0xF1;
}  // namespace DaliCmd

namespace DaliSpecial {
// Special / Commissioning commands (IEC 62386-102, 16-bit forward frames)
constexpr uint8_t TERMINATE          = 0xA1;  // data = 0x00
constexpr uint8_t DTR0               = 0xA3;  // data = value
constexpr uint8_t INITIALISE         = 0xA5;  // send twice; data: 0x00=all, 0xFF=unaddressed
constexpr uint8_t RANDOMISE          = 0xA7;  // send twice; data = 0x00
constexpr uint8_t COMPARE            = 0xA9;  // data = 0x00 -> answers 0xFF if randomAddr <= searchAddr
constexpr uint8_t WITHDRAW           = 0xAB;  // data = 0x00
constexpr uint8_t PING               = 0xAD;  // data = 0x00
constexpr uint8_t SEARCHADDRH        = 0xB1;  // data = bits 23..16
constexpr uint8_t SEARCHADDRM        = 0xB3;  // data = bits 15..8
constexpr uint8_t SEARCHADDRL        = 0xB5;  // data = bits 7..0
constexpr uint8_t PROGRAM_SHORT_ADDR = 0xB7;  // data = (shortAddr << 1) | 1, or 0xFF to delete
constexpr uint8_t VERIFY_SHORT_ADDR  = 0xB9;  // data = (shortAddr << 1) | 1
constexpr uint8_t QUERY_SHORT_ADDR   = 0xBB;  // data = 0x00 -> answers (shortAddr << 1) | 1 or 0xFF
constexpr uint8_t ENABLE_DEVICE_TYPE = 0xC1;  // data = device type (e.g. 6 for LED)
constexpr uint8_t DTR1               = 0xC3;  // data = bank number
}  // namespace DaliSpecial

namespace Dali2DeviceCmd {
// DALI-2 Control Device (IEC 62386-103) 24-bit frame constants
constexpr uint8_t INSTANCE_DEVICE             = 0xFE;  // addresses the control device itself
constexpr uint8_t QUERY_DEVICE_STATUS         = 0x30;
constexpr uint8_t QUERY_APP_CTRL_ERROR        = 0x31;
constexpr uint8_t QUERY_INPUT_DEVICE_ERROR    = 0x32;
constexpr uint8_t QUERY_MISSING_SHORT_ADDRESS = 0x33;
constexpr uint8_t QUERY_VERSION_NUMBER        = 0x34;
constexpr uint8_t QUERY_NUMBER_OF_INSTANCES   = 0x35;
constexpr uint8_t QUERY_OPERATING_MODE        = 0x3B;
}  // namespace Dali2DeviceCmd

class Dali {
public:
    // Logical target addresses accepted by setLevel(), command(), and query():
    //   0..63               : short address 0..63
    //   GROUP_BASE + 0..15  : group address 0..15
    //   BROADCAST_UNADDRESSED : all control gear without a short address (DALI-2)
    //   BROADCAST           : all control gear
    static constexpr uint8_t GROUP_BASE            = 0x80;  // 0x80..0x8F -> groups 0..15
    static constexpr uint8_t BROADCAST_UNADDRESSED = 0xFD;
    static constexpr uint8_t BROADCAST             = 0xFF;

    // Return codes of query() / sendForwardAndReceive()
    static constexpr int NO_ANSWER   = -1;  // nobody answered (= "NO" for yes/no queries)
    static constexpr int FRAME_ERROR = -2;  // something answered but the frame was garbled
                                            // (often: several drivers answered at once)

    struct LoopbackResult {
        int rawIdle;    // raw RX pin level when driveBus(true)
        int rawActive;  // raw RX pin level when driveBus(false)
        bool changed;   // true if toggling TX changed RX
    };

    Dali(int txPin, int rxPin, bool txInverted);

    // Configures the pins and detects the RX polarity from the idle bus.
    // Returns false if the bus does not look powered/idle.
    bool begin();

    // Runtime polarity control (useful when diagnosing unknown hardware/wiring).
    void setTxInverted(bool inverted);
    void setRxInverted(bool inverted);
    bool autoDetectRxPolarity();
    bool txInverted() const { return _txInverted; }
    bool rxInverted() const { return _rxInverted; }

    // Physical layer loopback check: toggles TX briefly and reads RX.
    LoopbackResult testBusLoopback();

    // Raw 16-bit forward frame (Control Gear: address byte, data byte).
    void sendForward(uint8_t addressByte, uint8_t dataByte);

    // Send the same 16-bit forward frame twice within ~20 ms (for config/commissioning cmds).
    void sendForwardTwice(uint8_t addressByte, uint8_t dataByte);

    // Send a raw 16-bit forward frame and wait for an 8-bit backward frame.
    int sendForwardAndReceive(uint8_t addressByte, uint8_t dataByte);

    // Raw 24-bit forward frame (DALI-2 Control Device: address, instance, opcode).
    void sendForward24(uint8_t addressByte, uint8_t instanceByte, uint8_t opcodeByte);

    // Send a raw 24-bit forward frame and wait for an 8-bit backward frame.
    int sendForward24AndReceive(uint8_t addressByte, uint8_t instanceByte, uint8_t opcodeByte);

    // Direct Arc Power Control: set level 0..254 on short addr (0..63),
    // group (GROUP_BASE + 0..15), BROADCAST_UNADDRESSED, or BROADCAST.
    void setLevel(uint8_t target, uint8_t level);

    // Send a standard command (see DaliCmd) to target.
    void command(uint8_t target, uint8_t cmd);

    // Send a configuration command twice within 100 ms (required by IEC 62386-102).
    void commandTwice(uint8_t target, uint8_t cmd);

    // Write a byte into the driver's DTR0 / DTR1 registers.
    void setDtr0(uint8_t value);
    void setDtr1(uint8_t value);

    // Send a DT6 (or other device type) extended query.
    int queryDeviceTypeExt(uint8_t target, uint8_t deviceType, uint8_t cmd);

    // Read `len` consecutive bytes from a DALI memory bank starting at `startAddr`.
    // Returns number of bytes actually read.
    size_t readMemoryBank(uint8_t target, uint8_t bank, uint8_t startAddr, uint8_t* buf, size_t len);

    // Send a query command and wait for the backward frame.
    // Returns 0..255, NO_ANSWER or FRAME_ERROR.
    int query(uint8_t target, uint8_t cmd);

    // Current bus state as seen through RX (true = bus HIGH / idle).
    bool busIsHigh() const;

    // Address byte helpers (exposed for diagnostics / raw inspection).
    static uint8_t cmdAddressByte(uint8_t target);
    static uint8_t dapcAddressByte(uint8_t target);
    static uint8_t device24ShortAddrByte(uint8_t shortAddr);
    static uint8_t device24GroupAddrByte(uint8_t group);

private:
    void driveBus(bool high) const;
    int  receiveBackward(uint32_t timeoutUs);
    void waitUntil(int64_t t) const;
    void sendBits(uint32_t frame, int numBits);

    int  _tx;
    int  _rx;
    bool _txInverted;
    bool _rxInverted = false;
    int64_t _lastFrameEnd = 0;
};
