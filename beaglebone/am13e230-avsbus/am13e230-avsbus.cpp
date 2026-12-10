// SPDX-License-Identifier: Apache-2.0
/*
 * am13e230-avsbus: a user-space OpenBMC driver for the AM13E230 AVSBus target
 * (AVSBUS_INTERFACE.md): one voltage rail plus the chip's die temperature.
 *
 * It talks to the device through /dev/spidevB.C (the kernel's spidev
 * interface to the BeagleBone's SPI controller) and publishes two standard
 * OpenBMC sensors on the system D-Bus, the same way OpenBMC's own sensor
 * daemons (dbus-sensors) do:
 *
 *   /xyz/openbmc_project/sensors/voltage/<vout-name>       measured VOUT (MFR type 0), volts
 *     xyz.openbmc_project.Sensor.Value                    Value, Unit, MinValue, MaxValue
 *     xyz.openbmc_project.Sensor.Threshold.Warning        target +-15 mV, alarms from the status word
 *     xyz.openbmc_project.State.Decorator.Availability    Available
 *     xyz.openbmc_project.State.Decorator.OperationalStatus  Functional
 *     xyz.openbmc_project.Association.Definitions         ("chassis", "all_sensors", <chassis>)
 *     beaglebone.AM13E230.AVSRail                         the rail controls (not a standard
 *                                                         OpenBMC interface; see below)
 *
 *   /xyz/openbmc_project/sensors/temperature/<temp-name>  die temperature (type 3), C
 *     the same five standard interfaces; WarningHigh = the device's OT warning level
 *
 * beaglebone.AM13E230.AVSRail:
 *   TargetVoltage  d  read/write  VOLTAGE (type 0), volts. Writing it moves the rail.
 *   RiseRate       y  read/write  TRANSITION_RATE bits 15:8, mV/us (0 = step at once)
 *   FallRate       y  read/write  TRANSITION_RATE bits 7:0, mV/us
 *   VoltageDone    b              VDone: the target is reached and verified by readback
 *   DACCode        q              MFR type 1: the 12-bit DAC code driven now
 *   StatusWord     q              the last status word read (type E), before clearing
 *   ResetVoltage()                VOLTAGE_RESET (type 4): back to the power-up voltage
 *
 * Every poll: VOLTAGE, MFR VOUT, TEMPERATURE, STATUS, MFR DAC code and
 * TRANSITION_RATE, then the latched status bits seen are cleared (write 1 to
 * clear); the device sets them again while the condition lasts (spec 4.2).
 * Every response is checked (CRC, fixed bits); a bad one is retried.
 *
 * Usage: am13e230-avsbus [options]
 *   --device PATH        spidev device; default /dev/spidev0.0 (SPI0 on a BeagleBone)
 *   --speed-hz N         SPI clock; default 5000000 (the controller rounds down: 4.8 MHz)
 *   --rail N             the device's rail number (CONFIG_AVS_RAIL_SELECT); default 0
 *   --vout-name NAME     default AM13E230_VOUT
 *   --temp-name NAME     default AM13E230_Die
 *   --ot-warn C          the device's OT warning level (CONFIG_AVS_OT_WARN_DC); default 110
 *   --chassis PATH       inventory object to link the sensors to;
 *                        default /xyz/openbmc_project/inventory/system/chassis
 *   --interval-ms N      poll interval; default 1000
 *   --simulate           no hardware: talk to a software model of the device
 *   --sim-file F         with --simulate: the control file (see sim-device.hpp)
 */
#include "avsbus.hpp"
#include "sim-device.hpp"

#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <system_error>
#include <type_traits>

namespace {

constexpr const char* busName = "xyz.openbmc_project.AM13E230AVSBus";
constexpr const char* sensorsRoot = "/xyz/openbmc_project/sensors";
constexpr const char* railIface = "beaglebone.AM13E230.AVSRail";
constexpr const char* valueIface = "xyz.openbmc_project.Sensor.Value";
constexpr const char* warnIface = "xyz.openbmc_project.Sensor.Threshold.Warning";
constexpr const char* availIface = "xyz.openbmc_project.State.Decorator.Availability";
constexpr const char* opIface = "xyz.openbmc_project.State.Decorator.OperationalStatus";
constexpr const char* assocIface = "xyz.openbmc_project.Association.Definitions";

uint64_t monotonicUs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000u + uint64_t(ts.tv_nsec) / 1000u;
}

