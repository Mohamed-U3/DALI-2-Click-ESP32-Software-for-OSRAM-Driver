#include "Dali.h"
#include "esp_timer.h"

namespace {
constexpr int64_t TE_US             = 417;     // half bit time (416.67 us)
constexpr int64_t BIT_US            = 833;     // full bit time
constexpr int64_t FWD_SETTLE_US     = 14000;   // min. gap before a new forward frame (DALI-2: 13.5 ms)
constexpr uint32_t BACKWARD_WAIT_US = 15000;   // driver answers 2.9..10.5 ms after forward frame (generous margin)
constexpr int64_t EDGE_WINDOW_US    = TE_US * 2 / 3;  // tolerance when looking for mid-bit edges

portMUX_TYPE s_daliMux = portMUX_INITIALIZER_UNLOCKED;

inline int64_t nowUs() { return esp_timer_get_time(); }
}  // namespace

Dali::Dali(int txPin, int rxPin, bool txInverted)
    : _tx(txPin), _rx(rxPin), _txInverted(txInverted) {}

bool Dali::begin() {
    pinMode(_tx, OUTPUT);
    driveBus(true);               // release the bus (idle = HIGH)
    pinMode(_rx, INPUT);
    delay(50);
    return autoDetectRxPolarity();
}

void Dali::setTxInverted(bool inverted) {
    _txInverted = inverted;
    driveBus(true);
    delay(20);
    _lastFrameEnd = nowUs();
}

void Dali::setRxInverted(bool inverted) {
    _rxInverted = inverted;
}

bool Dali::autoDetectRxPolarity() {
    driveBus(true);
    delay(10);
    // Detect RX polarity: an idle, powered DALI bus is HIGH, so whatever
    // level RX shows now means "bus HIGH". Sample a few times to be sure.
    int highCount = 0;
    for (int i = 0; i < 20; ++i) {
        highCount += digitalRead(_rx);
        delay(1);
    }
    bool stable = (highCount == 0 || highCount == 20);
    _rxInverted = (highCount < 10);   // RX LOW at idle -> inverted
    _lastFrameEnd = nowUs();
    return stable;
}

Dali::LoopbackResult Dali::testBusLoopback() {
    LoopbackResult res{0, 0, false};
    driveBus(true);
    delay(5);
    res.rawIdle = digitalRead(_rx);

    driveBus(false);
    delay(2);
    res.rawActive = digitalRead(_rx);

    driveBus(true);
    delay(5);
    _lastFrameEnd = nowUs();
    res.changed = (res.rawIdle != res.rawActive);
    return res;
}

void Dali::driveBus(bool high) const {
    // high == true -> release bus (HIGH), false -> pull bus LOW
    bool pinLevel = _txInverted ? !high : high;
    digitalWrite(_tx, pinLevel ? HIGH : LOW);
}

bool Dali::busIsHigh() const {
    bool level = digitalRead(_rx) == HIGH;
    return _rxInverted ? !level : level;
}

void Dali::waitUntil(int64_t t) const {
    while (nowUs() < t) { /* busy wait, us precision */ }
}

uint8_t Dali::cmdAddressByte(uint8_t target) {
    if (target == BROADCAST)             return 0xFF;  // 1111 1111
    if (target == BROADCAST_UNADDRESSED) return 0xFD;  // 1111 1101
    if ((target & 0xF0) == GROUP_BASE) {
        return (uint8_t)(0x81 | ((target & 0x0F) << 1));  // 100G GGG1
    }
    return (uint8_t)(((target & 0x3F) << 1) | 0x01);      // 0AAA AAA1
}

uint8_t Dali::dapcAddressByte(uint8_t target) {
    if (target == BROADCAST)             return 0xFE;  // 1111 1110
    if (target == BROADCAST_UNADDRESSED) return 0xFC;  // 1111 1100
    if ((target & 0xF0) == GROUP_BASE) {
        return (uint8_t)(0x80 | ((target & 0x0F) << 1));  // 100G GGG0
    }
    return (uint8_t)((target & 0x3F) << 1);               // 0AAA AAA0
}

uint8_t Dali::device24ShortAddrByte(uint8_t shortAddr) {
    return (uint8_t)(((shortAddr & 0x3F) << 1) | 0x01);   // 0AAA AAA1
}

uint8_t Dali::device24GroupAddrByte(uint8_t group) {
    return (uint8_t)(0x81 | ((group & 0x1F) << 1));       // 10GG GGG1 (groups 0..31)
}

void Dali::sendBits(uint32_t frame, int numBits) {
    // Respect the settling time since the previous frame.
    int64_t earliest = _lastFrameEnd + FWD_SETTLE_US;
    while (nowUs() < earliest) {
        delayMicroseconds(100);
    }

    portENTER_CRITICAL(&s_daliMux);
    int64_t t = nowUs() + 10;

    // Start bit (logical 1): LOW then HIGH
    waitUntil(t);           driveBus(false);
    waitUntil(t += TE_US);  driveBus(true);
    t += TE_US;

    // Data bits, MSB first
    for (int i = numBits - 1; i >= 0; --i) {
        bool bit = (frame >> i) & 1;
        waitUntil(t);           driveBus(!bit);   // first half: inverse of bit
        waitUntil(t += TE_US);  driveBus(bit);    // second half: bit value
        t += TE_US;
    }

    // Stop bits: 2 bit times idle HIGH
    waitUntil(t);
    driveBus(true);
    waitUntil(t + 2 * BIT_US);
    portEXIT_CRITICAL(&s_daliMux);

    _lastFrameEnd = nowUs();
}

