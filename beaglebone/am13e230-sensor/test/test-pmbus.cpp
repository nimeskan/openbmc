// SPDX-License-Identifier: Apache-2.0
/*
 * Tests for pmbus.hpp and sim-device.hpp, run on the PC:
 *
 *   g++ -std=c++17 -Wall -Wextra -I.. -o test-pmbus test-pmbus.cpp && ./test-pmbus
 *
 * Part 1 checks the protocol code byte for byte against the example
 * transactions in PMBUS_INTERFACE.md section 7 (including every PEC byte).
 * Part 2 checks the simulated device against the behaviour in sections 2-5.
 */
#include "pmbus.hpp"
#include "sim-device.hpp"

#include <cmath>
#include <cstdio>

using namespace pmbus;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) {                                                           \
            failures++;                                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                  \
        }                                                                        \
    } while (0)

// A transport that records what is written and answers reads with canned bytes.
struct ScriptTransport : Transport {
    std::vector<uint8_t> lastWrite, reply;
    void transfer(uint8_t, const std::vector<uint8_t>& wr, uint8_t* rd, size_t rdLen) override
    {
        lastWrite = wr;
        if (rd) {
            std::memset(rd, 0xFF, rdLen);
            std::memcpy(rd, reply.data(), std::min(rdLen, reply.size()));
        }
    }
};