// ---------------------------------------------------------------------------
// The real transport: one full-duplex SPI transfer through /dev/spidevB.C.
// SPI mode 1 (CPOL 0, CPHA 1), MSB first, 8-bit words (spec section 1).
// Before each transfer the clock has been stopped for at least 2.5 ms, so
// the device re-aligns its 16-bit word boundary every time (spec section 1,
// "Idle gap"): a stray clock can then never damage more than one frame.
class SpidevTransport : public avsbus::Transport {
  public:
    SpidevTransport(const std::string& path, uint32_t speedHz) : speedHz_(speedHz)
    {
        fd_ = ::open(path.c_str(), O_RDWR);
        if (fd_ < 0)
            throw std::system_error(errno, std::generic_category(), "open " + path);
        uint8_t mode = SPI_MODE_1, bits = 8;
        if (::ioctl(fd_, SPI_IOC_WR_MODE, &mode) < 0)
            throw std::system_error(errno, std::generic_category(), "set SPI mode 1");
        if (::ioctl(fd_, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0)
            throw std::system_error(errno, std::generic_category(), "set 8 bits per word");
        if (::ioctl(fd_, SPI_IOC_WR_MAX_SPEED_HZ, &speedHz_) < 0)
            throw std::system_error(errno, std::generic_category(), "set SPI speed");
    }
    ~SpidevTransport() override { ::close(fd_); }

    void transfer(const uint8_t* tx, uint8_t* rx, size_t len) override
    {
        uint64_t since = monotonicUs() - lastEndUs_;
        if (since < gapUs)
            ::usleep(useconds_t(gapUs - since));
        spi_ioc_transfer t;
        std::memset(&t, 0, sizeof t);
        t.tx_buf = reinterpret_cast<uintptr_t>(tx);
        t.rx_buf = reinterpret_cast<uintptr_t>(rx);
        t.len = uint32_t(len);
        t.speed_hz = speedHz_;
        t.bits_per_word = 8;
        int r = ::ioctl(fd_, SPI_IOC_MESSAGE(1), &t);
        lastEndUs_ = monotonicUs();
        if (r < 0)
            throw std::system_error(errno, std::generic_category(), "SPI transfer");
    }

  private:
    static constexpr uint64_t gapUs = 2500;  // spec: >= 2 ms between bursts
    int fd_ = -1;
    uint32_t speedHz_;
    uint64_t lastEndUs_ = 0;
};

// ---------------------------------------------------------------------------
// One D-Bus sensor object: its published values.
struct SensorObj {
    sd_bus* bus = nullptr;
    std::string path, chassis;
    const char* unit = "";
    double minValue = 0, maxValue = 0;
    double value = NAN, warnHigh = NAN, warnLow = NAN;
    bool warnAlarmHigh = false, warnAlarmLow = false, available = false;

    template <typename T>
    static bool changed(T& field, T v)
    {
        bool same = (field == v) || (std::is_floating_point_v<T> && std::isnan(double(field)) && std::isnan(double(v)));
        field = v;
        return !same;
    }
    void emit(const char* iface, const char* prop)
    {
        if (bus)
            sd_bus_emit_properties_changed(bus, path.c_str(), iface, prop, nullptr);
    }
    void set(double v, double wh, double wl, bool ah, bool al, bool avail)
    {
        if (changed(value, v)) emit(valueIface, "Value");
        if (changed(warnHigh, wh)) emit(warnIface, "WarningHigh");
        if (changed(warnLow, wl)) emit(warnIface, "WarningLow");
        if (changed(warnAlarmHigh, ah)) emit(warnIface, "WarningAlarmHigh");
        if (changed(warnAlarmLow, al)) emit(warnIface, "WarningAlarmLow");
        if (changed(available, avail)) {
            emit(availIface, "Available");
            emit(opIface, "Functional");
        }
    }
};

// ---------------------------------------------------------------------------
// The rail: device state, polling, and the writable controls.
struct Rail {
    avsbus::AvsBus* avs = nullptr;
    sd_bus* bus = nullptr;
    SensorObj vout, temp;
    double otWarn = 110.0;

    // last values read
    uint16_t targetMv = 0, dacCode = 0, statusWord = 0;
    uint8_t rise = 0, fall = 0;
    bool vdone = false, known = false;
    bool identified = false;
    std::string lastError;  // log each problem once, not every second
    uint16_t lastEvents = 0;
    unsigned lastCrcErrors = 0;

