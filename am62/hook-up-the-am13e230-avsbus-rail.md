# Hook up the AM13E230 AVSBus rail to the SK-AM62

The same LaunchPad rail and the same driver as in the
[BeagleBone AVSBus guide](../beaglebone/hook-up-the-am13e230-avsbus-rail.md).
This page has every command for the SK-AM62. The frame format and how the
driver works are the same on both boards, so they stay in that guide.

**This board needs less work.** Its image already has `spidev` as a kernel
module, so you skip building one from the kernel source.

> **First draft. What has been checked:**
> * the overlay, applied to this kernel's device tree and read back: SPI0 on,
>   the three pins, the direction setting and the device;
> * the driver compiles for this board, and its 133 protocol checks pass as a
>   64-bit ARM program (in an emulator);
> * the bus number and pin directions, against the kernel's source;
> * the build commands in section 4, and `modprobe spidev`: on the released
>   image in a virtual machine, the driver ran with its simulated rail and both
>   sensors showed up in Redfish.
>
> **Not yet:** the real board and the real LaunchPad.

## 1. Wire it

**Power both boards off while wiring.**

| Signal | Direction | LaunchPad LP-AM13E230 (Rev E2) | SK-AM62 header J3 |
| --- | --- | --- | --- |
| AVS_MData | SK-AM62 → LaunchPad | **J2-15** (PB10) | **pin 19** (SPI0_D0) |
| AVS_SData | LaunchPad → SK-AM62 | **J2-14** (PA20) | **pin 21** (SPI0_D1) |
| AVS_Clock | SK-AM62 → LaunchPad | **J1-7** (PB5) | **pin 23** (SPI0_CLK) |
| GND | | **J2-20** or **J3-22** | **pin 20** |

![The 40-pin header and where the guides connect](images/header-j3.svg)

* **3.3 V signals on both sides.** Only these four wires, not the supply pins.
* **Leave pin 24 (chip select) open.** AVSBus has none.
* **Keep the wires under about 15 cm**, with ground next to the clock.
* **The rail output (LaunchPad J3-30) is for a multimeter only.**

## 2. Turn on SPI0

SPI0 is off in the board's device tree. The overlay
[`avsbus-spi0-am62.dtso`](overlays/avsbus-spi0-am62.dtso) turns it on:

| Part | Effect |
| --- | --- |
| Three pin settings | Clock with a pull-down (it rests low), both data lines with a pull-up (they rest high) |
| `ti,pindir-d0-out-d1-in` | Pin 19 sends and pin 21 receives, as on a Raspberry Pi header. The driver's default is the reverse. |
| A device `avsbus@0` | Chip select 0, SPI mode 1, up to 5 MHz |

Install it as in [`device-tree-overlays.md`](device-tree-overlays.md). If you use
others, name them all, for example:

```
name_overlays=ti/board-sensors.dtbo ti/identify-led.dtbo ti/avsbus-spi0-am62.dtbo
```

After the reboot:

```sh
ls /sys/bus/spi/devices/
cat /sys/bus/spi/devices/spi1.0/modalias
```

Expect `spi1.0` and `spi:am13e230-avsbus`. **It's bus 1, not 0:** the board's
flash chip has the name `spi0`.

## 3. Attach spidev

```sh
echo spidev > /sys/bus/spi/devices/spi1.0/driver_override
modprobe spidev
echo spi1.0 > /sys/bus/spi/drivers_probe
ls -l /dev/spidev1.0
```

| Command | Meaning |
| --- | --- |
| `driver_override` | "This device takes the `spidev` driver, whatever its name" |
| `modprobe spidev` | Load the driver |
| `drivers_probe` | "Look for a driver for `spi1.0` now" |

This lasts until the next reboot; the service in section 5 repeats it.

## 4. Build the driver on Ubuntu

```sh
sudo apt install g++-aarch64-linux-gnu libsystemd-dev wget
mkdir -p ~/am62-avsbus && cd ~/am62-avsbus
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main
wget $BASE/beaglebone/am13e230-avsbus/{am13e230-avsbus.cpp,avsbus.hpp,sim-device.hpp}
wget $BASE/am62/files/am13e230-avsbus.service

mkdir -p sysroot/include sysroot/lib
cp -r /usr/include/systemd sysroot/include/
scp root@evb-am62.local:/usr/lib/libsystemd.so.0 sysroot/lib/

aarch64-linux-gnu-g++ -std=c++17 -Wall -Wextra -O2 -I sysroot/include \
    -o am13e230-avsbus am13e230-avsbus.cpp \
    -L sysroot/lib -l:libsystemd.so.0 -Wl,--allow-shlib-undefined
file am13e230-avsbus                # must say: ARM aarch64
scp am13e230-avsbus am13e230-avsbus.service root@evb-am62.local:
```

**Take the service file from `am62/files/`**, as above. The BeagleBone's names
`spi0.0`, which here is the flash chip.

## 5. Run it

If you have no chassis yet, create it once as in
[the board sensor guide, section 4](show-the-boards-own-sensors.md#4-give-openbmc-a-chassis-once).

```sh
./am13e230-avsbus --simulate                          # without the LaunchPad
./am13e230-avsbus --device /dev/spidev1.0 --rail 0    # with it
```

**Always give `--device` here.** Without it, the program uses the BeagleBone's
`/dev/spidev0.0`.

Then at every boot (stop it with Ctrl-C first):

```sh
mkdir -p /usr/local/bin
cp am13e230-avsbus /usr/local/bin/
cp am13e230-avsbus.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now am13e230-avsbus.service
systemctl status am13e230-avsbus.service
```

## 6. See it

```sh
B=https://evb-am62.local/redfish/v1/Chassis/chassis/Sensors
curl -sk -u root:0penBmc $B/voltage_AM13E230_VOUT
curl -sk -u root:0penBmc $B/temperature_AM13E230_Die
```

In the web UI: **Hardware status → Sensors**. To move the rail and try the
warnings, follow
[section 12 of the BeagleBone guide](../beaglebone/hook-up-the-am13e230-avsbus-rail.md#12-move-the-rail-and-try-the-warnings-and-faults).
The commands are the same.

## 7. Troubleshooting

| What you see | Likely cause | What to do |
| --- | --- | --- |
| No `spi1.0` | The overlay wasn't applied, or the SPI driver isn't loaded | [Overlay guide, section 3](device-tree-overlays.md#3-check), then `modprobe spi-omap2-mcspi` |
| `spi2.0` or another number instead | The controllers were numbered differently | Use that number everywhere, and in the service file |
| `modprobe`: module not found | An image built before kernel modules were added | Use a newer `am62-…` release |
| Every answer is `ff` | Nothing arrives on pin 21 | MData and SData swapped, no common ground, or the LaunchPad isn't running |
| Anything else | | [Section 14 of the BeagleBone guide](../beaglebone/hook-up-the-am13e230-avsbus-rail.md#14-troubleshooting) |

**Remove it:** disable the service, delete the two files, and take the overlay
out of `uEnv.txt`.
