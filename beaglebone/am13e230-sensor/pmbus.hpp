// SPDX-License-Identifier: Apache-2.0
/*
 * pmbus.hpp: the AM13E230 PMBus temperature sensor's wire protocol, from
 * PMBUS_INTERFACE.md (the device's host interface specification).
 *
 *   - PEC: CRC-8, polynomial 0x07, init 0, no reflection (spec section 2)
 *   - LINEAR11: the number format of temperatures and limits (section 6)
 *   - PmbusDevice: Read Byte/Word, Block Read, Write Byte/Word, Send Byte,
 *     each with a PEC byte, over any Transport (section 2)
 *
 * The I2C transfer itself is behind the small Transport interface, so the
 * same code runs against /dev/i2c-N (I2cDevTransport, in am13e230-sensor.cpp)
 * or against the simulated device in sim-device.hpp.
 */
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace pmbus {

// ---- command codes (spec section 3) ----
constexpr uint8_t CLEAR_FAULTS = 0x03;
constexpr uint8_t WRITE_PROTECT = 0x10;
constexpr uint8_t CAPABILITY = 0x19;
constexpr uint8_t OT_FAULT_LIMIT = 0x4F;
constexpr uint8_t OT_WARN_LIMIT = 0x51;
constexpr uint8_t UT_WARN_LIMIT = 0x52;
constexpr uint8_t UT_FAULT_LIMIT = 0x53;
constexpr uint8_t STATUS_BYTE = 0x78;
constexpr uint8_t STATUS_WORD = 0x79;
constexpr uint8_t STATUS_TEMPERATURE = 0x7D;
constexpr uint8_t STATUS_CML = 0x7E;
constexpr uint8_t READ_TEMPERATURE_1 = 0x8D;
constexpr uint8_t PMBUS_REVISION = 0x98;
constexpr uint8_t MFR_ID = 0x99;
constexpr uint8_t MFR_MODEL = 0x9A;
constexpr uint8_t MFR_REVISION = 0x9B;

// ---- status bits (spec section 4) ----
constexpr uint16_t SW_NONE_OF_THE_ABOVE = 0x0001;  // sensor fault (latched)
constexpr uint16_t SW_CML = 0x0002;                 // STATUS_CML != 0
constexpr uint16_t SW_TEMPERATURE = 0x0004;         // STATUS_TEMPERATURE != 0
constexpr uint16_t SW_UNKNOWN = 0x0100;             // same as bit 0
constexpr uint8_t ST_OT_FAULT = 0x80;
constexpr uint8_t ST_OT_WARNING = 0x40;
constexpr uint8_t ST_UT_WARNING = 0x20;
constexpr uint8_t ST_UT_FAULT = 0x10;

// PEC: CRC-8, polynomial x^8 + x^2 + x + 1 (0x07), initial value 0, MSB first.
inline uint8_t crc8(const uint8_t* data, size_t len, uint8_t crc = 0)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc & 0x80) ? uint8_t((crc << 1) ^ 0x07) : uint8_t(crc << 1);
    }
    return crc;
}
inline uint8_t crc8(const std::vector<uint8_t>& v) { return crc8(v.data(), v.size()); }

// LINEAR11 -> degrees C (spec section 6: value = Y x 2^N).
inline double linear11ToDouble(uint16_t raw)
{
    int n = raw >> 11;              // 5-bit exponent
    int y = raw & 0x7FF;            // 11-bit mantissa
    if (n > 15) n -= 32;            // sign-extend
    if (y > 1023) y -= 2048;
    return n >= 0 ? double(y) * (1 << n) : double(y) / (1 << -n);
}

// degrees C -> LINEAR11 with N = -2 (0.25 C steps), rounded to nearest, as the device reports.
inline uint16_t doubleToLinear11(double c)
{
    long y = long(c >= 0 ? c * 4 + 0.5 : c * 4 - 0.5);
    if (y > 1023) y = 1023;
    if (y < -1024) y = -1024;
    return uint16_t((0x1E << 11) | (y & 0x7FF));
}