    void emitRail(const char* prop)
    {
        if (bus)
            sd_bus_emit_properties_changed(bus, vout.path.c_str(), railIface, prop, nullptr);
    }

    void setProblem(const std::string& what)
    {
        if (what != lastError)
            std::printf("am13e230-avsbus: %s\n", what.c_str());
        lastError = what;
    }

    // Read the target and the transition rate, and publish them.
    void readSettings()
    {
        using namespace avsbus;
        uint16_t t, rate;
        uint8_t sr;
        avs->read(false, VOLTAGE, t, &sr);
        avs->read(false, TRANSITION_RATE, rate);
        bool first = !known;
        known = true;
        if (SensorObj::changed(targetMv, t) || first) emitRail("TargetVoltage");
        if (SensorObj::changed(rise, uint8_t(rate >> 8)) || first) emitRail("RiseRate");
        if (SensorObj::changed(fall, uint8_t(rate)) || first) emitRail("FallRate");
        if (SensorObj::changed(vdone, bool(sr & SR_VDONE)) || first) emitRail("VoltageDone");
    }

    // Start-up check: is there an AVSBus target on our rail?
    void identify()
    {
        using namespace avsbus;
        uint16_t version = 0xFFFF;
        avs->read(false, VERSION, version);
        readSettings();
        std::printf("am13e230-avsbus: found AVSBus target on rail %u: version %u%s, target %u mV, "
                    "transition rate %u/%u mV/us\n",
                    avs->rail(), version, version == 0 ? " (PMBus 1.3 Part III)" : "", targetMv, rise, fall);
        identified = true;
    }

    void poll()
    {
        using namespace avsbus;
        bool ok = false, voutOk = false, tempOk = false;
        uint16_t voutMv = 0, traw = 0, st = 0;
        try {
            if (!identified)
                identify();
            readSettings();
            voutOk = avs->read(true, MFR_VOUT, voutMv);
            tempOk = avs->read(false, TEMPERATURE, traw);
            avs->read(false, STATUS, st);
            uint16_t dac;
            if (avs->read(true, MFR_DAC_CODE, dac) && SensorObj::changed(dacCode, dac))
                emitRail("DACCode");
            if (st & ST_LATCHED)  // clear what we saw: still-present conditions are set again
                avs->write(STATUS, uint16_t(st & ST_LATCHED));
            ok = true;
        } catch (const std::exception& e) {
            identified = false;  // re-check the device when it answers again
            setProblem(e.what());
        }
        if (ok && !lastError.empty()) {
            std::printf("am13e230-avsbus: reading again\n");
            lastError.clear();
        }
        // One-off events (not conditions): log them when they appear.
        uint16_t events = ok ? uint16_t(st & (ST_MFR_CLAMPED | ST_MFR_BUS_ERR)) : 0;
        if ((events & ST_MFR_CLAMPED) && !(lastEvents & ST_MFR_CLAMPED))
            std::printf("am13e230-avsbus: device clamped a VOLTAGE write to its limits (now %u mV)\n", targetMv);
        if ((events & ST_MFR_BUS_ERR) && !(lastEvents & ST_MFR_BUS_ERR))
            std::printf("am13e230-avsbus: device saw a bus error (bad CRC, lost framing or FIFO problem)\n");
        lastEvents = events;
        if (avs->crcErrors != lastCrcErrors) {
            std::printf("am13e230-avsbus: %u damaged response(s) so far, each retried\n", avs->crcErrors);
            lastCrcErrors = avs->crcErrors;
        }
        if (ok && SensorObj::changed(statusWord, st))
            emitRail("StatusWord");

        // voltage: the measurement, with the device's +-15 mV band around the last known target
        double tv = known ? targetMv / 1000.0 : NAN;
        bool uv = ok && (st & ST_VOUT_UV);
        bool over = ok && (st & ST_MFR_VOUT_OOB) && !uv;  // outside the band, not below: above
        vout.set(ok && voutOk ? millivoltsToVolts(voutMv) : NAN, tv + 0.015, tv - 0.015, over, uv, ok && voutOk);
        // temperature
        bool tAvail = ok && tempOk;
        temp.set(tAvail ? decicelsius(traw) : NAN, otWarn, NAN, ok && (st & ST_OT), false, tAvail);
    }

