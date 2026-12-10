// SPDX-License-Identifier: Apache-2.0
/*
 * sim-device.hpp: a software model of the am13e230_avsbus firmware, written
 * from AVSBUS_INTERFACE.md sections 2-8. It answers the same frames with the
 * same bits: SlaveAck, StatusResp sampled before the command runs, the
 * voltage ramp and the 8 ms settling before VDone, latched status bits with
 * write-1-to-clear, write-and-hold, clamping, and the inverted response CRC
 * after a damaged command.
 *
 * Used by the unit tests, and by `am13e230-avsbus --simulate` so the OpenBMC
 * side (D-Bus, Redfish, web UI) can be tried without the real board.
 *
 * A control file (--sim-file) changes the simulated conditions. It holds
 * words separated by spaces, read again on every transaction:
 *   temp=31.4     die temperature in C (110 or more raises the OT warning)
 *   temp=none     temperature sensor unavailable (SlaveAck 01, MFR bit 0)
 *   offset=2      readback error in mV: measured VOUT = output + offset.
 *                 More than 15 mV away from the target raises the warnings.
 *   absent        the device stops answering (SData stays high)
 * A bare number is read as temp=<number>.
 */
#pragma once

#include "avsbus.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace avsbus {

class SimTransport : public Transport {
  public:
    explicit SimTransport(uint8_t rail = 0) : rail_(rail) {}

    std::string controlFile;  // empty: keep the defaults below

    // Simulated conditions (also set by the control file)
    int tempDeciC = 314;      // 31.4 C, as in spec section 7
    bool tempAvailable = true;
    int offsetMv = 2;         // readback 1002 mV at a 1000 mV target, as in spec section 7
    bool present = true;

    // Time: real time by default; the tests drive it by hand.
    bool manualTime = false;
    uint64_t manualUs = 0;

    void transfer(const uint8_t* tx, uint8_t* rx, size_t len) override
    {
        readControlFile();
        advance(nowUs());
        // The bus is a stream of 32-bit slots. In each slot the device sends
        // the response to the previous command (or all-ones) while it receives
        // the next command (or all-ones = MData idle). Spec section 6.
        uint32_t pending = 0xFFFFFFFFu;
        for (size_t i = 0; i + 4 <= len; i += 4) {
            uint32_t in = uint32_t(tx[i]) << 24 | uint32_t(tx[i + 1]) << 16 | uint32_t(tx[i + 2]) << 8 | tx[i + 3];
            uint32_t out = present ? pending : 0xFFFFFFFFu;
            rx[i] = uint8_t(out >> 24), rx[i + 1] = uint8_t(out >> 16), rx[i + 2] = uint8_t(out >> 8),
            rx[i + 3] = uint8_t(out);
            pending = 0xFFFFFFFFu;
            if (present && in != 0xFFFFFFFFu)
                pending = handle(in);
        }
        for (size_t i = len - len % 4; i < len; i++)
            rx[i] = 0xFF;
        // When the clock stops, an unsent response is lost.
    }

    // For the tests: the device's internal state
    uint16_t target() const { return targetMv_; }
    double output() const { return outputMv_; }
    uint16_t latched() const { return latched_; }
    bool vdone() const { return vdone_; }

  private:
    static constexpr uint16_t powerUpMv = 1000, vminMv = 100, vmaxMv = 3000;  // spec section 3
    static constexpr int otWarnDeciC = 1100;                                  // CONFIG_AVS_OT_WARN_DC
    static constexpr int bandMv = 15;                                         // VDone / warning band
    static constexpr uint64_t settleUs = 8000;                                // 8 readback samples

