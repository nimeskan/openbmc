# Hook up the AM13E230 PMBus temperature sensor: driver, D-Bus, Redfish, web UI

This guide connects the **AM13E230 temperature sensor**, a PMBus device you
run on its own LaunchPad board, to the BeagleBone. It then makes it a real
OpenBMC sensor, step by step:
1. **Wire** it to the BeagleBone's I2C bus.
2. **Talk to it by hand** with `i2c-tools`.
3. **Build and run a driver**: a small program that reads the device and
   publishes a standard sensor on **D-Bus**.
4. Give it a **chassis** in OpenBMC's inventory.
5. See it in **Redfish** and in the **web UI**, including warnings and
   faults.

Everything runs on the image you already have. No image rebuild is needed.

The device's interface spec is in
[`am13e230-sensor/PMBUS_INTERFACE.md`](am13e230-sensor/PMBUS_INTERFACE.md)
(address 0x4C, PEC, LINEAR11, the command table). This guide refers to its
sections as "spec §N".

![The sensor in the web UI, over its warning limit](am13e230-sensor/images/webui-sensors-warning.png)

> **Status: partly tested.**
> * **The protocol code:** 60 checks on the PC, run against the spec. That
>   includes every example transaction in spec §7, byte for byte with its
>   PEC, and the LINEAR11 table in spec §6.
> * **The whole OpenBMC side:** the released image, booted in QEMU, with the
>   driver talking to a **simulated device** (`--simulate`, a software model
>   of the firmware). Checked:
>   * the D-Bus objects, the object mapper and the inventory chassis;
>   * the Redfish chassis and sensor;
>   * warning and critical alarms in Redfish `Health`, and threshold changes;
>   * "unplugged" and "sensor fault" (`State: UnavailableOffline`), and
>     recovery from both;
>   * a reboot;
>   * the web UI's Sensors page. The screenshots in this guide come from that
>     run.
> * **Not yet:** the real wiring and the real device on `/dev/i2c-2`. QEMU's
>   board has no I2C bus. Sections 3 and 4 check that part on your boards,
>   step by step.

## Contents