    // The writable controls. Each re-reads what the device now holds.
    int setTarget(double volts, sd_bus_error* error)
    {
        if (!std::isfinite(volts) || volts < 0 || volts > 65.535)
            return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "out of range: %g V", volts);
        auto mv = uint16_t(std::lround(volts * 1000));
        try {
            avs->write(avsbus::VOLTAGE, mv);
            readSettings();
        } catch (const std::exception& e) {
            return sd_bus_error_setf(error, SD_BUS_ERROR_IO_ERROR, "%s", e.what());
        }
        if (targetMv != mv)
            std::printf("am13e230-avsbus: target %u mV asked, device holds %u mV (clamped)\n", mv, targetMv);
        else
            std::printf("am13e230-avsbus: target set to %u mV\n", mv);
        return 0;
    }

    int setRate(bool isRise, uint8_t v, sd_bus_error* error)
    {
        try {
            readSettings();
            uint8_t r = isRise ? v : rise, f = isRise ? fall : v;
            avs->write(avsbus::TRANSITION_RATE, uint16_t(r << 8 | f));
            readSettings();
        } catch (const std::exception& e) {
            return sd_bus_error_setf(error, SD_BUS_ERROR_IO_ERROR, "%s", e.what());
        }
        std::printf("am13e230-avsbus: transition rate set to %u/%u mV/us\n", rise, fall);
        return 0;
    }

    int resetVoltage(sd_bus_error* error)
    {
        try {
            avs->write(avsbus::VOLTAGE_RESET, 0);
            readSettings();
        } catch (const std::exception& e) {
            return sd_bus_error_setf(error, SD_BUS_ERROR_IO_ERROR, "%s", e.what());
        }
        std::printf("am13e230-avsbus: voltage reset to %u mV\n", targetMv);
        return 0;
    }
};

// ---------------------------------------------------------------------------
// D-Bus property handlers. For the sensor interfaces `userdata` is the SensorObj.
int getSensorProperty(sd_bus*, const char*, const char*, const char* property, sd_bus_message* reply,
                      void* userdata, sd_bus_error*)
{
    auto* s = static_cast<SensorObj*>(userdata);
    std::string p = property;
    if (p == "Value") return sd_bus_message_append(reply, "d", s->value);
    if (p == "Unit") return sd_bus_message_append(reply, "s", s->unit);
    if (p == "MinValue") return sd_bus_message_append(reply, "d", s->minValue);
    if (p == "MaxValue") return sd_bus_message_append(reply, "d", s->maxValue);
    if (p == "WarningHigh") return sd_bus_message_append(reply, "d", s->warnHigh);
    if (p == "WarningLow") return sd_bus_message_append(reply, "d", s->warnLow);
    if (p == "WarningAlarmHigh") return sd_bus_message_append(reply, "b", int(s->warnAlarmHigh));
    if (p == "WarningAlarmLow") return sd_bus_message_append(reply, "b", int(s->warnAlarmLow));
    if (p == "Available" || p == "Functional") return sd_bus_message_append(reply, "b", int(s->available));
    if (p == "Associations")  // one link: this sensor belongs to the chassis
        return sd_bus_message_append(reply, "a(sss)", 1, "chassis", "all_sensors", s->chassis.c_str());
    return -ENOENT;
}

int getRailProperty(sd_bus*, const char*, const char*, const char* property, sd_bus_message* reply, void* userdata,
                    sd_bus_error*)
{
    auto* r = static_cast<Rail*>(userdata);
    std::string p = property;
    if (p == "TargetVoltage") return sd_bus_message_append(reply, "d", r->known ? r->targetMv / 1000.0 : NAN);
    if (p == "RiseRate") return sd_bus_message_append(reply, "y", r->rise);
    if (p == "FallRate") return sd_bus_message_append(reply, "y", r->fall);
    if (p == "VoltageDone") return sd_bus_message_append(reply, "b", int(r->vdone));
    if (p == "DACCode") return sd_bus_message_append(reply, "q", r->dacCode);
    if (p == "StatusWord") return sd_bus_message_append(reply, "q", r->statusWord);
    return -ENOENT;
}

