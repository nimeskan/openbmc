// SPDX-License-Identifier: Apache-2.0
/*
 * am13e230-sensor: a user-space OpenBMC sensor driver for the AM13E230 PMBus
 * temperature sensor (PMBUS_INTERFACE.md).
 *
 * It talks to the device through /dev/i2c-N (the kernel's i2c-dev
 * interface) and publishes one standard OpenBMC temperature sensor on the
 * system D-Bus, the same way OpenBMC's own sensor daemons (dbus-sensors) do:
 *
 *   /xyz/openbmc_project/sensors/temperature/<name>
 *     xyz.openbmc_project.Sensor.Value                    Value, Unit, MinValue, MaxValue
 *     xyz.openbmc_project.Sensor.Threshold.Warning        WarningHigh/Low (+ alarms)
 *     xyz.openbmc_project.Sensor.Threshold.Critical       CriticalHigh/Low (+ alarms)
 *     xyz.openbmc_project.State.Decorator.Availability    Available
 *     xyz.openbmc_project.State.Decorator.OperationalStatus  Functional
 *     xyz.openbmc_project.Association.Definitions         ("chassis", "all_sensors", <chassis>)
 *
 * The thresholds are the device's own limits: warning = OT_WARN/UT_WARN,
 * critical = OT_FAULT/UT_FAULT. The alarms are the device's
 * STATUS_TEMPERATURE bits. Setting a threshold on D-Bus writes the limit to
 * the device (and fails if the device refuses it).
 *
 * Every poll (spec section 8): STATUS_WORD, then STATUS_CML / STATUS_TEMPERATURE
 * if flagged, the four limits, and READ_TEMPERATURE_1. Every transfer is
 * checked with PEC.
 *
 * Usage: am13e230-sensor [options]
 *   --bus N              I2C bus number (/dev/i2c-N); default 2 (P9_19/P9_20 on a BeagleBone)
 *   --address 0xNN       7-bit address; default 0x4c
 *   --name NAME          D-Bus sensor name; default AM13E230_Temp
 *   --chassis PATH       inventory object to link the sensor to;
 *                        default /xyz/openbmc_project/inventory/system/chassis
 *   --interval-ms N      poll interval; default 1000 (the device samples every 100 ms)
 *   --simulate           no hardware: talk to a software model of the device
 *   --sim-temp-file F    with --simulate: read the temperature (C) from file F, or the
 *                        word "absent" (device unplugged) or "fault" (sensor fault)
 */
#include "pmbus.hpp"
#include "sim-device.hpp"

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <type_traits>

namespace {

constexpr const char* busName = "xyz.openbmc_project.AM13E230Sensor";
constexpr const char* sensorsRoot = "/xyz/openbmc_project/sensors";
constexpr const char* expectedModel = "AM13E230-TEMP";

// ---------------------------------------------------------------------------
// The real transport: one I2C transaction through /dev/i2c-N (ioctl I2C_RDWR).
// A write and a read in the same call become "S addr+W ... Sr addr+R ... P":
// the repeated start the device needs (spec section 2).
class I2cDevTransport : public pmbus::Transport {
  public:
    explicit I2cDevTransport(int bus)
    {
        std::string path = "/dev/i2c-" + std::to_string(bus);
        fd_ = ::open(path.c_str(), O_RDWR);
        if (fd_ < 0)
            throw std::system_error(errno, std::generic_category(), "open " + path);
    }
    ~I2cDevTransport() override { ::close(fd_); }

    void transfer(uint8_t addr, const std::vector<uint8_t>& wr, uint8_t* rd, size_t rdLen) override
    {
        i2c_msg msgs[2];
        int n = 0;
        msgs[n++] = {addr, 0, uint16_t(wr.size()), const_cast<uint8_t*>(wr.data())};
        if (rdLen > 0)
            msgs[n++] = {addr, I2C_M_RD, uint16_t(rdLen), rd};
        i2c_rdwr_ioctl_data xfer{msgs, uint32_t(n)};
        if (::ioctl(fd_, I2C_RDWR, &xfer) < 0)  // EREMOTEIO = no ACK, ETIMEDOUT = bus stuck
            throw std::system_error(errno, std::generic_category(), "I2C transfer");
    }