int main()
{
    // ---------------- Part 1: the spec's example bytes ----------------
    CHECK(crc8(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xF4);  // spec check value

    ScriptTransport t;
    PmbusDevice dev(t, 0x4C);
    CHECK((0x4C << 1) == 0x98);  // address byte, write
    CHECK(((0x4C << 1) | 1) == 0x99);

    // Reads: device replies "data PEC" (section 7, temperature 25.00 C, default limits)
    t.reply = {0x64, 0xF0, 0x9F};
    CHECK(dev.readWord(READ_TEMPERATURE_1) == 0xF064);
    CHECK(t.lastWrite == std::vector<uint8_t>({0x8D}));
    t.reply = {0x00, 0x8C};
    CHECK(dev.readByte(STATUS_BYTE) == 0x00);
    t.reply = {0x00, 0x00, 0xBB};
    CHECK(dev.readWord(STATUS_WORD) == 0x0000);
    t.reply = {0xA0, 0x4B};
    CHECK(dev.readByte(CAPABILITY) == 0xA0);
    t.reply = {0x22, 0xAC};
    CHECK(dev.readByte(PMBUS_REVISION) == 0x22);
    t.reply = {0xB8, 0xF1, 0xFB};
    CHECK(dev.readWord(OT_WARN_LIMIT) == 0xF1B8);
    t.reply = {0x02, 0x54, 0x49, 0x65};
    CHECK(dev.readBlock(MFR_ID) == "TI");
    t.reply = {0x0D, 0x41, 0x4D, 0x31, 0x33, 0x45, 0x32, 0x33, 0x30, 0x2D, 0x54, 0x45, 0x4D, 0x50, 0x26};
    CHECK(dev.readBlock(MFR_MODEL) == "AM13E230-TEMP");
    t.reply = {0x03, 0x31, 0x2E, 0x30, 0x73};
    CHECK(dev.readBlock(MFR_REVISION) == "1.0");

    // A damaged reply must be rejected
    bool threw = false;
    t.reply = {0x64, 0xF0, 0x9E};
    try { dev.readWord(READ_TEMPERATURE_1); } catch (const PecError&) { threw = true; }
    CHECK(threw);

    // Writes: what goes on the wire after the address byte (section 7)
    dev.writeWord(OT_WARN_LIMIT, 0xF190);
    CHECK(t.lastWrite == std::vector<uint8_t>({0x51, 0x90, 0xF1, 0x91}));
    dev.sendByte(CLEAR_FAULTS);
    CHECK(t.lastWrite == std::vector<uint8_t>({0x03, 0x40}));
    dev.writeByte(WRITE_PROTECT, 0x80);
    CHECK(t.lastWrite == std::vector<uint8_t>({0x10, 0x80, 0x26}));
    dev.writeByte(STATUS_TEMPERATURE, 0xFF);
    CHECK(t.lastWrite == std::vector<uint8_t>({0x7D, 0xFF, 0x40}));

    // LINEAR11 table (section 6), both directions
    struct { double c; uint16_t w; } table[] = {
        {125.00, 0xF1F4}, {110.00, 0xF1B8}, {100.00, 0xF190}, {25.25, 0xF065}, {25.00, 0xF064},
        {0.00, 0xF000}, {-10.50, 0xF7D6}, {-35.00, 0xF774}, {-40.00, 0xF760}};
    for (auto& e : table) {
        CHECK(doubleToLinear11(e.c) == e.w);
        CHECK(std::fabs(linear11ToDouble(e.w) - e.c) < 1e-9);
    }
    CHECK(std::fabs(linear11ToDouble(0x0019) - 25.0) < 1e-9);  // another exponent: 25 x 2^0

    // ---------------- Part 2: the simulated device ----------------
    SimTransport sim;
    sim.baseTemperature = 25.0;
    PmbusDevice s(sim, 0x4C);
    CHECK(s.readBlock(MFR_MODEL) == "AM13E230-TEMP");
    CHECK(s.readByte(PMBUS_REVISION) == 0x22);
    CHECK(s.readWord(OT_FAULT_LIMIT) == 0xF1F4);
    CHECK(s.readWord(UT_FAULT_LIMIT) == 0xF760);
    CHECK(s.readWord(STATUS_WORD) == 0x0000);
    double c = linear11ToDouble(s.readWord(READ_TEMPERATURE_1));
    CHECK(c > 24.0 && c < 26.0);

    // Another address: NACK
    threw = false;
    try { PmbusDevice(sim, 0x4D).readByte(STATUS_BYTE); } catch (const std::system_error&) { threw = true; }
    CHECK(threw);

    // Lower the warning limit below the temperature: OT_WARNING latches (after the next sample)
    s.writeWord(OT_WARN_LIMIT, doubleToLinear11(20.0));
    s.sendByte(CLEAR_FAULTS);  // re-checks the limits at once
    CHECK(s.readWord(STATUS_WORD) == SW_TEMPERATURE);
    CHECK(s.readByte(STATUS_TEMPERATURE) == ST_OT_WARNING);
    // Raise it again: the bit stays latched until cleared
    s.writeWord(OT_WARN_LIMIT, doubleToLinear11(110.0));
    CHECK(s.readByte(STATUS_TEMPERATURE) == ST_OT_WARNING);
    s.writeByte(STATUS_TEMPERATURE, ST_OT_WARNING);  // write 1 to clear
    CHECK(s.readByte(STATUS_TEMPERATURE) == 0);

    // Errors are reported only in STATUS_CML
    s.writeByte(WRITE_PROTECT, 0x80);
    s.writeWord(OT_WARN_LIMIT, doubleToLinear11(90.0));  // refused: write-protected
    CHECK(s.readWord(OT_WARN_LIMIT) == 0xF1B8);
    CHECK(s.readByte(STATUS_CML) == 0x80);
    CHECK((s.readWord(STATUS_WORD) & SW_CML) != 0);
    s.writeByte(STATUS_CML, 0x80);
    CHECK(s.readByte(STATUS_CML) == 0x00);
    s.writeByte(WRITE_PROTECT, 0x33);  // not a valid value
    CHECK(s.readByte(STATUS_CML) == 0x40);
    s.writeByte(STATUS_CML, 0xFF);
    s.writeByte(WRITE_PROTECT, 0x00);
    {   // a write with a wrong PEC byte is discarded
        std::vector<uint8_t> bad{OT_WARN_LIMIT, 0x90, 0xF1, 0x00};
        sim.transfer(0x4C, bad, nullptr, 0);
        CHECK(s.readByte(STATUS_CML) == 0x20);
        CHECK(s.readWord(OT_WARN_LIMIT) == 0xF1B8);
        s.writeByte(STATUS_CML, 0xFF);
    }
    {   // unknown command: reads FF, CML 0x80
        uint8_t rd[2];
        sim.transfer(0x4C, {0x8E}, rd, 2);
        CHECK(rd[0] == 0xFF && rd[1] == 0xFF);
        CHECK(s.readByte(STATUS_CML) == 0x80);
        s.sendByte(CLEAR_FAULTS);
    }

    // Sensor fault: bit 0 of STATUS_BYTE and bit 8 of STATUS_WORD, latched until CLEAR_FAULTS
    sim.sensorBroken = true;
    s.sendByte(CLEAR_FAULTS);  // forces a new sample, which fails
    CHECK((s.readWord(STATUS_WORD) & (SW_NONE_OF_THE_ABOVE | SW_UNKNOWN)) == (SW_NONE_OF_THE_ABOVE | SW_UNKNOWN));
    sim.sensorBroken = false;
    CHECK((s.readWord(STATUS_WORD) & SW_UNKNOWN) != 0);  // still latched
    s.sendByte(CLEAR_FAULTS);
    CHECK(s.readWord(STATUS_WORD) == 0x0000);

    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