1. [The big picture](#1-the-big-picture)
2. [The files](#2-the-files)
3. [Wire the LaunchPad to the BeagleBone](#3-wire-the-launchpad-to-the-beaglebone)
4. [Talk to it by hand](#4-talk-to-it-by-hand)
5. [Build the driver on Ubuntu](#5-build-the-driver-on-ubuntu)
6. [Give OpenBMC a chassis (once)](#6-give-openbmc-a-chassis-once)
7. [Run the driver by hand](#7-run-the-driver-by-hand)
8. [Start it at every boot](#8-start-it-at-every-boot)
9. [See it in Redfish and the web UI](#9-see-it-in-redfish-and-the-web-ui)
10. [Try the warnings and faults](#10-try-the-warnings-and-faults)
11. [How the driver works](#11-how-the-driver-works)
12. [Troubleshooting](#12-troubleshooting)
13. [The standard OpenBMC way, after a rebuild](#13-the-standard-openbmc-way-after-a-rebuild)
14. [Remove it](#14-remove-it)
15. [How it was tested](#15-how-it-was-tested)

---

## 1. The big picture

```
 LaunchPad (AM13E230 firmware)              BeagleBone Black (OpenBMC)
 ┌──────────────────────────┐   SCL, SDA, GND   ┌────────────────────────────────────────────────┐
 │ PMBus target at 0x4C      │◄────────────────►│ I2C2 controller (P9_19 SCL, P9_20 SDA, 100 kHz) │
 │ READ_TEMPERATURE_1, limits│    3.3 V I2C     │   kernel: i2c-omap driver → /dev/i2c-2 (i2c-dev)│
 │ STATUS_*, MFR_*           │                  │                     │                           │
 └──────────────────────────┘                  │   am13e230-sensor  (our driver, user space)      │
                                               │     reads the device every second (spec §8)      │
                                               │     publishes  /xyz/openbmc_project/sensors/     │
                                               │                temperature/AM13E230_Temp         │
                                               │                     │ D-Bus                       │
                                               │   object mapper: links it to the chassis         │
                                               │   inventory manager: /…/inventory/system/chassis │
                                               │                     │                           │
                                               │   bmcweb → Redfish /redfish/v1/Chassis/chassis/  │
                                               │            Sensors/temperature_AM13E230_Temp     │
                                               └─────────────────────┼───────────────────────────┘
                                                                     ▼
                                               web UI: Hardware status → Sensors
```

What does what:

| Piece | Who provides it | Job here |
| --- | --- | --- |
| `i2c-omap`, `i2c-dev` | The kernel, already in our image | Run the I2C bus; give programs `/dev/i2c-2` |
| **`am13e230-sensor`** | **This guide** | The driver: speaks the device's PMBus protocol, publishes the sensor on D-Bus |
| Object mapper | OpenBMC (`phosphor-objmgr`) | Knows which program owns which object; turns our "this sensor belongs to the chassis" into the chassis's sensor list |
| Inventory manager | OpenBMC (`phosphor-inventory-manager`) | Holds the chassis object, and saves it across reboots |
| bmcweb | OpenBMC | Turns D-Bus objects into Redfish |
| Web UI | OpenBMC (webui-vue) | Shows Redfish in the browser |

**Why a user-space driver?** In a standard OpenBMC build, the device would
need three programs that aren't in our image. Our image has no
**entity-manager** and no **dbus-sensors**, and no kernel driver for this
device (see [section 13](#13-the-standard-openbmc-way-after-a-rebuild)).
Instead, our driver publishes exactly the D-Bus objects that dbus-sensors
would. bmcweb and the web UI can't tell the difference. It's the same
approach as the LED stand-in.

## 2. The files

In [`am13e230-sensor/`](am13e230-sensor/):

| File | What it is |
| --- | --- |
| [`am13e230-sensor.cpp`](am13e230-sensor/am13e230-sensor.cpp) | The driver program: talks to the device and serves the D-Bus objects |
| [`pmbus.hpp`](am13e230-sensor/pmbus.hpp) | The device's wire protocol: PEC, LINEAR11, and the five transaction types |
| [`sim-device.hpp`](am13e230-sensor/sim-device.hpp) | A software model of the device's firmware, for `--simulate` and the tests |
| [`am13e230-sensor.service`](am13e230-sensor/am13e230-sensor.service) | Starts the driver at boot |
| [`test/test-pmbus.cpp`](am13e230-sensor/test/test-pmbus.cpp) | The 60 checks against the spec, run on the PC |
| [`PMBUS_INTERFACE.md`](am13e230-sensor/PMBUS_INTERFACE.md) | The device's host interface spec, a copy from the firmware project |
| [`images/`](am13e230-sensor/images/) | The web UI screenshots |

## 3. Wire the LaunchPad to the BeagleBone

**Power both boards off while wiring.** Each board keeps its own power
supply: the LaunchPad from its USB cable, the BeagleBone as usual.

| Signal | LaunchPad LP-AM13E230 (Rev E2) | BeagleBone header |
| --- | --- | --- |
| SCL (clock) | **J1-9** (PA23) | **P9_19** (I2C2_SCL) |
| SDA (data) | **J1-10** (PA22) | **P9_20** (I2C2_SDA) |
| GND | **J2-20** or **J3-22** | **P9_1** or **P9_2** |

The pin numbers come from the spec (§1) and from our image's device tree,
whose line names include `P9_19 [i2c2_scl]` and `P9_20 [i2c2_sda]`.

* **Ground must be connected.** Without a shared ground the two boards don't
  agree on what "low" means, and nothing works.
* **3.3 V on both sides.** The device and the BeagleBone's pins are both
  3.3 V. Don't connect any 5 V signal; the BeagleBone's pins can't take it.
* **Don't connect the boards' supply rails together.** Only SCL, SDA and GND.
* **Pull-up resistors.** I2C needs one pull-up on each line. The BeagleBone
  already has pull-ups on I2C2, because the same bus serves the capes' ID
  EEPROMs. The LaunchPad adds 2.2 kΩ ones when **J17** (SCL) and **J18**
  (SDA) are fitted. The simplest choice is to **remove J17 and J18** and use
  the BeagleBone's. Leaving them in also works: the combined resistance is
  still within I2C's limits at 100 kHz.
* **Clock stretching:** the device holds SCL low while its firmware works
  (spec §1). The BeagleBone's I2C controller waits for that, so there's
  nothing to set.
* **Speed:** our device tree runs I2C2 at **100 kHz** (`clock-frequency =
  <0x186a0>`); the device allows up to 400 kHz.

## 4. Talk to it by hand

Power both boards on and log in to the BeagleBone. Everything in this
section only **reads** from the device. The tools are already in our image
(`i2c-tools`).

### 4a. Is it there?

```sh
i2cdetect -y -r 2
```

| Option | Meaning |
| --- | --- |
| `-y` | Don't ask for confirmation |
| `-r` | Probe each address with a read. Our I2C controller can't do the default "quick write" probe. |
| `2` | Bus 2 (`/dev/i2c-2`) |

Expected: **`4c`** in row `40:`, column `c`. With no cape plugged in,
everything else is `--`. If `4c` is missing, see
[section 12](#12-troubleshooting).

### 4b. Read the temperature

```sh
i2cget -y 2 0x4c 0x8d w
```

This reads one **word** (`w`): bus 2, device 0x4c, command 0x8D
(`READ_TEMPERATURE_1`). It prints something like `0xf064`. Decoding it by
hand (spec §6):
* the top 5 bits, `11110`, are the exponent: −2, so multiply by ¼;
* the low 11 bits, `0x064` = 100, are the mantissa;
* so 100 × ¼ = **25.00 °C**.

The driver does this with `linear11ToDouble()`.

### 4c. Read it with PEC, the way the driver does

`i2ctransfer` sends one exact transaction: write the command, then a
repeated start, then read.

```sh
i2ctransfer -y 2 w1@0x4c 0x8d r3      # READ_TEMPERATURE_1: low byte, high byte, PEC
i2ctransfer -y 2 w1@0x4c 0x79 r3      # STATUS_WORD: low, high, PEC
i2ctransfer -y 2 w1@0x4c 0x9a r15     # MFR_MODEL: count, 13 characters, PEC
```

| Part | Meaning |
| --- | --- |
| `w1@0x4c 0x8d` | Write 1 byte to device 0x4c: the command code |
| `r3` | Repeated start, then read 3 bytes |

At 25.00 °C the first prints `0x64 0xf0 0x9f`: `F064` (low byte first, spec
§2), then the PEC byte `0x9f`. That's exactly the example in spec §7. The
third prints `0x0d 0x41 0x4d …`: 13 characters, "AM13E230-TEMP".

The reads must be done this way, in one transaction with a repeated start.
If the command is sent in one transaction and the read in another, the
device has forgotten the command and returns `FF` (spec §2). `i2ctransfer`
and the driver both use one transaction.

## 5. Build the driver on Ubuntu

The same steps as the LED stand-in guide (section 4): Ubuntu's ARM cross
compiler, sd-bus headers from Ubuntu, and the board's own `libsystemd`.

### 5a. Tools

```sh
sudo apt install g++-arm-linux-gnueabihf libsystemd-dev wget g++
```

`g++` (the PC's own compiler) is only for running the tests in 5c.

### 5b. Working folder and source

```sh
mkdir -p ~/bbb-am13e230 && cd ~/bbb-am13e230
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main/beaglebone/am13e230-sensor
wget $BASE/am13e230-sensor.cpp $BASE/pmbus.hpp $BASE/sim-device.hpp $BASE/am13e230-sensor.service
mkdir -p test && wget -P test $BASE/test/test-pmbus.cpp
```

**sd-bus.** If you did the LED stand-in guide, reuse its `sysroot`, which
already has the systemd headers and the board's library:

```sh
cp -r ~/bbb-led-cpp/sysroot .
```

Otherwise, make it:

```sh
mkdir -p sysroot/include sysroot/lib
cp -r /usr/include/systemd sysroot/include/
scp root@evb-beaglebone.local:/usr/lib/libsystemd.so.0 sysroot/lib/
```

### 5c. Run the tests on the PC (optional, recommended)

```sh
g++ -std=c++17 -Wall -Wextra -I. -o test-pmbus test/test-pmbus.cpp && ./test-pmbus
```

Expected: `60 checks, 0 failed`. These check the protocol code against the
spec's own example bytes.

### 5d. Compile for the board

```sh
arm-linux-gnueabihf-g++ -std=c++17 -Wall -Wextra -O2 -I sysroot/include \
    -o am13e230-sensor am13e230-sensor.cpp \
    -L sysroot/lib -l:libsystemd.so.0
arm-linux-gnueabihf-strip am13e230-sensor
```

**On Ubuntu 22.04**, add `-Wl,--allow-shlib-undefined` to the end of the
first command, for the same reason as in the LED guide (4e).

Check it: `file am13e230-sensor` must say `ARM, EABI5`. It's about 38 KB.

### 5e. Copy to the board

```sh
scp am13e230-sensor am13e230-sensor.service root@evb-beaglebone.local:
```

## 6. Give OpenBMC a chassis (once)

Redfish lists sensors **per chassis**, and our image has none:
`/redfish/v1/Chassis` is empty. OpenBMC's **inventory manager** stores
inventory objects such as "this chassis exists", and saves them across
reboots. Ask it to create one. On the board:

```sh
busctl call xyz.openbmc_project.Inventory.Manager /xyz/openbmc_project/inventory \
    xyz.openbmc_project.Inventory.Manager Notify "a{oa{sa{sv}}}" 1 \
    /system/chassis 3 \
      xyz.openbmc_project.Inventory.Item 2 PrettyName s "BeagleBone Black" Present b true \
      xyz.openbmc_project.Inventory.Item.Chassis 1 Type s xyz.openbmc_project.Inventory.Item.Chassis.ChassisType.StandAlone \
      xyz.openbmc_project.Inventory.Decorator.Asset 2 Manufacturer s BeagleBoard.org Model s "BeagleBone Black"
```

| Part | Meaning |
| --- | --- |
| `busctl call <service> <object> <interface> Notify` | Call the inventory manager's `Notify` method: "create or update these objects" |
| `"a{oa{sa{sv}}}"` | Its argument type: a list of **objects**, each a list of **interfaces**, each a list of **properties** with values of any type (`v`) |
| `1 /system/chassis` | One object, at `/xyz/openbmc_project/inventory/system/chassis` (the path is relative to the inventory root) |
| `3` | It has three interfaces: |
| `…Inventory.Item 2 PrettyName s … Present b true` | The general item: its display name, and "present" |
| `…Item.Chassis 1 Type s …StandAlone` | **"This is a chassis."** This interface is what bmcweb looks for to list a chassis. |
| `…Decorator.Asset 2 Manufacturer s … Model s …` | Shown in Redfish as Manufacturer and Model |

Check it:

```sh
busctl tree xyz.openbmc_project.Inventory.Manager
curl -sk -u root:0penBmc https://localhost/redfish/v1/Chassis
```

The first shows `/xyz/openbmc_project/inventory/system/chassis`. Our image
has no `curl`, so run the second from your PC, with the board's address in
place of `localhost`. It lists `/redfish/v1/Chassis/chassis`, and the
chassis's own page shows "BeagleBone Black", StandAlone, BeagleBoard.org.

## 7. Run the driver by hand

### 7a. First without the device: simulated

This shows the whole OpenBMC side working before any wiring:

```sh
cd ~
chmod +x am13e230-sensor
echo 25.5 > /tmp/sim-temp
./am13e230-sensor --simulate --sim-temp-file /tmp/sim-temp
```

Expected:

```
am13e230-sensor: found "AM13E230-TEMP" by "TI", firmware 1.0, PMBus revision 0x22
am13e230-sensor: serving /xyz/openbmc_project/sensors/temperature/AM13E230_Temp as xyz.openbmc_project.AM13E230Sensor (simulated device, address 0x4C)
```

The control file `/tmp/sim-temp` sets the simulated temperature in °C. It
also accepts the word `absent` (the device stops answering) or `fault` (the
device reports a sensor fault). Look at the result in 7c and section 9, then
stop it with **Ctrl-C**.

### 7b. With the real device

```sh
./am13e230-sensor --bus 2 --address 0x4c
```

Expected: the same two lines, but ending in `(/dev/i2c-2, address 0x4C)`. The
first line comes from the device's own `MFR_*` answers.

All the options:

| Option | Default | Meaning |
| --- | --- | --- |
| `--bus N` | `2` | The I2C bus: `/dev/i2c-N` |
| `--address 0xNN` | `0x4c` | The device's 7-bit address (the firmware's `CONFIG_TEMP_SENSOR_PMBUS_ADDR`) |
| `--name NAME` | `AM13E230_Temp` | The sensor's D-Bus name; Redfish shows it as `temperature_NAME` |
| `--chassis PATH` | `/xyz/openbmc_project/inventory/system/chassis` | The chassis the sensor belongs to |
| `--interval-ms N` | `1000` | How often to poll. The device samples every 100 ms, so anything ≥ 100 makes sense. |
| `--simulate` | off | Use the software model instead of `/dev/i2c-N` |
| `--sim-temp-file F` | none | With `--simulate`: the control file |

### 7c. Look at it on D-Bus

In a second SSH session:

```sh
busctl tree xyz.openbmc_project.AM13E230Sensor
busctl introspect xyz.openbmc_project.AM13E230Sensor \
    /xyz/openbmc_project/sensors/temperature/AM13E230_Temp
mapper get-service /xyz/openbmc_project/sensors/temperature/AM13E230_Temp
busctl get-property xyz.openbmc_project.ObjectMapper \
    /xyz/openbmc_project/inventory/system/chassis/all_sensors xyz.openbmc_project.Association endpoints
```

Expected:
* **`introspect`** shows the interfaces in this table (this is the real
  output from the test, shortened);
* **`mapper get-service`** returns `xyz.openbmc_project.AM13E230Sensor`;
* **`all_sensors`** returns `as 1 "/xyz/openbmc_project/sensors/temperature/AM13E230_Temp"`.
  That's the link bmcweb follows from the chassis to its sensors.

| Interface | Properties (at 25.5 °C, default limits) |
| --- | --- |
| `xyz.openbmc_project.Sensor.Value` | `Value d 25.5`, `Unit s "…Unit.DegreesC"`, `MinValue d -256`, `MaxValue d 255.75` |
| `xyz.openbmc_project.Sensor.Threshold.Warning` | `WarningHigh d 110` (writable), `WarningLow d -35` (writable), `WarningAlarmHigh b false`, `WarningAlarmLow b false` |
| `xyz.openbmc_project.Sensor.Threshold.Critical` | `CriticalHigh d 125` (writable), `CriticalLow d -40` (writable), `CriticalAlarmHigh b false`, `CriticalAlarmLow b false` |
| `xyz.openbmc_project.State.Decorator.Availability` | `Available b true` |
| `xyz.openbmc_project.State.Decorator.OperationalStatus` | `Functional b true` |
| `xyz.openbmc_project.Association.Definitions` | `Associations a(sss) 1 "chassis" "all_sensors" "/xyz/openbmc_project/inventory/system/chassis"` |

Stop the driver with **Ctrl-C** before section 8. Otherwise the service
can't claim the D-Bus name, the same as with the LED stand-in.

## 8. Start it at every boot

```sh
mkdir -p /usr/local/bin
cp ~/am13e230-sensor /usr/local/bin/am13e230-sensor
chmod 0755 /usr/local/bin/am13e230-sensor
cp ~/am13e230-sensor.service /etc/systemd/system/am13e230-sensor.service
chmod 0644 /etc/systemd/system/am13e230-sensor.service
systemctl daemon-reload
systemctl enable --now am13e230-sensor.service
systemctl status am13e230-sensor.service
```

Expected: `active (running)`, and in the log the `found "AM13E230-TEMP"` and
`serving …` lines.

The service file:

```ini
[Unit]
Description=AM13E230 PMBus temperature sensor (user-space driver)
Wants=xyz.openbmc_project.ObjectMapper.service
After=xyz.openbmc_project.ObjectMapper.service xyz.openbmc_project.Inventory.Manager.service

[Service]
Type=dbus
BusName=xyz.openbmc_project.AM13E230Sensor
ExecStart=/usr/local/bin/am13e230-sensor --bus 2 --address 0x4c
ExecStartPost=/usr/bin/mapper wait /xyz/openbmc_project/sensors/temperature/AM13E230_Temp
Restart=on-failure
RestartSec=5

[Install]
WantedBy=multi-user.target
```

| Line | Meaning |
| --- | --- |
| `Wants=`/`After=…ObjectMapper…` | Start after the object mapper, which must see our object |
| `After=…Inventory.Manager…` | And after the inventory manager, which holds the chassis |
| `Type=dbus`, `BusName=` | Count as started once the program owns its D-Bus name |
| `ExecStartPost=mapper wait …` | …and once the mapper has recorded the sensor |
| `Restart=on-failure`, `RestartSec=5` | If it exits with an error, for example because `/dev/i2c-2` is missing, try again after 5 s |

**If the device isn't connected or doesn't answer, the driver keeps
running.** The sensor shows as unavailable and comes back by itself when
the device answers again. So the service can be enabled before the wiring is
done.

**To try the service without the device,** add a small override that makes
it simulate:

```sh
mkdir -p /etc/systemd/system/am13e230-sensor.service.d
printf '[Service]\nExecStart=\nExecStart=/usr/local/bin/am13e230-sensor --simulate --sim-temp-file /var/sim-temp\n' \
    > /etc/systemd/system/am13e230-sensor.service.d/simulate.conf
echo 25 > /var/sim-temp
systemctl daemon-reload && systemctl restart am13e230-sensor.service
```

The empty `ExecStart=` clears the original command before the new one is
set. Remove the override with `rm -r /etc/systemd/system/am13e230-sensor.service.d`,
then `systemctl daemon-reload && systemctl restart am13e230-sensor.service`.

## 9. See it in Redfish and the web UI

**Redfish**, from your PC (replace `BOARD` with the board's address):

```sh
curl -sk -u root:0penBmc https://BOARD/redfish/v1/Chassis/chassis/Sensors
curl -sk -u root:0penBmc https://BOARD/redfish/v1/Chassis/chassis/Sensors/temperature_AM13E230_Temp
```

The sensor, as it appeared in the test:

```json
{
    "@odata.id": "/redfish/v1/Chassis/chassis/Sensors/temperature_AM13E230_Temp",
    "@odata.type": "#Sensor.v1_11_1.Sensor",
    "Id": "temperature_AM13E230_Temp",
    "Name": "AM13E230 Temp",
    "Reading": 25.5,
    "ReadingRangeMax": 255.75,
    "ReadingRangeMin": -256.0,
    "ReadingType": "Temperature",
    "ReadingUnits": "Cel",
    "Status": { "Health": "OK", "State": "Enabled" },
    "Thresholds": {
        "LowerCaution":  { "Reading": -35.0 },
        "LowerCritical": { "Reading": -40.0 },
        "UpperCaution":  { "Reading": 110.0 },
        "UpperCritical": { "Reading": 125.0 }
    }
}
```

**The web UI:** log in, then go to **Hardware status → Sensors**.

![Sensors page: AM13E230 Temp, OK, 31.25 Cel](am13e230-sensor/images/webui-sensors-ok.png)

How each layer names the same thing:

| Device (spec) | D-Bus property | Redfish | Web UI column |
| --- | --- | --- | --- |
| `READ_TEMPERATURE_1` | `Sensor.Value.Value` | `Reading` | Current value |
| `OT_WARN_LIMIT` | `WarningHigh` | `Thresholds.UpperCaution` | Upper warning |
| `OT_FAULT_LIMIT` | `CriticalHigh` | `Thresholds.UpperCritical` | Upper critical |
| `UT_WARN_LIMIT` | `WarningLow` | `Thresholds.LowerCaution` | Lower warning |
| `UT_FAULT_LIMIT` | `CriticalLow` | `Thresholds.LowerCritical` | Lower critical |
| `STATUS_TEMPERATURE` bits | `WarningAlarmHigh`, `CriticalAlarmHigh`, … | `Status.Health` (OK, Warning, Critical) | Status |
| No answer, or sensor fault in `STATUS_WORD` | `Available false`, `Value` NaN | `Status.State: UnavailableOffline`, `Reading: null` | Status |
| Degrees C (spec §6) | `Unit …DegreesC` | `ReadingUnits: Cel` | "Cel" |

## 10. Try the warnings and faults

**With the real device**, lower the warning limit below the current
temperature. This writes `OT_WARN_LIMIT` to the device:

```sh
busctl set-property xyz.openbmc_project.AM13E230Sensor \
    /xyz/openbmc_project/sensors/temperature/AM13E230_Temp \
    xyz.openbmc_project.Sensor.Threshold.Warning WarningHigh d 20
```

Within about a second:
* the device sets `OT_WARNING`;
* the driver publishes `WarningAlarmHigh true`;
* Redfish `Health` becomes `Warning`;
* the web UI's Status column says **Warning**.

Put it back:

```sh
busctl set-property xyz.openbmc_project.AM13E230Sensor \
    /xyz/openbmc_project/sensors/temperature/AM13E230_Temp \
    xyz.openbmc_project.Sensor.Threshold.Warning WarningHigh d 110
```

`WarningLow`, `CriticalHigh` and `CriticalLow` work the same way. Notes:
* **Values are rounded to 0.25 °C.** Setting 20.1 gives 20.0, and the
  property shows what the device now holds.
* **The device refuses limit writes when its `WRITE_PROTECT` is set.** The
  driver then reports `device refused the limit (STATUS_CML 0x80:
  write-protected)`, because the device itself always ACKs (spec §2).
* **Limits aren't saved on the device.** It goes back to its defaults
  (110/125/−35/−40 °C) when it resets. The driver re-reads them every
  second, so D-Bus, Redfish and the web UI follow.

**With the simulator** (7a, or the service override in section 8), write to
the control file instead:

| `echo … > /var/sim-temp` | Redfish result (from the test) |
| --- | --- |
| `112` | Reading 112.0, Health **Warning** (above 110) |
| `130` | Reading 130.0, Health **Critical** (above 125) |
| `-37` | Reading −37.0, Health **Warning** (below −35) |
| `-45` | Reading −45.0, Health **Critical** (below −40) |
| `absent` | Reading null, State **UnavailableOffline**; the log says `Remote I/O error` |
| `fault` | Reading null, State **UnavailableOffline**; the log says `sensor fault (STATUS_WORD 0x0101)` |
| `25` | Back to normal; the log says `reading again` |

## 11. How the driver works

**[`pmbus.hpp`](am13e230-sensor/pmbus.hpp)** is the protocol, straight from
the spec:
* **`crc8()`** is the PEC (§2): CRC-8 with polynomial 0x07. A write appends
  the PEC of `addr+W, cmd, data…`. A read checks the PEC of
  `addr+W, cmd, addr+R, data…`. A mismatch throws `PecError`, so a damaged
  reading is never published.
* **`readByte`, `readWord`, `readBlock`, `writeByte`, `writeWord`,
  `sendByte`** are the transaction types (§2). Words are low byte first.
* **`readBlock` reads 34 bytes in one go:** count, up to 32 data bytes, PEC.
  The BeagleBone's I2C driver (`i2c-omap`) can't let the device decide how
  many bytes to send. Its feature list in Linux 6.18 has no SMBus block read.
  So the driver reads the most a block can be, and the device sends `FF`
  after its data and PEC.
* **`linear11ToDouble` / `doubleToLinear11`** convert LINEAR11 (§6).

**[`am13e230-sensor.cpp`](am13e230-sensor/am13e230-sensor.cpp)** is the
driver:
* **`I2cDevTransport`**: each transaction is one `ioctl(fd, I2C_RDWR, …)` on
  `/dev/i2c-2`, with a write message and a read message. That gives
  `S addr+W cmd Sr addr+R … P`, with the repeated start the device needs.
* **`identify()`**, on start-up and after the device comes back: reads
  `MFR_MODEL`, `MFR_ID`, `MFR_REVISION` and `PMBUS_REVISION`, and warns if
  the model isn't `AM13E230-TEMP` (spec §8 step 1).
* **`poll()`**, every second, follows spec §8 step 3:
  1. `STATUS_WORD`;
  2. if bit 1 (CML) is set: read `STATUS_CML`, log it and clear it;
  3. if bit 2 (temperature) is set: read `STATUS_TEMPERATURE` for the alarms,
     then **clear those bits** (write 1 to clear). The device sets them
     again within 100 ms if the condition is still true, so the next poll
     shows the current state, not an old latched one;
  4. the four limits, then `READ_TEMPERATURE_1`;
  5. if bit 0 or bit 8 is set (sensor fault): mark the sensor unavailable,
     and send `CLEAR_FAULTS` so the device tries again.

  Any I2C error (no ACK, bad PEC) marks the sensor unavailable and logs the
  problem once. The next poll tries again.
* **D-Bus:**
  * the six interfaces are sd-bus "vtables". Properties send
    `PropertiesChanged` only when they actually change;
  * the object manager sits at `/xyz/openbmc_project/sensors`, because
    bmcweb reads sensor values with `GetManagedObjects` there (bmcweb
    `sensors.hpp`, at our image's commit);
  * the bus name is `xyz.openbmc_project.AM13E230Sensor`.
* **Writable thresholds:** `setThreshold` writes the limit, then reads
  `STATUS_WORD` to check that the device took it. A refused write is
  reported as a D-Bus error.

**[`sim-device.hpp`](am13e230-sensor/sim-device.hpp)** models the firmware
from the spec: registers, a sample every 100 ms with the limit check,
latching status bits, write-1-to-clear, `CLEAR_FAULTS`, `WRITE_PROTECT`, the
`STATUS_CML` error rules, PEC on reads, and `FF` past the end. It's only as
correct as my reading of the spec. The real device decides.

## 12. Troubleshooting

| Symptom | Likely cause | What to do |
| --- | --- | --- |
| `i2cdetect -y -r 2` shows no `4c` | Wiring (SDA/SCL swapped, no common ground), LaunchPad not powered or firmware not running, or a different address built in | Check the table in section 3. Try `i2cdetect -y -r 2` again a few seconds after the LaunchPad starts: it doesn't answer until its first sample (spec §1). |
| `i2cdetect` shows `UU` at 0x4c | A kernel driver claimed the address | Not expected in our image; tell me |
| Every row is full of addresses | SDA or SCL stuck low | Check for a short; check the pull-ups |
| `i2cget` or `i2ctransfer` returns only `0xff` bytes | The device didn't recognise the command: a wrong command code, or a read sent separately from its command (spec §2) | Check the code against spec §3; use the commands in 4b and 4c as written |
| Driver log: `I2C transfer: Remote I/O error` | No ACK: the device isn't answering | As the first row; the driver retries every second |
| Driver log: `PEC mismatch on command 0x…` | Data damaged on the wire | Shorter wires; check ground; check the pull-ups aren't missing |
| Driver log: `I2C transfer: Connection timed out` | The bus is stuck, e.g. the device held SCL low | Reset the LaunchPad. If it persists, check the wiring. |
| Driver: `error: open /dev/i2c-2: No such file or directory` | I2C2 not enabled | Our image enables it; check `ls /dev/i2c-*` |
| Driver: `error: request bus name: File exists` | Another copy is running (e.g. 7a still open) | Ctrl-C it, or `killall am13e230-sensor` |
| Redfish `/Chassis` is empty | The chassis wasn't created, or was removed | Section 6 |
| Chassis present, but no sensor in its `Sensors` | The association isn't recorded | Check section 7c's `all_sensors` command. The `--chassis` path must match the chassis object exactly. |
| `Reading: null`, `State: UnavailableOffline` | No answer, or a sensor fault | `journalctl -u am13e230-sensor -b` says which |

## 13. The standard OpenBMC way, after a rebuild

For a device built into a product, OpenBMC would normally use three pieces
our image doesn't have:

| Piece | Job | Replaces in this guide |
| --- | --- | --- |
| **A kernel driver** (Linux's `pmbus` hwmon subsystem: the generic `pmbus` driver, or a small device-specific one) | Reads the device and offers `/sys/class/hwmon/…/temp1_input` plus the limits and alarms | The I2C part of `am13e230-sensor` |
| **entity-manager** with a JSON configuration | Says "this board has an AM13E230 at bus 2, address 0x4c", creates the chassis, and tells the kernel to load the driver | The `busctl … Notify` in section 6 and the `--bus`/`--address` options |
| **dbus-sensors** (its `PSUSensor` daemon for PMBus) | Turns the hwmon files into the same D-Bus sensor objects | The D-Bus part of `am13e230-sensor` |

bmcweb and the web UI would see exactly the same D-Bus objects as now. That's
why this guide's results carry over unchanged. Moving to this needs the
image rebuild; this guide doesn't depend on it.

## 14. Remove it

```sh
systemctl disable --now am13e230-sensor.service
rm -rf /etc/systemd/system/am13e230-sensor.service /etc/systemd/system/am13e230-sensor.service.d
rm /usr/local/bin/am13e230-sensor
systemctl daemon-reload
```

To also remove the chassis: the inventory manager has no "delete" call, so
delete its saved files and restart it.

```sh
rm -rf /var/lib/phosphor-inventory-manager/xyz/openbmc_project/inventory/system/chassis
systemctl restart xyz.openbmc_project.Inventory.Manager.service
```

Afterwards `/redfish/v1/Chassis` is empty again, as before this guide.
Optionally delete the copies in the home folder: `rm ~/am13e230-sensor
~/am13e230-sensor.service`.

## 15. How it was tested

**On the PC:** [`test/test-pmbus.cpp`](am13e230-sensor/test/test-pmbus.cpp),
**60 checks, 0 failed**:
* `crc8("123456789") = 0xF4` (the spec's check value);
* every transaction in spec §7, byte for byte with PEC: nine reads (the
  temperature, the status registers, `CAPABILITY`, `PMBUS_REVISION`, a limit,
  the three `MFR_*` blocks) and four writes;
* a damaged PEC is rejected;
* the LINEAR11 table in spec §6, both directions;
* the simulator: defaults, NACK on a wrong address, a latched warning,
  write-1-to-clear, write protection (`STATUS_CML 0x80`), an invalid value
  (`0x40`), a wrong PEC (`0x20`), an unknown command, and the sensor fault
  (`STATUS_WORD 0x0101`) until `CLEAR_FAULTS`.

**On the released image** (`beaglebone-20261004-0244`, its own 6.18 kernel),
in QEMU, with the driver cross-compiled exactly as in section 5 and run with
`--simulate`:

| Check | Result |
| --- | --- |
| Before: `/redfish/v1/Chassis` | `Members: []` |
| Section 6's `Notify` | Exit 0; the chassis object appears and is saved under `/var/lib/phosphor-inventory-manager` |
| Driver start | `found "AM13E230-TEMP" by "TI", firmware 1.0, PMBus revision 0x22` |
| D-Bus, mapper, association | As in 7c |
| Redfish chassis and sensor | As in section 9 |
| Alarms at 112 / 130 / −37 / −45 / 25 °C | Warning / Critical / Warning / Critical / OK, with the matching alarm properties |
| `WarningHigh` set to 20.1, then 110 | Device holds 20.0, Health Warning; back to 110, Health OK |
| `WarningHigh` set to 300 | Refused: `out of range: 300 C` |
| `absent`, then `fault`, then a number | `UnavailableOffline` each time; recovery logged as `reading again` |
| Without `--simulate` and no `/dev/i2c-2` | `error: open /dev/i2c-2: No such file or directory`, exit 1 |
| Under systemd, enabled, then a **reboot** | The service starts by itself; the chassis is restored; Redfish reads 31.25 °C about a minute after boot |
| Web UI, Hardware status → Sensors | The two screenshots in this guide (OK at 31.25 °C, Warning at 112.5 °C) |
| Section 14's removal | `/redfish/v1/Chassis` empty again. The test deleted the whole `inventory/system` folder; the guide deletes only the `system/chassis` part that this guide added. |

**Found and fixed during testing:** the poll timer first ran only once.
An sd-event timer that has fired must be switched on again
(`sd_event_source_set_enabled(…, SD_EVENT_ONESHOT)`), not only given a new
time. The readings then stayed at their first value. The alarm tests caught
it.

**Not tested:** the wiring, and the real device on `/dev/i2c-2`. That's
sections 3 and 4 on your boards. If something there doesn't match, tell me
what `i2cdetect` and `i2ctransfer` print.