  private:
    int fd_ = -1;
};

// ---------------------------------------------------------------------------
// The sensor: device state and the D-Bus properties built from it.
struct Sensor {
    sd_bus* bus = nullptr;
    std::string path, chassis;
    pmbus::PmbusDevice* dev = nullptr;

    double value = NAN;  // degrees C; NaN = no valid reading
    double warnHigh = NAN, warnLow = NAN, critHigh = NAN, critLow = NAN;
    bool warnAlarmHigh = false, warnAlarmLow = false, critAlarmHigh = false, critAlarmLow = false;
    bool available = false, functional = false;
    bool identified = false;
    std::string lastError;  // to log each problem once, not every second

    // Set a property and remember whether anything changed (for PropertiesChanged).
    template <typename T>
    static bool update(T& field, T v)
    {
        bool same = (field == v) || (std::is_floating_point_v<T> && std::isnan(double(field)) && std::isnan(double(v)));
        field = v;
        return !same;
    }

    void emit(const char* iface, const char* prop)
    {
        sd_bus_emit_properties_changed(bus, path.c_str(), iface, prop, nullptr);
    }

    void readLimits()
    {
        using namespace pmbus;
        if (update(critHigh, linear11ToDouble(dev->readWord(OT_FAULT_LIMIT))))
            emit("xyz.openbmc_project.Sensor.Threshold.Critical", "CriticalHigh");
        if (update(warnHigh, linear11ToDouble(dev->readWord(OT_WARN_LIMIT))))
            emit("xyz.openbmc_project.Sensor.Threshold.Warning", "WarningHigh");
        if (update(warnLow, linear11ToDouble(dev->readWord(UT_WARN_LIMIT))))
            emit("xyz.openbmc_project.Sensor.Threshold.Warning", "WarningLow");
        if (update(critLow, linear11ToDouble(dev->readWord(UT_FAULT_LIMIT))))
            emit("xyz.openbmc_project.Sensor.Threshold.Critical", "CriticalLow");
    }

    // Start-up check (spec section 8, step 1): is this really our device?
    void identify()
    {
        using namespace pmbus;
        std::string model = dev->readBlock(MFR_MODEL);
        std::string mfr = dev->readBlock(MFR_ID);
        std::string rev = dev->readBlock(MFR_REVISION);
        unsigned pmbusRev = dev->readByte(PMBUS_REVISION);
        std::printf("am13e230-sensor: found \"%s\" by \"%s\", firmware %s, PMBus revision 0x%02X\n",
                    model.c_str(), mfr.c_str(), rev.c_str(), pmbusRev);
        if (model != expectedModel)
            std::printf("am13e230-sensor: warning: MFR_MODEL is \"%s\", expected \"%s\"\n", model.c_str(),
                        expectedModel);
        identified = true;
    }

