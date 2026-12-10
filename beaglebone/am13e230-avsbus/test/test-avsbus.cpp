// SPDX-License-Identifier: Apache-2.0
/*
 * Tests for avsbus.hpp and sim-device.hpp, run on the PC:
 *
 *   g++ -std=c++17 -Wall -Wextra -I.. -o test-avsbus test-avsbus.cpp && ./test-avsbus
 *
 * Part 1 checks the frame code bit for bit against the example frames in
 * AVSBUS_INTERFACE.md section 7 (including every CRC).
 * Part 2 replays section 7 against the simulated device and compares every
 * response frame.
 * Part 3 checks the simulated device and the host code against the
 * behaviour in sections 3-5 and 8.
 */
#include "avsbus.hpp"
#include "sim-device.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace avsbus;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) {                                                           \
            failures++;                                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                  \
        }                                                                        \
    } while (0)

// The example frames of spec section 7: command, response.
struct Example {
    const char* what;
    uint32_t command, response;
};
static const Example examples[] = {
    {"Read VOLTAGE, rail 0", 0x7007FFFA, 0x1403E8FF},
    {"Write VOLTAGE 1200 mV (commit)", 0x40002581, 0x14FFFFFE},
    {"Read VOLTAGE", 0x7007FFFA, 0x0404B0FF},
    {"Write TRANSITION_RATE 5/5 mV/us", 0x4080282F, 0x04FFFFFF},
    {"Read TEMPERATURE", 0x7187FFFD, 0x04013AFD},
    {"Read CURRENT", 0x7107FFF9, 0x44FFFFFB},
    {"Read STATUS", 0x7707FFF8, 0x040000F9},
    {"Write STATUS, clear all", 0x4707FFFB, 0x04FFFFFF},
    {"Read VERSION", 0x7787FFFC, 0x040000F9},
    {"Write VOLTAGE_RESET", 0x42000002, 0x04FFFFFF},
    {"Read MFR measured VOUT", 0x7807FFFF, 0x0403EAFA},
    {"Read VOLTAGE, rail 3", 0x701FFFF8, 0xC4FFFFF8},
};

// A transport that damages the first `damage` responses, then passes through.
struct FlakyTransport : Transport {
    Transport& inner;
    int damage;
    FlakyTransport(Transport& t, int d) : inner(t), damage(d) {}
    void transfer(const uint8_t* tx, uint8_t* rx, size_t len) override
    {
        inner.transfer(tx, rx, len);
        if (damage > 0) {
            damage--;
            rx[6] ^= 0x01;  // one bit of the response's data
        }
    }
};

static uint32_t statusWord(AvsBus& b)
{
    uint16_t v = 0;
    b.read(false, STATUS, v);
    return v;
}