int setRailProperty(sd_bus*, const char*, const char*, const char* property, sd_bus_message* value,
                    void* userdata, sd_bus_error* error)
{
    auto* r = static_cast<Rail*>(userdata);
    std::string p = property;
    int rc;
    if (p == "TargetVoltage") {
        double v;
        if ((rc = sd_bus_message_read(value, "d", &v)) < 0)
            return rc;
        return r->setTarget(v, error);
    }
    uint8_t v;
    if ((rc = sd_bus_message_read(value, "y", &v)) < 0)
        return rc;
    return r->setRate(p == "RiseRate", v, error);
}

int methodResetVoltage(sd_bus_message* m, void* userdata, sd_bus_error* error)
{
    int r = static_cast<Rail*>(userdata)->resetVoltage(error);
    if (r < 0)
        return r;
    return sd_bus_reply_method_return(m, "");
}

#define RO(name, sig) SD_BUS_PROPERTY(name, sig, getSensorProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)
#define CONST(name, sig) SD_BUS_PROPERTY(name, sig, getSensorProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST)

const sd_bus_vtable valueVtable[] = {SD_BUS_VTABLE_START(0), RO("Value", "d"), CONST("Unit", "s"),
                                     CONST("MinValue", "d"), CONST("MaxValue", "d"), SD_BUS_VTABLE_END};
// The thresholds are what the device itself checks, so they're read-only here.
const sd_bus_vtable warningVtable[] = {SD_BUS_VTABLE_START(0), RO("WarningHigh", "d"), RO("WarningLow", "d"),
                                       RO("WarningAlarmHigh", "b"), RO("WarningAlarmLow", "b"), SD_BUS_VTABLE_END};
const sd_bus_vtable availabilityVtable[] = {SD_BUS_VTABLE_START(0), RO("Available", "b"), SD_BUS_VTABLE_END};
const sd_bus_vtable opStatusVtable[] = {SD_BUS_VTABLE_START(0), RO("Functional", "b"), SD_BUS_VTABLE_END};
const sd_bus_vtable associationVtable[] = {SD_BUS_VTABLE_START(0), CONST("Associations", "a(sss)"),
                                           SD_BUS_VTABLE_END};