    // One poll (spec section 8, step 3).
    void poll()
    {
        using namespace pmbus;
        bool ok = false;
        double newValue = NAN;
        bool wah = false, wal = false, cah = false, cal = false;
        try {
            if (!identified)
                identify();
            uint16_t sw = dev->readWord(STATUS_WORD);
            if (sw & SW_CML) {  // a communication error was flagged: report and clear it
                uint8_t cml = dev->readByte(STATUS_CML);
                std::printf("am13e230-sensor: device reported STATUS_CML 0x%02X; clearing it\n", cml);
                dev->writeByte(STATUS_CML, cml);
            }
            uint8_t st = (sw & SW_TEMPERATURE) ? dev->readByte(STATUS_TEMPERATURE) : 0;
            wah = st & ST_OT_WARNING;
            cah = st & ST_OT_FAULT;
            wal = st & ST_UT_WARNING;
            cal = st & ST_UT_FAULT;
            if (st)  // write 1 to clear: the device sets the bit again within 100 ms if still true
                dev->writeByte(STATUS_TEMPERATURE, st);
            readLimits();  // also catches the device resetting its limits to defaults
            uint16_t raw = dev->readWord(READ_TEMPERATURE_1);
            if (sw & (SW_NONE_OF_THE_ABOVE | SW_UNKNOWN)) {
                // Sensor fault: the reading is stale (or 0 C). Retry: CLEAR_FAULTS
                // clears the latch, and the device sets it again if still failing.
                setProblem("the device reports a sensor fault (STATUS_WORD 0x" + hex(sw) + ")");
                dev->sendByte(CLEAR_FAULTS);
            } else {
                newValue = linear11ToDouble(raw);
                ok = true;
            }
        } catch (const std::exception& e) {
            identified = false;  // re-check the device when it answers again
            setProblem(e.what());
        }
        if (ok && !lastError.empty()) {
            std::printf("am13e230-sensor: reading again\n");
            lastError.clear();
        }
        if (update(value, newValue)) emit("xyz.openbmc_project.Sensor.Value", "Value");
        if (update(available, ok)) emit("xyz.openbmc_project.State.Decorator.Availability", "Available");
        if (update(functional, ok)) emit("xyz.openbmc_project.State.Decorator.OperationalStatus", "Functional");
        if (update(warnAlarmHigh, wah)) emit("xyz.openbmc_project.Sensor.Threshold.Warning", "WarningAlarmHigh");
        if (update(warnAlarmLow, wal)) emit("xyz.openbmc_project.Sensor.Threshold.Warning", "WarningAlarmLow");
        if (update(critAlarmHigh, cah)) emit("xyz.openbmc_project.Sensor.Threshold.Critical", "CriticalAlarmHigh");
        if (update(critAlarmLow, cal)) emit("xyz.openbmc_project.Sensor.Threshold.Critical", "CriticalAlarmLow");
    }

    void setProblem(const std::string& what)
    {
        if (what != lastError)
            std::printf("am13e230-sensor: %s\n", what.c_str());
        lastError = what;
    }

    static std::string hex(unsigned v)
    {
        char b[8];
        std::snprintf(b, sizeof b, "%04X", v);
        return b;
    }

    // A threshold set on D-Bus: write it to the device, check the device took it.
    int writeLimit(uint8_t cmd, double c, sd_bus_error* error)
    {
        using namespace pmbus;
        if (!std::isfinite(c) || c < -256.0 || c > 255.75)
            return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "out of range: %g C", c);
        try {
            dev->writeWord(cmd, doubleToLinear11(c));
            // The device ACKs everything; a refusal only shows in STATUS_CML (spec section 2).
            if (dev->readWord(STATUS_WORD) & SW_CML) {
                uint8_t cml = dev->readByte(STATUS_CML);
                dev->writeByte(STATUS_CML, cml);
                return sd_bus_error_setf(error, SD_BUS_ERROR_ACCESS_DENIED,
                                         "device refused the limit (STATUS_CML 0x%02X%s)", cml,
                                         (cml & 0x80) ? ": write-protected" : "");
            }
            readLimits();  // publish what the device now holds (rounded to 0.25 C)
        } catch (const std::exception& e) {
            return sd_bus_error_setf(error, SD_BUS_ERROR_IO_ERROR, "%s", e.what());
        }
        std::printf("am13e230-sensor: limit 0x%02X set to %.2f C\n", cmd, c);
        return 0;
    }
};

// ---------------------------------------------------------------------------
// D-Bus property handlers. `userdata` is the Sensor; the property name picks the field.
int getProperty(sd_bus*, const char*, const char*, const char* property, sd_bus_message* reply,
                void* userdata, sd_bus_error*)
{
    auto* s = static_cast<Sensor*>(userdata);
    std::string p = property;
    if (p == "Value") return sd_bus_message_append(reply, "d", s->value);
    if (p == "Unit") return sd_bus_message_append(reply, "s", "xyz.openbmc_project.Sensor.Value.Unit.DegreesC");
    if (p == "MinValue") return sd_bus_message_append(reply, "d", -256.0);  // LINEAR11 range, N = -2
    if (p == "MaxValue") return sd_bus_message_append(reply, "d", 255.75);
    if (p == "WarningHigh") return sd_bus_message_append(reply, "d", s->warnHigh);
    if (p == "WarningLow") return sd_bus_message_append(reply, "d", s->warnLow);
    if (p == "CriticalHigh") return sd_bus_message_append(reply, "d", s->critHigh);
    if (p == "CriticalLow") return sd_bus_message_append(reply, "d", s->critLow);
    if (p == "WarningAlarmHigh") return sd_bus_message_append(reply, "b", int(s->warnAlarmHigh));
    if (p == "WarningAlarmLow") return sd_bus_message_append(reply, "b", int(s->warnAlarmLow));
    if (p == "CriticalAlarmHigh") return sd_bus_message_append(reply, "b", int(s->critAlarmHigh));
    if (p == "CriticalAlarmLow") return sd_bus_message_append(reply, "b", int(s->critAlarmLow));
    if (p == "Available") return sd_bus_message_append(reply, "b", int(s->available));
    if (p == "Functional") return sd_bus_message_append(reply, "b", int(s->functional));
    if (p == "Associations")  // one link: this sensor belongs to the chassis
        return sd_bus_message_append(reply, "a(sss)", 1, "chassis", "all_sensors", s->chassis.c_str());
    return -ENOENT;
}

