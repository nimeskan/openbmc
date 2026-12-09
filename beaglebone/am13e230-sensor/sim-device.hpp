// SPDX-License-Identifier: Apache-2.0
/*
 * sim-device.hpp: a software model of the AM13E230 temperature sensor
 * firmware, written from PMBUS_INTERFACE.md sections 2-5. It answers the same
 * transactions with the same bytes (PEC included), latches status bits the
 * same way and reports errors through STATUS_CML.
 *
 * Used by the unit tests, and by `am13e230-sensor --simulate` so the OpenBMC
 * side (D-Bus, Redfish, web UI) can be tried without the real board.
 * A control file (--sim-temp-file) sets the temperature, to trigger the
 * warning and fault limits on demand. It can also hold the word "absent"
 * (the device stops answering, as if unplugged) or "fault" (the device
 * reports a failed measurement).
 */
#pragma once

#include "pmbus.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <fstream>
#include <system_error>

namespace pmbus {

class SimTransport : public Transport {
  public:
    explicit SimTransport(uint8_t addr = 0x4C) : addr_(addr) { sample(); }

    double baseTemperature = 25.0;  // C, used when no temperature file is set
    std::string tempFile;           // if set and readable, its number is the temperature
    bool sensorBroken = false;      // simulate a failed measurement (sensor fault)

    void transfer(uint8_t addr, const std::vector<uint8_t>& wr, uint8_t* rd, size_t rdLen) override
    {
        std::string ctl = control();
        if (addr != addr_ || wr.empty() || ctl == "absent")  // nobody answers: address NACK
            throw std::system_error(EREMOTEIO, std::generic_category(), "simulated NACK");
        if (!tempFile.empty())
            sensorBroken = (ctl == "fault");
        sample();
        uint8_t cmd = wr[0];
        if (rdLen == 0)
            doWrite(cmd, std::vector<uint8_t>(wr.begin() + 1, wr.end()));
        else
            doRead(cmd, wr.size() > 1, rd, rdLen);
    }

  private:
    // ---- the device's registers ----
    uint8_t addr_;
    uint16_t temp_ = 0;          // READ_TEMPERATURE_1, LINEAR11
    bool everGood_ = false;
    bool fault_ = false;         // sensor fault latch (STATUS_BYTE bit 0)
    uint8_t st_ = 0;             // STATUS_TEMPERATURE
    uint8_t cml_ = 0;            // STATUS_CML
    uint8_t wp_ = 0;             // WRITE_PROTECT
    uint16_t otFault_ = 0xF1F4, otWarn_ = 0xF1B8, utWarn_ = 0xF774, utFault_ = 0xF760;
    std::chrono::steady_clock::time_point last_{};

    // The first word of the control file, or "" if there is none.
    std::string control() const
    {
        std::string w;
        if (!tempFile.empty()) {
            std::ifstream f(tempFile);
            f >> w;
        }
        return w;
    }

    double temperatureNow() const
    {
        try {
            std::string w = control();
            if (!w.empty())
                return std::stod(w);
        } catch (const std::exception&) {
        }
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return baseTemperature + 0.5 * std::sin(t / 20.0);  // a little movement, like a real die
    }

    // A new sample every 100 ms (CONFIG_TEMP_SENSOR_SAMPLE_PERIOD_MS), then the limit check.
    void sample(bool force = false)
    {
        auto now = std::chrono::steady_clock::now();
        if (!force && now - last_ < std::chrono::milliseconds(100))
            return;
        last_ = now;
        if (sensorBroken) {
            fault_ = true;  // keep the last good value; 0 C if never good
            if (!everGood_)
                temp_ = doubleToLinear11(0);
            return;
        }
        temp_ = doubleToLinear11(temperatureNow());
        everGood_ = true;
        checkLimits();
    }

    void checkLimits()
    {
        if (fault_)  // limit checks pause until a good reading after CLEAR_FAULTS
            return;
        double t = linear11ToDouble(temp_);
        if (t >= linear11ToDouble(otFault_)) st_ |= ST_OT_FAULT;
        if (t >= linear11ToDouble(otWarn_)) st_ |= ST_OT_WARNING;
        if (t <= linear11ToDouble(utWarn_)) st_ |= ST_UT_WARNING;
        if (t <= linear11ToDouble(utFault_)) st_ |= ST_UT_FAULT;
    }

    uint8_t statusByte() const
    {
        return uint8_t((st_ ? 0x04 : 0) | (cml_ ? 0x02 : 0) | (fault_ ? 0x01 : 0));
    }

