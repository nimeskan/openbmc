// SPDX-License-Identifier: Apache-2.0
/*
 * avsbus.hpp: the AVSBus wire protocol of the AM13E230 AVSBus target, written
 * from AVSBUS_INTERFACE.md ("spec" below):
 *   - 32-bit command and response frames (spec section 2),
 *   - their CRC-3 (spec section 2, "CRC"),
 *   - one transaction = 64 clocks: the command, then 32 clocks of all-ones
 *     while the response comes back (spec sections 1 and 6).
 *
 * The bytes go through a Transport: the real one is /dev/spidevB.C (in
 * am13e230-avsbus.cpp), the simulated one is sim-device.hpp.
 */
#pragma once

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace avsbus {

// Cmd field, bits 29:28 (spec section 2)
enum Cmd : uint8_t { WRITE_COMMIT = 0, WRITE_HOLD = 1, RESERVED = 2, READ = 3 };

// CmdGroup 0 data types (spec section 3)
enum Type : uint8_t {
    VOLTAGE = 0x0,
    TRANSITION_RATE = 0x1,
    CURRENT = 0x2,
    TEMPERATURE = 0x3,
    VOLTAGE_RESET = 0x4,
    STATUS = 0xE,
    VERSION = 0xF,
};
// CmdGroup 1 (manufacturer) data types (spec section 5)
enum MfrType : uint8_t { MFR_VOUT = 0x0, MFR_DAC_CODE = 0x1 };

constexpr uint8_t BROADCAST = 0xF;  // Select value for "all rails" (writes only)

// SlaveAck (spec section 4.1)
enum Ack : uint8_t { ACK_OK = 0, ACK_NO_ACTION = 1, ACK_BAD_CRC = 2, ACK_INVALID = 3 };

// StatusResp bits (spec section 4.1)
constexpr uint8_t SR_VDONE = 0x10, SR_ALERT = 0x08, SR_AVSCONTROL = 0x04;

// Status word bits (spec section 4.2)
constexpr uint16_t ST_VDONE = 0x8000;        // live, not latched
constexpr uint16_t ST_IOUT_OC = 0x4000;      // always 0 on this target
constexpr uint16_t ST_VOUT_UV = 0x2000;      // readback > 15 mV below target after settling
constexpr uint16_t ST_OT = 0x1000;           // die temperature >= 110.0 C
constexpr uint16_t ST_POUT_OP = 0x0800;      // always 0 on this target
constexpr uint16_t ST_MFR_TEMP_NA = 0x0001;  // temperature sensor unavailable
constexpr uint16_t ST_MFR_CLAMPED = 0x0002;  // a VOLTAGE write was clamped
constexpr uint16_t ST_MFR_BUS_ERR = 0x0004;  // bad CRC, lost framing, FIFO under/overflow
constexpr uint16_t ST_MFR_VOUT_OOB = 0x0008; // readback outside +-15 mV after settling
constexpr uint16_t ST_LATCHED = 0x7FFF;      // every bit but VDone is write-1-to-clear

// CRC-3, polynomial x^3 + x + 1, initial value 0, MSB first, over bits 31:3.
// This is the reference code in the spec (IBM Hostboot avsCRCcalc).
inline uint8_t crc3(uint32_t frame)
{
    uint32_t crc = frame & 0xFFFFFFF8u, poly = 0xB0000000u, msb = 0x80000000u;
    while (crc & 0xFFFFFFF8u) {
        if (crc & msb)
            crc ^= poly;
        poly >>= 1;
        msb >>= 1;
    }
    return uint8_t(crc);
}

inline uint32_t withCrc(uint32_t frame)
{
    frame &= 0xFFFFFFF8u;
    return frame | crc3(frame);
}

inline bool crcOk(uint32_t frame) { return crc3(frame) == (frame & 7u); }

// Build a command frame (spec section 2, "Command").
// StartCode 01 | Cmd | CmdGroup | CmdDataType | Select | CmdData | CRC
inline uint32_t makeCommand(Cmd cmd, bool mfrGroup, uint8_t type, uint8_t select, uint16_t data)
{
    uint32_t f = (1u << 30) | (uint32_t(cmd & 3) << 28) | (uint32_t(mfrGroup) << 27) |
                 (uint32_t(type & 0xF) << 23) | (uint32_t(select & 0xF) << 19) | (uint32_t(data) << 3);
    return withCrc(f);
}

// A decoded response frame (spec section 2, "Response").
struct Response {
    uint32_t raw = 0;
    uint8_t ack = 0;     // SlaveAck, bits 31:30
    uint8_t status = 0;  // StatusResp, bits 28:24
    uint16_t data = 0;   // CmdData, bits 23:8
};

inline Response decodeResponse(uint32_t f)
{
    return Response{f, uint8_t(f >> 30), uint8_t((f >> 24) & 0x1F), uint16_t((f >> 8) & 0xFFFF)};
}

// The fixed parts of a response: bit 29 is 0 and bits 7:3 are 11111. A line
// that nobody drives (pulled high: all ones) or a stuck-low line (all zeros)
// fails this check, so "nothing connected" is told apart from a real answer.
inline bool responseShapeOk(uint32_t f) { return ((f >> 29) & 1u) == 0 && ((f >> 3) & 0x1Fu) == 0x1F; }

// Something went wrong on the wire: no answer, or a damaged frame.
struct WireError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// The device answered SlaveAck 11: it doesn't support the request.
struct InvalidRequest : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Moves bytes over the bus. One call = one full-duplex transfer: `len` bytes
// out on MData (tx), `len` bytes in from SData (rx), MSB first.
class Transport {
  public:
    virtual ~Transport() = default;
    virtual void transfer(const uint8_t* tx, uint8_t* rx, size_t len) = 0;
};

inline std::string hex32(uint32_t v)
{
    char b[12];
    std::snprintf(b, sizeof b, "%08X", v);
    return b;
}

// The host side of one rail.
class AvsBus {
  public:
    AvsBus(Transport& t, uint8_t rail) : t_(t), rail_(rail) {}

    uint8_t rail() const { return rail_; }
    int retries = 3;        // extra tries after a damaged or missing response
    unsigned crcErrors = 0; // damaged responses seen (each one retried)

    // One transaction (spec sections 1 and 6): send the 32-bit command, then
    // 32 clocks of all-ones (MData idle) during which the response arrives.
    // Returns the 32 bits read in those last 32 clocks.
    uint32_t transact(uint32_t command)
    {
        uint8_t tx[8] = {uint8_t(command >> 24), uint8_t(command >> 16), uint8_t(command >> 8), uint8_t(command),
                         0xFF, 0xFF, 0xFF, 0xFF};
        uint8_t rx[8] = {};
        t_.transfer(tx, rx, sizeof tx);
        return uint32_t(rx[4]) << 24 | uint32_t(rx[5]) << 16 | uint32_t(rx[6]) << 8 | rx[7];
    }

    // Send a command and return a checked response. Retries when the response
    // is missing or damaged. A bad CRC on the command also shows up here: this
    // target then does not run the command and inverts the response's CRC
    // (spec section 8), so retrying is always safe.
    Response request(uint32_t command)
    {
        std::string problem;
        for (int attempt = 0; attempt <= retries; attempt++) {
            uint32_t f = transact(command);
            if (!responseShapeOk(f)) {
                problem = (f == 0xFFFFFFFFu) ? "no response (SData stays high)"
                          : (f == 0)         ? "no response (SData stays low)"
                                             : "malformed response 0x" + hex32(f);
                continue;
            }
            if (!crcOk(f)) {
                crcErrors++;
                problem = "response CRC error (0x" + hex32(f) + ")";
                continue;
            }
            Response r = decodeResponse(f);
            if (r.ack == ACK_BAD_CRC) {  // never sent by this target, but handle it as AVSBus defines it
                problem = "device reported a command CRC error";
                continue;
            }
            if (r.ack == ACK_INVALID)
                throw InvalidRequest("device rejected command 0x" + hex32(command) + " (SlaveAck 11)");
            return r;
        }
        throw WireError(problem + " for command 0x" + hex32(command));
    }

    // Read a value. Returns false when the device answers "no action"
    // (SlaveAck 01: resource unavailable).
    bool read(bool mfrGroup, uint8_t type, uint16_t& value, uint8_t* statusResp = nullptr)
    {
        Response r = request(makeCommand(READ, mfrGroup, type, rail_, 0xFFFF));
        if (statusResp)
            *statusResp = r.status;
        value = r.data;
        return r.ack == ACK_OK;
    }

    // Write a value (CmdGroup 0). With hold = true the device stores it and
    // applies it at the next write-and-commit (spec section 3).
    void write(uint8_t type, uint16_t value, bool hold = false)
    {
        Response r = request(makeCommand(hold ? WRITE_HOLD : WRITE_COMMIT, false, type, rail_, value));
        if (r.ack != ACK_OK)
            throw InvalidRequest("device did not take the write (SlaveAck " + std::to_string(r.ack) + ")");
    }

  private:
    Transport& t_;
    uint8_t rail_;
};

// Units (spec sections 3 and 5)
inline double millivoltsToVolts(uint16_t mv) { return mv / 1000.0; }
inline double decicelsius(uint16_t raw) { return int16_t(raw) / 10.0; }  // signed, 0.1 C/LSB

} // namespace avsbus