int setThreshold(sd_bus*, const char*, const char*, const char* property, sd_bus_message* value,
                 void* userdata, sd_bus_error* error)
{
    auto* s = static_cast<Sensor*>(userdata);
    double c;
    int r = sd_bus_message_read(value, "d", &c);
    if (r < 0)
        return r;
    std::string p = property;
    uint8_t cmd = p == "WarningHigh"    ? pmbus::OT_WARN_LIMIT
                  : p == "WarningLow"   ? pmbus::UT_WARN_LIMIT
                  : p == "CriticalHigh" ? pmbus::OT_FAULT_LIMIT
                                        : pmbus::UT_FAULT_LIMIT;
    return s->writeLimit(cmd, c, error);
}

#define RO(name, sig) SD_BUS_PROPERTY(name, sig, getProperty, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)
#define RW(name) \
    SD_BUS_WRITABLE_PROPERTY(name, "d", getProperty, setThreshold, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE)
#define CONST(name, sig) SD_BUS_PROPERTY(name, sig, getProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST)

const sd_bus_vtable valueVtable[] = {SD_BUS_VTABLE_START(0), RO("Value", "d"), CONST("Unit", "s"),
                                     CONST("MinValue", "d"), CONST("MaxValue", "d"), SD_BUS_VTABLE_END};
const sd_bus_vtable warningVtable[] = {SD_BUS_VTABLE_START(0), RW("WarningHigh"), RW("WarningLow"),
                                       RO("WarningAlarmHigh", "b"), RO("WarningAlarmLow", "b"),
                                       SD_BUS_VTABLE_END};
const sd_bus_vtable criticalVtable[] = {SD_BUS_VTABLE_START(0), RW("CriticalHigh"), RW("CriticalLow"),
                                        RO("CriticalAlarmHigh", "b"), RO("CriticalAlarmLow", "b"),
                                        SD_BUS_VTABLE_END};
const sd_bus_vtable availabilityVtable[] = {SD_BUS_VTABLE_START(0), RO("Available", "b"), SD_BUS_VTABLE_END};
const sd_bus_vtable opStatusVtable[] = {SD_BUS_VTABLE_START(0), RO("Functional", "b"), SD_BUS_VTABLE_END};
const sd_bus_vtable associationVtable[] = {SD_BUS_VTABLE_START(0), CONST("Associations", "a(sss)"),
                                           SD_BUS_VTABLE_END};

void check(int r, const char* what)
{
    if (r < 0)
        throw std::system_error(-r, std::generic_category(), what);
}

uint64_t intervalUs = 1000 * 1000;