    // Number of data bytes a writable command takes; -1 = not writable, -2 = unknown.
    static int writeLen(uint8_t cmd)
    {
        switch (cmd) {
        case CLEAR_FAULTS: return 0;
        case WRITE_PROTECT: case STATUS_TEMPERATURE: case STATUS_CML: return 1;
        case OT_FAULT_LIMIT: case OT_WARN_LIMIT: case UT_WARN_LIMIT: case UT_FAULT_LIMIT: return 2;
        case CAPABILITY: case STATUS_BYTE: case STATUS_WORD: case READ_TEMPERATURE_1:
        case PMBUS_REVISION: case MFR_ID: case MFR_MODEL: case MFR_REVISION: return -1;
        default: return -2;
        }
    }

    void doWrite(uint8_t cmd, std::vector<uint8_t> data)
    {
        int len = writeLen(cmd);
        if (len < 0) {  // unknown command, or a read-only one: ACKed, flagged, ignored
            cml_ |= 0x80;
            return;
        }
        if (int(data.size()) == len + 1) {  // one byte more = a PEC byte
            std::vector<uint8_t> forPec{uint8_t(addr_ << 1), cmd};
            forPec.insert(forPec.end(), data.begin(), data.end() - 1);
            if (crc8(forPec) != data.back()) {
                cml_ |= 0x20;
                return;
            }
            data.pop_back();
        } else if (int(data.size()) != len) {
            cml_ |= 0x40;
            return;
        }
        uint16_t word = data.size() == 2 ? uint16_t(data[0] | (data[1] << 8)) : 0;
        switch (cmd) {
        case CLEAR_FAULTS:
            st_ = 0;
            cml_ = 0;
            fault_ = false;
            sample(true);  // checks the limits again at once
            checkLimits();
            break;
        case WRITE_PROTECT:
            if (data[0] == 0x00 || data[0] == 0x20 || data[0] == 0x40 || data[0] == 0x80)
                wp_ = data[0];
            else
                cml_ |= 0x40;
            break;
        case STATUS_TEMPERATURE: st_ &= uint8_t(~data[0]); break;  // write 1 to clear
        case STATUS_CML: cml_ &= uint8_t(~data[0]); break;
        default:  // the four limits
            if (wp_ != 0) {
                cml_ |= 0x80;
                break;
            }
            if (cmd == OT_FAULT_LIMIT) otFault_ = word;
            if (cmd == OT_WARN_LIMIT) otWarn_ = word;
            if (cmd == UT_WARN_LIMIT) utWarn_ = word;
            if (cmd == UT_FAULT_LIMIT) utFault_ = word;
        }
    }

    void doRead(uint8_t cmd, bool dataBeforeRead, uint8_t* rd, size_t rdLen)
    {
        std::vector<uint8_t> d;
        bool known = true;
        auto word = [&](uint16_t w) { d = {uint8_t(w & 0xFF), uint8_t(w >> 8)}; };
        auto block = [&](const std::string& s) {
            d = {uint8_t(s.size())};
            d.insert(d.end(), s.begin(), s.end());
        };
        if (dataBeforeRead) {  // a Process Call: not supported
            cml_ |= 0x40;
            known = false;
        } else {
            switch (cmd) {
            case WRITE_PROTECT: d = {wp_}; break;
            case CAPABILITY: d = {0xA0}; break;
            case OT_FAULT_LIMIT: word(otFault_); break;
            case OT_WARN_LIMIT: word(otWarn_); break;
            case UT_WARN_LIMIT: word(utWarn_); break;
            case UT_FAULT_LIMIT: word(utFault_); break;
            case STATUS_BYTE: d = {statusByte()}; break;
            case STATUS_WORD: word(uint16_t(statusByte() | (fault_ ? 0x0100 : 0))); break;
            case STATUS_TEMPERATURE: d = {st_}; break;
            case STATUS_CML: d = {cml_}; break;
            case READ_TEMPERATURE_1: word(temp_); break;
            case PMBUS_REVISION: d = {0x22}; break;
            case MFR_ID: block("TI"); break;
            case MFR_MODEL: block("AM13E230-TEMP"); break;
            case MFR_REVISION: block("1.0"); break;
            default:  // unknown or write-only (CLEAR_FAULTS)
                cml_ |= 0x80;
                known = false;
            }
        }
        std::memset(rd, 0xFF, rdLen);  // bytes past the data and PEC read as FF
        if (!known)
            return;
        std::vector<uint8_t> forPec{uint8_t(addr_ << 1), cmd, uint8_t((addr_ << 1) | 1)};
        forPec.insert(forPec.end(), d.begin(), d.end());
        d.push_back(crc8(forPec));  // the device always sends the PEC byte
        std::memcpy(rd, d.data(), std::min(rdLen, d.size()));
    }
};

} // namespace pmbus