void Dali::sendForward(uint8_t addressByte, uint8_t dataByte) {
    const uint32_t frame = ((uint32_t)addressByte << 8) | dataByte;
    sendBits(frame, 16);
}

void Dali::sendForwardTwice(uint8_t addressByte, uint8_t dataByte) {
    sendForward(addressByte, dataByte);
    delay(20);  // Must be < 100 ms for DALI repeat-twice commands
    sendForward(addressByte, dataByte);
}

void Dali::sendForward24(uint8_t addressByte, uint8_t instanceByte, uint8_t opcodeByte) {
    const uint32_t frame = ((uint32_t)addressByte << 16)
                         | ((uint32_t)instanceByte << 8)
                         | opcodeByte;
    sendBits(frame, 24);
}

int Dali::receiveBackward(uint32_t timeoutUs) {
    int result;
    portENTER_CRITICAL(&s_daliMux);
    do {
        const int64_t deadline = nowUs() + timeoutUs;

        // 1) Wait for the falling edge of the start bit.
        while (busIsHigh()) {
            if (nowUs() > deadline) { result = NO_ANSWER; goto done; }
        }
        int64_t t0 = nowUs();

        // 2) Start bit mid-edge: bus goes back HIGH after ~1 Te.
        while (!busIsHigh()) {
            if (nowUs() - t0 > TE_US + EDGE_WINDOW_US) { result = FRAME_ERROR; goto done; }
        }
        int64_t tMid = nowUs();
        if (tMid - t0 < TE_US - EDGE_WINDOW_US) { result = FRAME_ERROR; goto done; }  // glitch

        // 3) 8 data bits. Each bit is decoded from its first half, and we
        //    re-synchronise on every mid-bit edge so clock drift doesn't add up.
        uint8_t value = 0;
        for (int i = 0; i < 8; ++i) {
            waitUntil(tMid + TE_US + TE_US / 2);          // centre of first half
            bool firstHalfHigh = busIsHigh();

            // Wait for the mid-bit transition (to the opposite level).
            int64_t expected = tMid + 2 * TE_US;
            while (busIsHigh() == firstHalfHigh) {
                if (nowUs() > expected + EDGE_WINDOW_US) { result = FRAME_ERROR; goto done; }
            }
            tMid = nowUs();
            // first half LOW -> rising edge -> logical 1
            value = (uint8_t)((value << 1) | (firstHalfHigh ? 0 : 1));
        }

        // 4) Stop bits: bus must be HIGH.
        waitUntil(tMid + TE_US + TE_US / 2);
        if (!busIsHigh()) { result = FRAME_ERROR; goto done; }
        waitUntil(tMid + TE_US + 2 * BIT_US);
        result = value;
    } while (false);
done:
    portEXIT_CRITICAL(&s_daliMux);
    _lastFrameEnd = nowUs();
    return result;
}

int Dali::sendForwardAndReceive(uint8_t addressByte, uint8_t dataByte) {
    sendForward(addressByte, dataByte);
    return receiveBackward(BACKWARD_WAIT_US);
}

int Dali::sendForward24AndReceive(uint8_t addressByte, uint8_t instanceByte, uint8_t opcodeByte) {
    sendForward24(addressByte, instanceByte, opcodeByte);
    return receiveBackward(BACKWARD_WAIT_US);
}

void Dali::setLevel(uint8_t target, uint8_t level) {
    if (level > 254) level = 254;   // 255 = MASK ("no change") in DALI
    sendForward(dapcAddressByte(target), level);
}

void Dali::command(uint8_t target, uint8_t cmd) {
    sendForward(cmdAddressByte(target), cmd);
}

void Dali::commandTwice(uint8_t target, uint8_t cmd) {
    sendForwardTwice(cmdAddressByte(target), cmd);
}

void Dali::setDtr0(uint8_t value) {
    sendForward(DaliSpecial::DTR0, value);
}

void Dali::setDtr1(uint8_t value) {
    sendForward(DaliSpecial::DTR1, value);
}

int Dali::queryDeviceTypeExt(uint8_t target, uint8_t deviceType, uint8_t cmd) {
    sendForward(DaliSpecial::ENABLE_DEVICE_TYPE, deviceType);
    return query(target, cmd);
}

size_t Dali::readMemoryBank(uint8_t target, uint8_t bank, uint8_t startAddr, uint8_t* buf, size_t len) {
    setDtr1(bank);
    setDtr0(startAddr);
    size_t count = 0;
    for (size_t i = 0; i < len; ++i) {
        int r = query(target, DaliCmd::READ_MEMORY_LOCATION);
        if (r < 0) break;
        buf[count++] = (uint8_t)r;
    }
    return count;
}

int Dali::query(uint8_t target, uint8_t cmd) {
    return sendForwardAndReceive(cmdAddressByte(target), cmd);
}