int main()
{
    // ---------------- Part 1: frames and CRC ----------------
    for (const Example& e : examples) {
        CHECK(crcOk(e.command));
        CHECK(crcOk(e.response));
        CHECK(responseShapeOk(e.response));
    }
    // "7007FFFA is the read command IBM's OCC firmware builds (0x7007FFF8) with its CRC (2)"
    CHECK(crc3(0x7007FFF8) == 2);
    CHECK(withCrc(0x7007FFF8) == 0x7007FFFA);

    // Building each command of section 7 from its fields gives the same 32 bits.
    CHECK(makeCommand(READ, false, VOLTAGE, 0, 0xFFFF) == 0x7007FFFA);
    CHECK(makeCommand(WRITE_COMMIT, false, VOLTAGE, 0, 1200) == 0x40002581);
    CHECK(makeCommand(WRITE_COMMIT, false, TRANSITION_RATE, 0, 0x0505) == 0x4080282F);
    CHECK(makeCommand(READ, false, TEMPERATURE, 0, 0xFFFF) == 0x7187FFFD);
    CHECK(makeCommand(READ, false, CURRENT, 0, 0xFFFF) == 0x7107FFF9);
    CHECK(makeCommand(READ, false, STATUS, 0, 0xFFFF) == 0x7707FFF8);
    CHECK(makeCommand(WRITE_COMMIT, false, STATUS, 0, 0xFFFF) == 0x4707FFFB);
    CHECK(makeCommand(READ, false, VERSION, 0, 0xFFFF) == 0x7787FFFC);
    CHECK(makeCommand(WRITE_COMMIT, false, VOLTAGE_RESET, 0, 0) == 0x42000002);
    CHECK(makeCommand(READ, true, MFR_VOUT, 0, 0xFFFF) == 0x7807FFFF);
    CHECK(makeCommand(READ, false, VOLTAGE, 3, 0xFFFF) == 0x701FFFF8);

    // Decoding responses
    Response r = decodeResponse(0x1403E8FF);
    CHECK(r.ack == ACK_OK && r.status == (SR_VDONE | SR_AVSCONTROL) && r.data == 1000);
    r = decodeResponse(0x04013AFD);
    CHECK(r.data == 0x013A && decicelsius(r.data) == 31.4);
    r = decodeResponse(0x44FFFFFB);
    CHECK(r.ack == ACK_NO_ACTION && r.data == 0xFFFF);
    r = decodeResponse(0xC4FFFFF8);
    CHECK(r.ack == ACK_INVALID);
    CHECK(decicelsius(0xFFF6) == -1.0);
    CHECK(millivoltsToVolts(1002) == 1.002);
    // An undriven line is not a response
    CHECK(!responseShapeOk(0xFFFFFFFF));
    CHECK(!responseShapeOk(0x00000000));

    // ---------------- Part 2: section 7 against the simulator ----------------
    {
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        for (const Example& e : examples) {
            uint32_t got = bus.transact(e.command);
            if (got != e.response)
                std::printf("  section 7 \"%s\": got %08X, spec %08X\n", e.what, got, e.response);
            CHECK(got == e.response);
            sim.manualUs += 1000;  // 1 ms between frames
        }
    }

    // ---------------- Part 3: behaviour ----------------
    {   // reads that answer "no action", and invalid requests
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        uint16_t v;
        CHECK(!bus.read(false, CURRENT, v));       // not measured: SlaveAck 01
        CHECK(bus.read(false, VERSION, v) && v == 0);
        CHECK(bus.read(true, MFR_DAC_CODE, v) && v == 1241);  // 1000 mV of 3300 mV, 12 bits
        bool threw = false;
        try { bus.write(TEMPERATURE, 5); } catch (const InvalidRequest&) { threw = true; }
        CHECK(threw);                              // write to a read-only type
        threw = false;
        try { bus.read(false, 0x5, v); } catch (const InvalidRequest&) { threw = true; }
        CHECK(threw);                              // POWER_MODE (5) unsupported
        threw = false;
        try { bus.read(true, 0x2, v); } catch (const InvalidRequest&) { threw = true; }
        CHECK(threw);                              // manufacturer type 2 doesn't exist
        CHECK(decodeResponse(bus.transact(makeCommand(RESERVED, false, VOLTAGE, 0, 0xFFFF))).ack == ACK_INVALID);
        CHECK(decodeResponse(bus.transact(makeCommand(READ, false, VOLTAGE, BROADCAST, 0xFFFF))).ack ==
              ACK_INVALID);                        // broadcast read
        CHECK(decodeResponse(bus.transact(makeCommand(WRITE_COMMIT, true, MFR_VOUT, 0, 5))).ack == ACK_INVALID);
        // broadcast write runs on our rail
        CHECK(decodeResponse(bus.transact(makeCommand(WRITE_COMMIT, false, VOLTAGE, BROADCAST, 1100))).ack ==
              ACK_OK);
        CHECK(sim.target() == 1100);
        AvsBus rail3(sim, 3);
        threw = false;
        try { rail3.read(false, VOLTAGE, v); } catch (const InvalidRequest&) { threw = true; }
        CHECK(threw);                              // wrong rail
    }
    {   // ramp, settling, VDone
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        bus.write(TRANSITION_RATE, 0x0101);        // 1 mV/us both ways
        bus.write(VOLTAGE, 1500);
        sim.manualUs += 100;
        uint16_t v;
        uint8_t sr = 0;
        bus.read(false, VOLTAGE, v, &sr);
        CHECK(v == 1500);                          // the target, not the output
        CHECK(std::fabs(sim.output() - 1100) < 0.5);  // 100 us at 1 mV/us
        CHECK(!(sr & SR_VDONE));
        sim.manualUs += 400;                       // ramp done at 500 us
        bus.read(true, MFR_VOUT, v);
        CHECK(v == 1502);                          // output + 2 mV readback offset
        sim.manualUs += 7000;                      // still settling (8 ms)
        bus.read(false, VOLTAGE, v, &sr);
        CHECK(!(sr & SR_VDONE));
        sim.manualUs += 1500;
        bus.read(false, VOLTAGE, v, &sr);
        CHECK(sr & SR_VDONE);
        CHECK(statusWord(bus) == ST_VDONE);
        // falling, rate 0 = step at once
        bus.write(TRANSITION_RATE, 0x0000);
        bus.write(VOLTAGE, 900);
        sim.manualUs += 1;
        bus.read(true, MFR_VOUT, v);
        CHECK(v == 902);
        // VOLTAGE_RESET goes back to 1000 mV
        bus.write(VOLTAGE_RESET, 0);
        CHECK(sim.target() == 1000);
    }
    {   // clamping and write-1-to-clear
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        bus.write(VOLTAGE, 50);
        CHECK(sim.target() == 100);
        CHECK(statusWord(bus) & ST_MFR_CLAMPED);
        uint8_t sr = 0;
        uint16_t v;
        bus.read(false, VERSION, v, &sr);
        CHECK(sr & SR_ALERT);                      // any latched bit raises StatusAlert
        bus.write(STATUS, ST_MFR_CLAMPED);
        CHECK(!(statusWord(bus) & ST_MFR_CLAMPED));
        bus.write(VOLTAGE, 3300);
        CHECK(sim.target() == 3000);
        CHECK(statusWord(bus) & ST_MFR_CLAMPED);
        bus.write(STATUS, 0xFFFF);                 // clear all: VDone can't be cleared
        sim.manualUs += 20000;
        CHECK(statusWord(bus) == ST_VDONE);
    }
    {   // write and hold (spec section 3)
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        bus.write(VOLTAGE, 1500, true);
        CHECK(sim.target() == 1000);               // stored, not applied
        bus.write(STATUS, 0xFFFF);                 // a STATUS write doesn't commit
        CHECK(sim.target() == 1000);
        bus.write(TRANSITION_RATE, 0x0203);        // a commit: held voltage first, then this
        CHECK(sim.target() == 1500);
        uint16_t v;
        bus.read(false, TRANSITION_RATE, v);
        CHECK(v == 0x0203);
        bus.write(VOLTAGE_RESET, 0, true);
        bus.write(VOLTAGE, 1200);                  // held reset first, then 1200: ends at 1200
        CHECK(sim.target() == 1200);
    }
    {   // readback warnings: a low readback raises VOUT_UV and MFR bit 3
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        sim.offsetMv = -30;
        sim.manualUs += 1000;
        uint32_t s = statusWord(bus);
        CHECK((s & ST_VOUT_UV) && (s & ST_MFR_VOUT_OOB) && !(s & ST_VDONE));
        bus.write(STATUS, ST_VOUT_UV | ST_MFR_VOUT_OOB);
        sim.manualUs += 1000;
        s = statusWord(bus);
        CHECK((s & ST_VOUT_UV) && (s & ST_MFR_VOUT_OOB));  // still present: set again
        sim.offsetMv = 30;                         // too high: MFR bit 3 only
        bus.write(STATUS, 0xFFFF);
        sim.manualUs += 1000;
        s = statusWord(bus);
        CHECK(!(s & ST_VOUT_UV) && (s & ST_MFR_VOUT_OOB));
        sim.offsetMv = 15;                         // at the edge of the band: fine
        bus.write(STATUS, 0xFFFF);
        sim.manualUs += 1000;
        CHECK(statusWord(bus) == ST_VDONE);
    }
    {   // temperature: OT warning at 110.0 C, unavailable sensor
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        uint16_t v;
        sim.tempDeciC = 1099;
        CHECK(bus.read(false, TEMPERATURE, v) && v == 1099);
        CHECK(!(statusWord(bus) & ST_OT));
        sim.tempDeciC = 1100;
        bus.read(false, TEMPERATURE, v);
        CHECK(statusWord(bus) & ST_OT);
        sim.tempDeciC = -125;
        CHECK(bus.read(false, TEMPERATURE, v) && decicelsius(v) == -12.5);
        sim.tempAvailable = false;
        CHECK(!bus.read(false, TEMPERATURE, v));   // SlaveAck 01
        CHECK(statusWord(bus) & ST_MFR_TEMP_NA);
    }
    {   // a damaged command is not run, and its response CRC is inverted (spec section 8)
        SimTransport sim;
        sim.manualTime = true;
        AvsBus bus(sim, 0);
        uint32_t bad = makeCommand(WRITE_COMMIT, false, VOLTAGE, 0, 1200) ^ (1u << 3);  // flip a data bit
        uint32_t resp = bus.transact(bad);
        CHECK(!crcOk(resp));
        CHECK(decodeResponse(resp).ack == ACK_OK); // SlaveAck still reads 00
        CHECK(sim.target() == 1000);               // not run
        CHECK(statusWord(bus) & ST_MFR_BUS_ERR);
        // a frame without the start code: lost framing
        bus.write(STATUS, 0xFFFF);
        CHECK(bus.transact(0x00000000) == 0xFFFFFFFF);
        CHECK(statusWord(bus) & ST_MFR_BUS_ERR);
    }
    {   // host side: retry after a damaged response; give up when nobody answers
        SimTransport sim;
        sim.manualTime = true;
        FlakyTransport flaky(sim, 1);
        AvsBus bus(flaky, 0);
        uint16_t v = 0;
        CHECK(bus.read(false, VOLTAGE, v) && v == 1000);
        CHECK(bus.crcErrors == 1);
        sim.present = false;
        bool threw = false;
        std::string msg;
        try { bus.read(false, VOLTAGE, v); } catch (const WireError& e) { threw = true, msg = e.what(); }
        CHECK(threw);
        CHECK(msg.find("no response (SData stays high)") != std::string::npos);
        FlakyTransport always(sim, 100);
        sim.present = true;
        AvsBus bus2(always, 0);
        threw = false;
        try { bus2.read(false, VOLTAGE, v); } catch (const WireError& e) { threw = true, msg = e.what(); }
        CHECK(threw);
        CHECK(msg.find("response CRC error") != std::string::npos);
        CHECK(bus2.crcErrors == 4);                // the first try and 3 retries
    }
    {   // back-to-back commands (spec section 6)
        SimTransport sim;
        sim.manualTime = true;
        uint8_t tx[12], rx[12];
        uint32_t a = makeCommand(READ, false, VOLTAGE, 0, 0xFFFF), b = makeCommand(READ, false, TEMPERATURE, 0, 0xFFFF);
        for (int i = 0; i < 4; i++)
            tx[i] = uint8_t(a >> (24 - 8 * i)), tx[4 + i] = uint8_t(b >> (24 - 8 * i)), tx[8 + i] = 0xFF;
        sim.transfer(tx, rx, sizeof tx);
        auto word = [&](int at) {
            return uint32_t(rx[at]) << 24 | uint32_t(rx[at + 1]) << 16 | uint32_t(rx[at + 2]) << 8 | rx[at + 3];
        };
        CHECK(word(0) == 0xFFFFFFFF);
        CHECK(word(4) == 0x1403E8FF);              // response to the first, while the second goes out
        CHECK(decodeResponse(word(8)).data == 314);
    }
    {   // the control file
        const char* path = "/tmp/test-avsbus-control";
        SimTransport sim;
        sim.manualTime = true;
        sim.controlFile = path;
        AvsBus bus(sim, 0);
        uint16_t v;
        std::FILE* f = std::fopen(path, "w");
        std::fputs("temp=45.5 offset=-40\n", f);
        std::fclose(f);
        CHECK(bus.read(false, TEMPERATURE, v) && v == 455);
        CHECK(bus.read(true, MFR_VOUT, v) && v == 960);
        f = std::fopen(path, "w");
        std::fputs("temp=none\n", f);
        std::fclose(f);
        CHECK(!bus.read(false, TEMPERATURE, v));
        f = std::fopen(path, "w");
        std::fputs("absent\n", f);
        std::fclose(f);
        CHECK(bus.transact(makeCommand(READ, false, VOLTAGE, 0, 0xFFFF)) == 0xFFFFFFFF);
        f = std::fopen(path, "w");
        std::fputs("112\n", f);
        std::fclose(f);
        CHECK(bus.read(false, TEMPERATURE, v) && v == 1120);
        std::remove(path);
    }

    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
