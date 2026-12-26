# Hook up the AM13E230 PMBus temperature sensor to the SK-AM62

The same LaunchPad sensor and the same driver as in the
[BeagleBone PMBus guide](../beaglebone/hook-up-the-am13e230-pmbus-sensor.md).
This page has every command for the SK-AM62. How the driver works, what each
D-Bus property means and the fault experiments are the same on both boards, so
they stay in that guide.

> **First draft. What has been checked:**
> * the driver compiles for this board, and its 60 protocol checks pass as a
>   64-bit ARM program (in an emulator);
> * the pins, bus and speed, against this kernel's device tree and TI's guide;
> * the build commands in section 3, and the chassis step: on the released
>   image in a virtual machine, the driver ran with its simulated device and
>   the sensor showed up in Redfish.
>
> **Not yet:** the real board and the real LaunchPad.

## 1. Wire it

**Power both boards off while wiring.**

| Signal | LaunchPad LP-AM13E230 (Rev E2) | SK-AM62 header J3 |
| --- | --- | --- |
| SDA (data) | **J1-10** (PA22) | **pin 3** (I2C2_SDA) |
| SCL (clock) | **J1-9** (PA23) | **pin 5** (I2C2_SCL) |
| GND | **J2-20** or **J3-22** | **pin 6** |

![The 40-pin header and where the guides connect](images/header-j3.svg)

* **"J3" exists on both boards.** On the SK-AM62 it's the 40-pin header; on the
  LaunchPad it's one of its pin rows.
* **Leave the pull-up jumpers J17 and J18 on the LaunchPad fitted.** This is
  the opposite of the BeagleBone advice. The device tree only switches on the
  processor's weak internal pull-ups here, and I haven't confirmed that the
  board has its own on this bus.
* **3.3 V signals on both sides.** Connect only these three wires, not the
  boards' supply pins.
* **Speed:** this board runs the bus at 400 kHz, the most the device allows. The
  BeagleBone uses 100 kHz. Keep the wires short. If readings fail, see
  [Troubleshooting](#7-troubleshooting).

I2C2 is on without any overlay.

## 2. Talk to it by hand

Power both boards on. On the SK-AM62:

```sh
ls -l /sys/class/i2c-dev/ | grep 20020000       # I2C2; expect it to be i2c-2
i2cdetect -y -r 2                               # expect 4c
i2cget -y 2 0x4c 0x8d w                         # the temperature
i2ctransfer -y 2 w1@0x4c 0x8d r3                # the same, with its checksum byte
```

If the first command shows another number than `i2c-2`, use that number in
every command on this page.

**Don't use bus 1 by mistake.** The board has a power sensor of its own at
`0x4c` there, so `i2cdetect` would show a `4c` that isn't your LaunchPad.

Decoding the value is in
[section 4 of the BeagleBone guide](../beaglebone/hook-up-the-am13e230-pmbus-sensor.md#4-talk-to-it-by-hand).

## 3. Build the driver on Ubuntu

```sh
sudo apt install g++-aarch64-linux-gnu libsystemd-dev wget
mkdir -p ~/am62-am13e230 && cd ~/am62-am13e230
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main/beaglebone/am13e230-sensor
wget $BASE/am13e230-sensor.cpp $BASE/pmbus.hpp $BASE/sim-device.hpp $BASE/am13e230-sensor.service

mkdir -p sysroot/include sysroot/lib
cp -r /usr/include/systemd sysroot/include/
scp root@evb-am62.local:/usr/lib/libsystemd.so.0 sysroot/lib/

aarch64-linux-gnu-g++ -std=c++17 -Wall -Wextra -O2 -I sysroot/include \
    -o am13e230-sensor am13e230-sensor.cpp \
    -L sysroot/lib -l:libsystemd.so.0 -Wl,--allow-shlib-undefined
file am13e230-sensor
scp am13e230-sensor am13e230-sensor.service root@evb-am62.local:
```

| Part | Meaning |
| --- | --- |
| `sysroot/` | A small copy of what the compiler needs: Ubuntu's headers, and the library from the board itself |
| `-l:libsystemd.so.0` | Link against exactly that library file |
| `-Wl,--allow-shlib-undefined` | Don't complain that this library uses others we didn't copy. They're on the board. |

`file` must say `ARM aarch64`. **Don't reuse the BeagleBone's `sysroot`**: its
library is 32-bit, and linking fails.

## 4. Give OpenBMC a chassis (once)

If you followed [the board sensor guide](show-the-boards-own-sensors.md#4-give-openbmc-a-chassis-once),
you have one already. Otherwise run the command there.

## 5. Run it

**First without the LaunchPad**, to see the OpenBMC side work. On the board:

```sh
echo 25.5 > /tmp/sim-temp
./am13e230-sensor --simulate --sim-temp-file /tmp/sim-temp
```

**Then with the real device** (Ctrl-C first):

```sh
./am13e230-sensor --bus 2 --address 0x4c
```

Expected:

```
am13e230-sensor: found "AM13E230-TEMP" by "TI", firmware 1.0, PMBus revision 0x22
am13e230-sensor: serving /xyz/openbmc_project/sensors/temperature/AM13E230_Temp as xyz.openbmc_project.AM13E230Sensor (/dev/i2c-2, address 0x4C)
```

**Then at every boot.** Stop it with Ctrl-C, and:

```sh
mkdir -p /usr/local/bin
cp am13e230-sensor /usr/local/bin/
cp am13e230-sensor.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now am13e230-sensor.service
systemctl status am13e230-sensor.service
```

The service file is the BeagleBone's, unchanged, because the bus number is the
same.

## 6. See it

From the PC:

```sh
curl -sk -u root:0penBmc https://evb-am62.local/redfish/v1/Chassis/chassis/Sensors/temperature_AM13E230_Temp
```

In the web UI: **Hardware status → Sensors**. The driver links the sensor to the
chassis itself, so it doesn't depend on `associations.json`.

To try the warnings, the limits and pulling the cable out, follow
[section 10 of the BeagleBone guide](../beaglebone/hook-up-the-am13e230-pmbus-sensor.md#10-try-the-warnings-and-faults).
The commands are the same.

## 7. Troubleshooting

| What you see | Likely cause | What to do |
| --- | --- | --- |
| No `4c` on bus 2 | SDA and SCL swapped, no common ground, or no pull-ups | Check the table in section 1, and J17/J18 on the LaunchPad |
| `PEC mismatch` or occasional errors | 400 kHz is too fast for the wiring | Shorten the wires. Next step: an overlay that sets `clock-frequency = <100000>` on `&main_i2c2`. |
| `Exec format error` or `not found` when starting it | The 32-bit BeagleBone program | Build it again as in section 3 |
| Anything else | | [Section 12 of the BeagleBone guide](../beaglebone/hook-up-the-am13e230-pmbus-sensor.md#12-troubleshooting) |

**Remove it:**
[section 14 there](../beaglebone/hook-up-the-am13e230-pmbus-sensor.md#14-remove-it).