    uint8_t rail_;
    uint16_t targetMv_ = powerUpMv;
    double outputMv_ = powerUpMv;
    uint8_t rise_ = 10, fall_ = 10;  // mV/us, spec section 3 default
    bool vdone_ = true;              // spec section 7 starts with the target verified
    bool settling_ = false;
    uint64_t settleEndUs_ = 0;
    uint64_t lastUs_ = 0;
    bool started_ = false;
    uint16_t latched_ = 0;
    // write-and-hold storage
    bool heldVoltage_ = false, heldRate_ = false, heldReset_ = false;
    uint16_t heldVoltageMv_ = 0, heldRateRaw_ = 0;

    uint64_t nowUs() const
    {
        if (manualTime)
            return manualUs;
        using namespace std::chrono;
        return uint64_t(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
    }

    void readControlFile()
    {
        if (controlFile.empty())
            return;
        std::ifstream f(controlFile);
        if (!f)
            return;
        present = true;
        std::string w;
        while (f >> w) {
            if (w == "absent")
                present = false;
            else if (w == "temp=none")
                tempAvailable = false;
            else if (w.rfind("temp=", 0) == 0)
                tempAvailable = true, tempDeciC = int(std::lround(std::atof(w.c_str() + 5) * 10));
            else if (w.rfind("offset=", 0) == 0)
                offsetMv = std::atoi(w.c_str() + 7);
            else if (!w.empty() && (std::isdigit(static_cast<unsigned char>(w[0])) || w[0] == '-'))
                tempAvailable = true, tempDeciC = int(std::lround(std::atof(w.c_str()) * 10));
        }
    }

    int readbackMv() const { return int(std::lround(outputMv_)) + offsetMv; }

    // Run the firmware's background work up to time `now`: the ramp (spec
    // section 3), the settling check, and the temperature check.
    void advance(uint64_t now)
    {
        if (!started_)
            lastUs_ = now, started_ = true;
        uint64_t dt = now > lastUs_ ? now - lastUs_ : 0;
        lastUs_ = now;
        if (outputMv_ != targetMv_) {
            uint8_t rate = targetMv_ > outputMv_ ? rise_ : fall_;
            double step = rate == 0 ? 1e9 : double(rate) * double(dt);  // rate 0 = step at once
            double left = std::fabs(targetMv_ - outputMv_);
            if (left <= step) {
                // the ramp ended part-way through dt: settling starts from then
                uint64_t endUs = rate == 0 ? now - dt : now - dt + uint64_t(std::ceil(left / rate));
                outputMv_ = targetMv_;
                settling_ = true;
                settleEndUs_ = endUs + settleUs;
            } else {
                outputMv_ += targetMv_ > outputMv_ ? step : -step;
            }
        }
        if (settling_ && now >= settleEndUs_)
            settling_ = false;
        if (outputMv_ == targetMv_ && !settling_) {
            int err = readbackMv() - targetMv_;
            vdone_ = std::abs(err) <= bandMv;
            if (!vdone_)
                latched_ |= ST_MFR_VOUT_OOB;
            if (err < -bandMv)
                latched_ |= ST_VOUT_UV;
        }
        if (!tempAvailable)
            latched_ |= ST_MFR_TEMP_NA;
        else if (tempDeciC >= otWarnDeciC)
            latched_ |= ST_OT;
    }

    uint8_t statusResp() const
    {
        return uint8_t((vdone_ ? SR_VDONE : 0) | (latched_ ? SR_ALERT : 0) | SR_AVSCONTROL);
    }

    void setTarget(uint16_t mv)
    {
        uint16_t v = mv < vminMv ? vminMv : mv > vmaxMv ? vmaxMv : mv;
        if (v != mv)
            latched_ |= ST_MFR_CLAMPED;
        targetMv_ = v;
        vdone_ = false;
        settling_ = false;
        if (outputMv_ == targetMv_) {  // no ramp: just the settling time
            settling_ = true;
            settleEndUs_ = lastUs_ + settleUs;
        }
    }

    void applyHeld()
    {
        if (heldRate_)
            rise_ = uint8_t(heldRateRaw_ >> 8), fall_ = uint8_t(heldRateRaw_);
        if (heldReset_)
            setTarget(powerUpMv);
        if (heldVoltage_)
            setTarget(heldVoltageMv_);
        heldVoltage_ = heldRate_ = heldReset_ = false;
    }

    static uint32_t response(uint8_t ack, uint8_t sr, uint16_t data)
    {
        return withCrc(uint32_t(ack & 3) << 30 | uint32_t(sr & 0x1F) << 24 | uint32_t(data) << 8 | 0x1Fu << 3);
    }

    // One command frame in, one response frame out (spec sections 2-5, 8).
    uint32_t handle(uint32_t f)
    {
        uint8_t sr = statusResp();  // sampled before the command runs (spec section 4.1)
        if ((f >> 30) != 1) {       // no start code: framing lost
            latched_ |= ST_MFR_BUS_ERR;
            return 0xFFFFFFFFu;
        }
        bool good = crcOk(f);
        if (!good)
            latched_ |= ST_MFR_BUS_ERR;
        uint8_t cmd = (f >> 28) & 3, type = (f >> 23) & 0xF, sel = (f >> 19) & 0xF;
        bool mfr = (f >> 27) & 1;
        uint16_t data = (f >> 3) & 0xFFFF;
        bool isRead = cmd == READ;

        uint8_t ack = ACK_OK;
        uint16_t out = 0xFFFF;
        if (cmd == RESERVED || (sel != rail_ && sel != BROADCAST) || (sel == BROADCAST && isRead)) {
            ack = ACK_INVALID;
        } else if (mfr) {
            if (!isRead)
                ack = ACK_INVALID;
            else if (type == MFR_VOUT)
                out = uint16_t(std::max(0, readbackMv()));
            else if (type == MFR_DAC_CODE)
                out = uint16_t(std::lround(std::min(3300.0, std::max(0.0, outputMv_)) * 4095.0 / 3300.0));
            else
                ack = ACK_INVALID;
        } else if (isRead) {
            switch (type) {
            case VOLTAGE: out = targetMv_; break;
            case TRANSITION_RATE: out = uint16_t(rise_ << 8 | fall_); break;
            case CURRENT: ack = ACK_NO_ACTION; break;
            case TEMPERATURE:
                if (tempAvailable)
                    out = uint16_t(int16_t(tempDeciC));
                else
                    ack = ACK_NO_ACTION;
                break;
            case STATUS: out = uint16_t((vdone_ ? ST_VDONE : 0) | latched_); break;
            case VERSION: out = 0x0000; break;
            default: ack = ACK_INVALID; break;  // VOLTAGE_RESET is write-only; 5-D invalid
            }
        } else {  // a write
            bool hold = cmd == WRITE_HOLD;
            switch (type) {
            case VOLTAGE:
            case TRANSITION_RATE:
            case VOLTAGE_RESET:
                if (!good)
                    break;
                if (hold) {
                    if (type == VOLTAGE) heldVoltage_ = true, heldVoltageMv_ = data;
                    if (type == TRANSITION_RATE) heldRate_ = true, heldRateRaw_ = data;
                    if (type == VOLTAGE_RESET) heldReset_ = true;
                } else {
                    applyHeld();  // held values first, then this write (spec section 3)
                    if (type == VOLTAGE) setTarget(data);
                    if (type == TRANSITION_RATE) rise_ = uint8_t(data >> 8), fall_ = uint8_t(data);
                    if (type == VOLTAGE_RESET) setTarget(powerUpMv);
                }
                break;
            case STATUS:
                if (good)
                    latched_ &= uint16_t(~(data & ST_LATCHED));  // write 1 to clear; VDone can't be cleared
                break;
            default: ack = ACK_INVALID; break;
            }
        }
        uint32_t r = response(ack, sr, out);
        return good ? r : (r ^ 7u);  // damaged command: not run, response CRC inverted (spec section 8)
    }
};

} // namespace avsbus