int onTimer(sd_event_source* src, uint64_t now, void* userdata)
{
    static_cast<Sensor*>(userdata)->poll();
    // A time event fires once and is then switched off: give it the next
    // time and switch it on again.
    sd_event_source_set_time(src, now + intervalUs);
    sd_event_source_set_enabled(src, SD_EVENT_ONESHOT);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    int busNum = 2;
    unsigned addr = 0x4C;
    std::string name = "AM13E230_Temp";
    std::string chassis = "/xyz/openbmc_project/inventory/system/chassis";
    bool simulate = false;
    std::string simTempFile;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value after %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--bus") busNum = std::stoi(next());
        else if (a == "--address") addr = std::stoul(next(), nullptr, 0);
        else if (a == "--name") name = next();
        else if (a == "--chassis") chassis = next();
        else if (a == "--interval-ms") intervalUs = std::stoull(next()) * 1000;
        else if (a == "--simulate") simulate = true;
        else if (a == "--sim-temp-file") simTempFile = next();
        else {
            std::fprintf(stderr, "usage: am13e230-sensor [--bus N] [--address 0xNN] [--name NAME] "
                                 "[--chassis PATH] [--interval-ms N] [--simulate [--sim-temp-file F]]\n");
            return 2;
        }
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // one log line at a time, also under systemd

    sd_event* event = nullptr;
    sd_bus* bus = nullptr;
    int result = 0;
    try {
        std::unique_ptr<pmbus::Transport> transport;
        if (simulate) {
            auto sim = std::make_unique<pmbus::SimTransport>(uint8_t(addr));
            sim->tempFile = simTempFile;
            transport = std::move(sim);
        } else {
            transport = std::make_unique<I2cDevTransport>(busNum);
        }
        pmbus::PmbusDevice dev(*transport, uint8_t(addr));

        check(sd_event_default(&event), "sd_event_default");
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGTERM);
        sigaddset(&mask, SIGINT);
        sigprocmask(SIG_BLOCK, &mask, nullptr);
        check(sd_event_add_signal(event, nullptr, SIGTERM, nullptr, nullptr), "SIGTERM");
        check(sd_event_add_signal(event, nullptr, SIGINT, nullptr, nullptr), "SIGINT");
        check(sd_bus_open_system(&bus), "connect to system D-Bus");

        Sensor s;
        s.bus = bus;
        s.dev = &dev;
        s.chassis = chassis;
        s.path = std::string(sensorsRoot) + "/temperature/" + name;
        s.poll();  // first reading before the object appears, so it starts with real values

        // bmcweb reads sensor values with GetManagedObjects on /xyz/openbmc_project/sensors.
        check(sd_bus_add_object_manager(bus, nullptr, sensorsRoot), "object manager");
        const char* p = s.path.c_str();
        check(sd_bus_add_object_vtable(bus, nullptr, p, "xyz.openbmc_project.Sensor.Value", valueVtable, &s), "Value");
        check(sd_bus_add_object_vtable(bus, nullptr, p, "xyz.openbmc_project.Sensor.Threshold.Warning",
                                       warningVtable, &s), "Warning");
        check(sd_bus_add_object_vtable(bus, nullptr, p, "xyz.openbmc_project.Sensor.Threshold.Critical",
                                       criticalVtable, &s), "Critical");
        check(sd_bus_add_object_vtable(bus, nullptr, p, "xyz.openbmc_project.State.Decorator.Availability",
                                       availabilityVtable, &s), "Availability");
        check(sd_bus_add_object_vtable(bus, nullptr, p, "xyz.openbmc_project.State.Decorator.OperationalStatus",
                                       opStatusVtable, &s), "OperationalStatus");
        check(sd_bus_add_object_vtable(bus, nullptr, p, "xyz.openbmc_project.Association.Definitions",
                                       associationVtable, &s), "Associations");
        check(sd_bus_emit_object_added(bus, p), "object added");
        check(sd_bus_request_name(bus, busName, 0), "request bus name");
        check(sd_bus_attach_event(bus, event, SD_EVENT_PRIORITY_NORMAL), "attach bus");

        uint64_t now;
        sd_event_now(event, CLOCK_MONOTONIC, &now);
        check(sd_event_add_time(event, nullptr, CLOCK_MONOTONIC, now + intervalUs, 0, onTimer, &s), "timer");

        std::string where = simulate ? std::string("simulated device") : "/dev/i2c-" + std::to_string(busNum);
        std::printf("am13e230-sensor: serving %s as %s (%s, address 0x%02X)\n", s.path.c_str(), busName,
                    where.c_str(), addr);
        check(sd_event_loop(event), "event loop");  // until SIGTERM/SIGINT
        std::printf("am13e230-sensor: stopping\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "am13e230-sensor: error: %s\n", e.what());
        result = 1;
    }
    sd_bus_flush_close_unref(bus);
    sd_event_unref(event);
    return result;
}