const sd_bus_vtable railVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_WRITABLE_PROPERTY("TargetVoltage", "d", getRailProperty, setRailProperty, 0,
                             SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("RiseRate", "y", getRailProperty, setRailProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("FallRate", "y", getRailProperty, setRailProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("VoltageDone", "b", getRailProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("DACCode", "q", getRailProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("StatusWord", "q", getRailProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_METHOD("ResetVoltage", "", "", methodResetVoltage, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};

void check(int r, const char* what)
{
    if (r < 0)
        throw std::system_error(-r, std::generic_category(), what);
}

void addSensorObject(sd_bus* bus, SensorObj& s)
{
    const char* p = s.path.c_str();
    check(sd_bus_add_object_vtable(bus, nullptr, p, valueIface, valueVtable, &s), "Value");
    check(sd_bus_add_object_vtable(bus, nullptr, p, warnIface, warningVtable, &s), "Warning");
    check(sd_bus_add_object_vtable(bus, nullptr, p, availIface, availabilityVtable, &s), "Availability");
    check(sd_bus_add_object_vtable(bus, nullptr, p, opIface, opStatusVtable, &s), "OperationalStatus");
    check(sd_bus_add_object_vtable(bus, nullptr, p, assocIface, associationVtable, &s), "Associations");
}

uint64_t intervalUs = 1000 * 1000;

int onTimer(sd_event_source* src, uint64_t now, void* userdata)
{
    static_cast<Rail*>(userdata)->poll();
    // A time event fires once and is then switched off: give it the next
    // time and switch it on again.
    sd_event_source_set_time(src, now + intervalUs);
    sd_event_source_set_enabled(src, SD_EVENT_ONESHOT);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    std::string device = "/dev/spidev0.0";
    uint32_t speedHz = 5000000;
    unsigned rail = 0;
    std::string voutName = "AM13E230_VOUT", tempName = "AM13E230_Die";
    std::string chassis = "/xyz/openbmc_project/inventory/system/chassis";
    double otWarn = 110.0;
    bool simulate = false;
    std::string simFile;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value after %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--device") device = next();
        else if (a == "--speed-hz") speedHz = uint32_t(std::stoul(next()));
        else if (a == "--rail") rail = unsigned(std::stoul(next()));
        else if (a == "--vout-name") voutName = next();
        else if (a == "--temp-name") tempName = next();
        else if (a == "--ot-warn") otWarn = std::stod(next());
        else if (a == "--chassis") chassis = next();
        else if (a == "--interval-ms") intervalUs = std::stoull(next()) * 1000;
        else if (a == "--simulate") simulate = true;
        else if (a == "--sim-file") simFile = next();
        else {
            std::fprintf(stderr, "usage: am13e230-avsbus [--device /dev/spidevB.C] [--speed-hz N] [--rail N] "
                                 "[--vout-name NAME] [--temp-name NAME] [--ot-warn C] [--chassis PATH] "
                                 "[--interval-ms N] [--simulate [--sim-file F]]\n");
            return 2;
        }
    }
    if (rail > 14) {
        std::fprintf(stderr, "am13e230-avsbus: --rail must be 0-14\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // one log line at a time, also under systemd

    sd_event* event = nullptr;
    sd_bus* bus = nullptr;
    int result = 0;
    try {
        std::unique_ptr<avsbus::Transport> transport;
        if (simulate) {
            auto sim = std::make_unique<avsbus::SimTransport>(uint8_t(rail));
            sim->controlFile = simFile;
            transport = std::move(sim);
        } else {
            transport = std::make_unique<SpidevTransport>(device, speedHz);
        }
        avsbus::AvsBus avs(*transport, uint8_t(rail));

        check(sd_event_default(&event), "sd_event_default");
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGTERM);
        sigaddset(&mask, SIGINT);
        sigprocmask(SIG_BLOCK, &mask, nullptr);
        check(sd_event_add_signal(event, nullptr, SIGTERM, nullptr, nullptr), "SIGTERM");
        check(sd_event_add_signal(event, nullptr, SIGINT, nullptr, nullptr), "SIGINT");
        check(sd_bus_open_system(&bus), "connect to system D-Bus");

        Rail r;
        r.avs = &avs;
        r.otWarn = otWarn;
        r.vout.path = std::string(sensorsRoot) + "/voltage/" + voutName;
        r.vout.unit = "xyz.openbmc_project.Sensor.Value.Unit.Volts";
        r.vout.minValue = 0.0, r.vout.maxValue = 3.3;  // the ADC's range
        r.temp.path = std::string(sensorsRoot) + "/temperature/" + tempName;
        r.temp.unit = "xyz.openbmc_project.Sensor.Value.Unit.DegreesC";
        r.temp.minValue = -40.0, r.temp.maxValue = 150.0;
        r.vout.chassis = r.temp.chassis = chassis;
        r.poll();  // first reading before the objects appear, so they start with real values
        r.bus = r.vout.bus = r.temp.bus = bus;  // from now on, changes are announced

        // bmcweb reads sensor values with GetManagedObjects on /xyz/openbmc_project/sensors.
        check(sd_bus_add_object_manager(bus, nullptr, sensorsRoot), "object manager");
        addSensorObject(bus, r.vout);
        check(sd_bus_add_object_vtable(bus, nullptr, r.vout.path.c_str(), railIface, railVtable, &r), "AVSRail");
        addSensorObject(bus, r.temp);
        check(sd_bus_emit_object_added(bus, r.vout.path.c_str()), "object added");
        check(sd_bus_emit_object_added(bus, r.temp.path.c_str()), "object added");
        check(sd_bus_request_name(bus, busName, 0), "request bus name");
        check(sd_bus_attach_event(bus, event, SD_EVENT_PRIORITY_NORMAL), "attach bus");

        uint64_t now;
        sd_event_now(event, CLOCK_MONOTONIC, &now);
        check(sd_event_add_time(event, nullptr, CLOCK_MONOTONIC, now + intervalUs, 0, onTimer, &r), "timer");

        std::string where = simulate ? std::string("simulated device") : device;
        std::printf("am13e230-avsbus: serving %s and %s as %s (%s, rail %u)\n", r.vout.path.c_str(),
                    r.temp.path.c_str(), busName, where.c_str(), rail);
        check(sd_event_loop(event), "event loop");  // until SIGTERM/SIGINT
        std::printf("am13e230-avsbus: stopping\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "am13e230-avsbus: error: %s\n", e.what());
        result = 1;
    }
    sd_bus_flush_close_unref(bus);
    sd_event_unref(event);
    return result;
}