// One I2C transaction: write `wr`, then (if rdLen > 0) a repeated start and
// a read of rdLen bytes. Throws std::system_error on a bus error (e.g. NACK).
class Transport {
  public:
    virtual ~Transport() = default;
    virtual void transfer(uint8_t addr, const std::vector<uint8_t>& wr, uint8_t* rd,
                          size_t rdLen) = 0;
};

// A PEC byte that doesn't match: the data was damaged on the wire.
struct PecError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class PmbusDevice {
  public:
    PmbusDevice(Transport& t, uint8_t addr) : t_(t), addr_(addr) {}
    uint8_t address() const { return addr_; }

    // Read Byte:  S addr+W cmd Sr addr+R data PEC P
    uint8_t readByte(uint8_t cmd)
    {
        uint8_t rd[2];
        t_.transfer(addr_, {cmd}, rd, sizeof rd);
        checkReadPec(cmd, rd, 1, rd[1]);
        return rd[0];
    }

    // Read Word:  S addr+W cmd Sr addr+R lo hi PEC P   (little-endian)
    uint16_t readWord(uint8_t cmd)
    {
        uint8_t rd[3];
        t_.transfer(addr_, {cmd}, rd, sizeof rd);
        checkReadPec(cmd, rd, 2, rd[2]);
        return uint16_t(rd[0] | (rd[1] << 8));
    }

    // Block Read: S addr+W cmd Sr addr+R count d0..d(count-1) PEC P
    // Our I2C controller (i2c-omap) can't let the device decide the length,
    // so read count + up to 32 data bytes + PEC in one go; the device sends
    // FF after the PEC (spec section 2).
    std::string readBlock(uint8_t cmd)
    {
        uint8_t rd[1 + 32 + 1];
        t_.transfer(addr_, {cmd}, rd, sizeof rd);
        size_t count = rd[0];
        if (count > 32)
            throw std::runtime_error("block read: bad byte count " + std::to_string(count));
        checkReadPec(cmd, rd, 1 + count, rd[1 + count]);
        return std::string(reinterpret_cast<const char*>(rd + 1), count);
    }

    // Send Byte:  S addr+W cmd PEC P
    void sendByte(uint8_t cmd) { write({cmd}); }
    // Write Byte: S addr+W cmd data PEC P
    void writeByte(uint8_t cmd, uint8_t v) { write({cmd, v}); }
    // Write Word: S addr+W cmd lo hi PEC P
    void writeWord(uint8_t cmd, uint16_t v) { write({cmd, uint8_t(v & 0xFF), uint8_t(v >> 8)}); }

  private:
    // A write: the PEC covers the address byte (addr << 1) and every byte sent.
    void write(std::vector<uint8_t> bytes)
    {
        std::vector<uint8_t> forPec{uint8_t(addr_ << 1)};
        forPec.insert(forPec.end(), bytes.begin(), bytes.end());
        bytes.push_back(crc8(forPec));
        t_.transfer(addr_, bytes, nullptr, 0);
    }

    // A read: the PEC covers addr+W, cmd, addr+R and the data (block count included).
    void checkReadPec(uint8_t cmd, const uint8_t* data, size_t len, uint8_t pec)
    {
        std::vector<uint8_t> forPec{uint8_t(addr_ << 1), cmd, uint8_t((addr_ << 1) | 1)};
        forPec.insert(forPec.end(), data, data + len);
        uint8_t want = crc8(forPec);
        if (want != pec) {
            char msg[96];
            std::snprintf(msg, sizeof msg, "PEC mismatch on command 0x%02X: got 0x%02X, expected 0x%02X",
                          cmd, pec, want);
            throw PecError(msg);
        }
    }

    Transport& t_;
    uint8_t addr_;
};

} // namespace pmbus
