# Hook up the AM13E230 AVSBus rail: SPI, driver, D-Bus, Redfish, web UI

This guide connects the **AM13E230 AVSBus target** to the BeagleBone. The
target is the `am13e230_avsbus` firmware on its LaunchPad board: one voltage
rail (set by the chip's DAC, measured by its ADC) plus the chip's die
temperature. The guide then makes it a real OpenBMC device, step by step:
1. **Wire** it to the BeagleBone's SPI pins.
2. **Turn on SPI0** with a device tree overlay, the standard BeagleBone way
   to enable header pins.
3. **Add the kernel's `spidev` driver**, which our image lacks, as a module
   built for the image's exact kernel.
4. **Talk to it by hand** with the kernel's `spidev_test` tool.
5. **Build and run a driver**: a small program that speaks AVSBus and
   publishes a **voltage sensor** and a **temperature sensor** on **D-Bus**,
   plus controls to move the rail.
6. See both in **Redfish** and in the **web UI**, including warnings and
   faults.

It follows the same plan as the
[PMBus sensor guide](hook-up-the-am13e230-pmbus-sensor.md). That guide's I2C
bus was ready to use. SPI isn't: sections 4 and 5 add what's missing, without
rebuilding the image.

The device's interface spec is in
[`am13e230-avsbus/AVSBUS_INTERFACE.md`](am13e230-avsbus/AVSBUS_INTERFACE.md)
(frames, CRC, data types, status bits). This guide refers to its sections as
"spec §N".

![Both sensors in the web UI, with warnings](am13e230-avsbus/images/webui-avsbus-warning.png)

> **Status: partly tested.**
> * **The protocol code:** 133 checks on the PC. They include every example
>   frame in spec §7, bit for bit with its CRC, replayed against a software
>   model of the firmware.
> * **The kernel side**, on the released image's own kernel in QEMU:
>   * `spidev.ko`, built as in section 5, loads (Ubuntu 22.04's GCC 11 and
>     24.04's GCC 13 both);
>   * `driver_override` binds it, and `/dev/spidev0.0` appears;
>   * `spidev_test` and the driver exchange real frames through it. QEMU has
>     no BeagleBone SPI controller, so a test-only software SPI controller
>     with a model of the device stood in for SPI0 (section 17).
> * **The OpenBMC side**, in the same QEMU run:
>   * the D-Bus objects, the mapper and the chassis;
>   * Redfish and the web UI (the screenshots here come from that run);
>   * moving the rail, clamping, every warning, "unplugged", a damaged
>     response;
>   * the service starting by itself after a reboot.
> * **The overlay:** applied to the image's own device tree with `fdtoverlay`
>   (the same library U-Boot uses), and the result checked line by line.
> * **Not yet:** U-Boot applying it on a real board, the SPI0 pins and
>   controller, and the real device. Sections 3 to 6 check that part on your
>   boards, step by step.

## Contents

1. [The big picture](#1-the-big-picture)
2. [The files](#2-the-files)
3. [Wire the LaunchPad to the BeagleBone](#3-wire-the-launchpad-to-the-beaglebone)
4. [Turn on SPI0 with a device tree overlay](#4-turn-on-spi0-with-a-device-tree-overlay)
5. [Add the spidev driver to the kernel](#5-add-the-spidev-driver-to-the-kernel)
6. [Talk to it by hand](#6-talk-to-it-by-hand)
7. [Build the driver on Ubuntu](#7-build-the-driver-on-ubuntu)
8. [Give OpenBMC a chassis (once)](#8-give-openbmc-a-chassis-once)
9. [Run the driver by hand](#9-run-the-driver-by-hand)
10. [Start it at every boot](#10-start-it-at-every-boot)
11. [See it in Redfish and the web UI](#11-see-it-in-redfish-and-the-web-ui)
12. [Move the rail, and try the warnings and faults](#12-move-the-rail-and-try-the-warnings-and-faults)
13. [How the driver works](#13-how-the-driver-works)
14. [Troubleshooting](#14-troubleshooting)
15. [The standard OpenBMC way, after a rebuild](#15-the-standard-openbmc-way-after-a-rebuild)
16. [Remove it](#16-remove-it)
17. [How it was tested](#17-how-it-was-tested)

**Want to see the OpenBMC side first?** Sections 7, 8 and 9a need no wiring
and no SPI: the driver has a simulate mode.

---

## 1. The big picture

```
 LaunchPad (am13e230_avsbus firmware)          BeagleBone Black (OpenBMC)
 ┌────────────────────────────┐  Clock, MData,  ┌──────────────────────────────────────────────────┐
 │ AVSBus target, rail 0       │  SData, GND     │ SPI0 controller (McSPI), turned on by an overlay  │
 │  VOLTAGE (DAC → J3-30)      │◄──────────────►│  P9_22 clock, P9_18 MData out, P9_21 SData in     │
 │  MFR VOUT (ADC readback)    │  3.3 V, mode 1  │  kernel: spi-omap2-mcspi → spidev.ko (added)      │
 │  TEMPERATURE (die)          │  4.8 MHz        │          → /dev/spidev0.0                         │
 │  STATUS                     │                 │                      │                            │
 └────────────────────────────┘                 │  am13e230-avsbus  (our driver, user space)        │
                                                │    one 64-clock transaction per value, CRC-3      │
                                                │    publishes  …/sensors/voltage/AM13E230_VOUT     │
                                                │               …/sensors/temperature/AM13E230_Die  │
                                                │                      │ D-Bus                      │
                                                │  object mapper + inventory manager (chassis)     │
                                                │  bmcweb → Redfish …/Chassis/chassis/Sensors/…     │
                                                └──────────────────────┼────────────────────────────┘
                                                                       ▼
                                                web UI: Hardware status → Sensors
```

What does what:

| Piece | Who provides it | Job here |
| --- | --- | --- |
| U-Boot | Already on the SD card | Loads the device tree, and **applies our overlay** to it before starting Linux |
| **`avsbus-spi0.dtbo`** (overlay) | **This guide** | Tells Linux: SPI0 is in use, on these pins, with this device on it |
| `spi-omap2-mcspi` | The kernel, already in our image | Runs the SPI0 controller |
| **`spidev.ko`** | **This guide**, built from the image's kernel source | Gives programs `/dev/spidev0.0` |
| **`am13e230-avsbus`** | **This guide** | The driver: speaks AVSBus, publishes the sensors and controls on D-Bus |
| Object mapper, inventory manager, bmcweb, web UI | OpenBMC, already in our image | As in the PMBus guide |

**Why SPI, and why "mode 1"?** AVSBus is a 3-wire synchronous bus: the
host drives a clock and a data line (MData), and the device answers on its
own line (SData). That is exactly what an SPI controller does, minus the
chip select. The spec (§1) fixes the details: clock idles low, data
changes on the rising edge and is sampled on the falling edge. In SPI terms
that's **CPOL 0, CPHA 1: SPI mode 1**.

**One transaction** (spec §1, §6): 32 clocks of command on MData, then 32
more clocks with MData held high while the response comes back on SData.
For the SPI controller that's one 8-byte full-duplex transfer: send the
command plus `FF FF FF FF`, and the last 4 bytes received are the response.

```
clock   | 1 ............ 32 | 33 ........... 64 |
MData   | command (32 bits) | 1111 … (idle)     |   ← tx: 70 07 FF FA  FF FF FF FF
SData   | 1111 … (idle)     | response          |   ← rx: FF FF FF FF  14 03 E8 FF
```

**Frames** (spec §2): 32 bits, the last 3 bits are a CRC over the other 29.

```
command   01 | Cmd(2) | Grp(1) | Type(4) | Rail(4) | Data(16)          | CRC(3)
response  Ack(2) | 0 | StatusResp(5)     | Data(16)          | 11111   | CRC(3)
```

## 2. The files

In [`am13e230-avsbus/`](am13e230-avsbus/):

| File | What it is |
| --- | --- |
| [`avsbus-spi0.dtso`](am13e230-avsbus/avsbus-spi0.dtso) | The device tree overlay source: turns on SPI0 and its pins |
| [`am13e230-avsbus.cpp`](am13e230-avsbus/am13e230-avsbus.cpp) | The driver program: talks to the device and serves the D-Bus objects |
| [`avsbus.hpp`](am13e230-avsbus/avsbus.hpp) | The wire protocol: frames, CRC-3, one transaction, retries |
| [`sim-device.hpp`](am13e230-avsbus/sim-device.hpp) | A software model of the firmware, for `--simulate` and the tests |
| [`am13e230-avsbus.service`](am13e230-avsbus/am13e230-avsbus.service) | Starts the driver at boot (and binds `spidev` first) |
| [`test/test-avsbus.cpp`](am13e230-avsbus/test/test-avsbus.cpp) | The 133 checks against the spec, run on the PC |
| [`AVSBUS_INTERFACE.md`](am13e230-avsbus/AVSBUS_INTERFACE.md) | The device's host interface spec, a copy from the firmware project |
| [`images/`](am13e230-avsbus/images/) | The web UI screenshots |

`spidev.ko` and `spidev_test` aren't in the repo: section 5 and 6 build them
from the kernel source.

## 3. Wire the LaunchPad to the BeagleBone

**Power both boards off while wiring.** Each board keeps its own supply.

| Signal | Direction | LaunchPad LP-AM13E230 (Rev E2) | BeagleBone header | BeagleBone pin function |
| --- | --- | --- | --- | --- |
| AVS_Clock | BeagleBone → LaunchPad | **J1-7** (PB5) | **P9_22** | `spi0_sclk` |
| AVS_MData | BeagleBone → LaunchPad | **J2-15** (PB10) | **P9_18** | `spi0_d1` (the controller's output) |
| AVS_SData | LaunchPad → BeagleBone | **J2-14** (PA20) | **P9_21** | `spi0_d0` (the controller's input) |
| GND | | **J2-20** or **J3-22** | **P9_1** or **P9_2** | |
| (chip select) | | not used | **P9_17**: leave unconnected | `spi0_cs0` |

The LaunchPad pins come from the spec (§1). The BeagleBone pins come from our
image's device tree, whose GPIO line names include `P9_22 [spi0_sclk]`,
`P9_21 [spi0_d0]`, `P9_18 [spi0_d1]` and `P9_17 [spi0_cs0]`.

* **Ground must be connected.** Without a shared ground nothing works.
* **3.3 V on both sides.** Don't connect any 5 V signal.
* **Don't connect the boards' supply rails together.** Only the 3 signals
  and GND.
* **MData and SData are easy to swap.** MData goes *to* the LaunchPad (P9_18
  → J2-15), SData comes *from* it (J2-14 → P9_21).
* **No chip select.** AVSBus has none (spec §1). The controller still has a
  chip-select signal, but the overlay doesn't route it to a pin.
* **Short wires.** 4.8 MHz is fast for jumper wires; keep them short, ideally
  under 15 cm, with the ground wire next to them.
* **The rail output (J3-30) is for a multimeter only.** Don't connect it to
  the BeagleBone. Its analog inputs (P9_33–P9_40) take at most **1.8 V**, and
  the rail goes up to 3.0 V.

## 4. Turn on SPI0 with a device tree overlay

### 4a. Why it's needed

Linux learns what hardware the board has from the **device tree**, a file
U-Boot loads at boot (`/boot/am335x-boneblack.dtb` on our board). In ours,
SPI0 is listed but switched off (`status = "disabled"`), and its pins are set
to other functions. The AM335x chooses each pin's function in a "pad
control" register, which only the kernel may write. So the device tree has
to say "SPI0 is on, use these pins".

An **overlay** is a small device tree file that U-Boot merges into the main
one at boot. It's how BeagleBone capes turn on pins, and it leaves the
original file untouched. Ours,
[`avsbus-spi0.dtso`](am13e230-avsbus/avsbus-spi0.dtso), does three things:

| Part | Effect |
| --- | --- |
| A pin group under the pin controller | P9_22, P9_21, P9_18 switched to their SPI function (mode 0) |
| `status = "okay"` on SPI0, `pinctrl-0` = that group | The McSPI driver starts SPI0 and sets the pins |
| A child node `avsbus@0` | One device on chip select 0, mode 1 (`spi-cpha`), max 5 MHz. Linux names it `spi0.0`. |

The pin settings, from the AM335x pad register layout:

| Pin | Register offset | Value | Meaning |
| --- | --- | --- | --- |
| P9_22 clock | `0x150` | `0x20` | Receiver on (the controller reads its own clock back), **pull-down**: the clock idles low (CPOL 0) even when the controller lets go of the line. A pull-up would make a false clock edge before each transfer. |
| P9_21 SData in | `0x154` | `0x30` | Receiver on, pull-up: with nothing connected it reads all ones |
| P9_18 MData out | `0x158` | `0x10` | Pull-up: idles high, as the spec wants (§1) |

Our device tree has no symbol table, so the overlay names its two targets by
full path (`&{/ocp/…/spi@0}`) instead of by label (`&spi0`). The paths were
taken from our image's own device tree.

### 4b. Compile it on Ubuntu

```sh
sudo apt install device-tree-compiler
mkdir -p ~/bbb-avsbus && cd ~/bbb-avsbus
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main/beaglebone/am13e230-avsbus
wget $BASE/avsbus-spi0.dtso
dtc -@ -I dts -O dtb -o avsbus-spi0.dtbo avsbus-spi0.dtso
scp avsbus-spi0.dtbo root@evb-beaglebone.local:
```

| Option | Meaning |
| --- | --- |
| `-@` | Keep label information, which an overlay needs |
| `-I dts -O dtb` | Input is source text, output is the binary form U-Boot reads |

`dtc` prints nothing when all is well. The result is about 900 bytes.

### 4c. Install it on the board

The board's boot partition (a FAT partition on the SD card, which U-Boot
reads) is mounted at `/boot`. U-Boot's boot menu is
`/boot/extlinux/extlinux.conf`:

```
default Yocto
label Yocto
   kernel /zImage
   fdtdir /
append root=PARTUUID=076c4a2a-02 rootwait console=ttyS0,115200
```

`fdtdir /` means "pick the right `.dtb` for this board from `/`". Add one
line after it, `fdtoverlays /avsbus-spi0.dtbo`, which U-Boot applies on top.
On the board:

```sh
cp ~/avsbus-spi0.dtbo /boot/
cp /boot/extlinux/extlinux.conf /boot/extlinux/extlinux.conf.orig
sed -i '/fdtdir/a\   fdtoverlays /avsbus-spi0.dtbo' /boot/extlinux/extlinux.conf
cat /boot/extlinux/extlinux.conf
sync
reboot
```

| Command | Meaning |
| --- | --- |
| `cp … extlinux.conf.orig` | A backup, to undo this (section 16) |
| `sed -i '/fdtdir/a\   …'` | Edit in place: after (`a`) the line containing `fdtdir`, add the text |
| `sync` | Write everything to the SD card before rebooting |

`cat` must show the new line under `fdtdir /`. The paths are relative to the
boot partition, so `/avsbus-spi0.dtbo` is the file you just copied to
`/boot`.

**If something goes wrong:** when U-Boot can't load or apply an overlay, it
prints `Failed to apply overlay /avsbus-spi0.dtbo, skipping` on the serial
console and boots without it. In the unlikely case the board doesn't boot,
put the SD card in your PC and, on its small `boot` partition, delete the
`fdtoverlays` line from `extlinux/extlinux.conf`.

### 4d. Check SPI0 is on

After the reboot, log in again:

```sh
cat /proc/device-tree/ocp/interconnect@48000000/segment@0/target-module@30000/spi@0/status; echo
ls /sys/bus/spi/devices/
cat /sys/bus/spi/devices/spi0.0/modalias
grep -E '^pin 8[4-6] ' /sys/kernel/debug/pinctrl/*pinmux*/pins
```

Expected:
* `okay` (it was `disabled`);
* `spi0.0`: the device from the overlay;
* `spi:am13e230-avsbus`: its name. No driver matches that name, so it has
  no driver yet. Section 5 fixes that.
* Three pin lines: pins 84, 85, 86 are offsets `0x150`, `0x154`, `0x158`
  divided by 4. Their register values must be `00000020`, `00000030` and
  `00000010`.

If `spi0.0` is missing, see [section 14](#14-troubleshooting).

## 5. Add the spidev driver to the kernel

### 5a. What's missing

`spidev` is the kernel's generic SPI driver: it gives programs a file,
`/dev/spidevB.C` (bus B, chip select C), to run SPI transfers through
`ioctl`. It's the SPI version of `/dev/i2c-N`. Our image's kernel was built
without it:

```sh
zcat /proc/config.gz | grep SPIDEV
```

prints `# CONFIG_SPI_SPIDEV is not set`. Everything else is there: the
McSPI driver is built in, and the kernel can load modules.

We build `spidev` as a **module** (`spidev.ko`) and load it. A module only
loads into the kernel it was built for, so it must be built from the **same
source**, with the **same configuration**. Two kernel settings make this
simpler: module signing and symbol versioning are both off
(`# CONFIG_MODULE_SIG is not set`, `# CONFIG_MODVERSIONS is not set`). So a
module that matches the source, the configuration and the version string
loads.

### 5b. Get the kernel's exact source

On the board, `uname -r` prints `6.18.35-yocto-s-patch-efc05d9`. The last
part, `efc05d9`, is the start of the source commit. OpenBMC's recipe for
this kernel (`linux-yocto_6.18.bb`, in `upstream-layers/openembedded-core`)
gives the full commit id. On Ubuntu:

```sh
sudo apt install git make gcc bc flex bison libssl-dev libelf-dev gcc-arm-linux-gnueabihf
cd ~/bbb-avsbus
git init -q linux-yocto && cd linux-yocto
git fetch --depth 1 https://git.yoctoproject.org/linux-yocto efc05d9af9f5b5a647e229c92542e413c3a9915d
git checkout -q FETCH_HEAD
head -5 Makefile
```

| Command | Meaning |
| --- | --- |
| `git init` + `git fetch --depth 1 <url> <commit>` | Download only that one commit, without history: about 280 MB, instead of several GB for a full clone |
| `git checkout -q FETCH_HEAD` | Unpack it (about 1.5 GB of files) |

`head` shows `VERSION = 6`, `PATCHLEVEL = 18`, `SUBLEVEL = 35`. Allow about
2 GB of disk space.

### 5c. Configure it like the board's kernel

The board's kernel carries its own configuration in `/proc/config.gz`:

```sh
ssh root@evb-beaglebone.local zcat /proc/config.gz > .config
scripts/config --module SPI_SPIDEV
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- LOCALVERSION= olddefconfig
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- LOCALVERSION= -j$(nproc) modules_prepare
cat include/config/kernel.release
```

| Part | Meaning |
| --- | --- |
| `zcat /proc/config.gz > .config` | The board's configuration becomes ours |
| `scripts/config --module SPI_SPIDEV` | Change one setting: build `spidev` as a module |
| `ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-` | Build for ARM with Ubuntu's cross compiler (as in the earlier guides) |
| `LOCALVERSION=` | Don't add a `+` to the version. Without it the version would be `…-efc05d9+`, because the source is a git checkout, and the board would refuse the module. |
| `olddefconfig` | Fill in anything the configuration doesn't say, with defaults. It also adjusts the settings that depend on the compiler (ours is GCC 11 or 13; the image used GCC 16). |
| `modules_prepare` | Generate the headers and build tools that modules need, without building the kernel itself. Under a minute. |

`kernel.release` must print exactly what `uname -r` prints on the board:
**`6.18.35-yocto-s-patch-efc05d9`**.

### 5d. Build the module

```sh
make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- LOCALVERSION= \
    KCFLAGS=-fno-stack-protector KBUILD_MODPOST_WARN=1 drivers/spi/spidev.ko
modinfo drivers/spi/spidev.ko | grep vermagic
scp drivers/spi/spidev.ko root@evb-beaglebone.local:
```

| Part | Meaning |
| --- | --- |
| `drivers/spi/spidev.ko` | Build just this one module |
| `KBUILD_MODPOST_WARN=1` | The last build step (`modpost`) checks that every kernel function the module uses exists. It needs the built kernel's list of functions, which we don't have. This turns its complaints into warnings. |
| `KCFLAGS=-fno-stack-protector` | Build the module without stack-overflow canaries. Needed with Ubuntu 22.04's GCC 11. Our kernel keeps each task's canary in a place only GCC 12 or later can use. GCC 11 falls back to a global variable, `__stack_chk_guard`, which this kernel doesn't provide, so the module wouldn't load (`Unknown symbol __stack_chk_guard`). It's harmless with GCC 13 too, so the same command works on both. |

Expected: many lines like `WARNING: modpost: "kfree" [drivers/spi/spidev.ko]
undefined!`. They're the warnings `KBUILD_MODPOST_WARN` asked for: those
functions are in the board's kernel. Then `LD [M]  drivers/spi/spidev.ko`.

`vermagic` must be:

```
vermagic:       6.18.35-yocto-s-patch-efc05d9 preempt mod_unload ARMv7 p2v8
```

That's the module's "built for" label. The kernel compares it with its own
when loading.

### 5e. Install it on the board

```sh
mkdir -p /lib/modules/$(uname -r)/extra
cp ~/spidev.ko /lib/modules/$(uname -r)/extra/
depmod -a
```

| Command | Meaning |
| --- | --- |
| `/lib/modules/$(uname -r)/extra` | The usual place for modules added after the kernel was built |
| `depmod -a` | Rebuild the module index, so `modprobe spidev` finds it by name |

### 5f. Attach spidev to the device

`spidev` only attaches to devices whose name is on its own list of example
parts. `am13e230-avsbus` isn't on it, on purpose: the kernel's
documentation asks people to attach `spidev` with **`driver_override`**
instead of naming random parts in the device tree. That's a file in sysfs
that says "this device takes that driver, whatever its name":

```sh
echo spidev > /sys/bus/spi/devices/spi0.0/driver_override
modprobe spidev
echo spi0.0 > /sys/bus/spi/drivers_probe
ls -l /dev/spidev0.0
readlink /sys/bus/spi/devices/spi0.0/driver
```

| Command | Meaning |
| --- | --- |
| `echo spidev > …/driver_override` | `spi0.0` takes only the `spidev` driver |
| `modprobe spidev` | Load the module. On loading, it attaches to `spi0.0`. |
| `echo spi0.0 > /sys/bus/spi/drivers_probe` | "Look for a driver for `spi0.0` now." Needed when `spidev` was already loaded; harmless otherwise. |

Expected: `crw------- … 153, 0 … /dev/spidev0.0`, and the driver link ends
in `drivers/spidev`. `cat /proc/sys/kernel/tainted` stays `0`: the kernel
treats the module as its own, because it was built inside the kernel's
source tree.

This lasts until the next reboot. The service in section 10 repeats it at
every boot.

## 6. Talk to it by hand

### 6a. Build `spidev_test` on Ubuntu

The kernel source has a small SPI test tool, `tools/spi/spidev_test.c`. It
sends bytes you give it and prints what came back. Build it from the same
tree:

```sh
cd ~/bbb-avsbus/linux-yocto
mkdir -p ../spidev_test/include/linux/spi
cp include/uapi/linux/spi/spidev.h include/uapi/linux/spi/spi.h ../spidev_test/include/linux/spi/
arm-linux-gnueabihf-gcc -O2 -Wall -D_GNU_SOURCE -I ../spidev_test/include \
    -o ../spidev_test/spidev_test tools/spi/spidev_test.c
arm-linux-gnueabihf-strip ../spidev_test/spidev_test
scp ../spidev_test/spidev_test root@evb-beaglebone.local:
```

The two `cp` lines give it the kernel's own `spidev.h`, as its Makefile
does, rather than the older copy in Ubuntu's cross headers.

### 6b. Read the voltage target

Power the LaunchPad on. On the board:

```sh
chmod +x spidev_test
./spidev_test -D /dev/spidev0.0 -s 5000000 -H -v -p '\x70\x07\xFF\xFA\xFF\xFF\xFF\xFF'
```

| Option | Meaning |
| --- | --- |
| `-D /dev/spidev0.0` | The device |
| `-s 5000000` | Clock 5 MHz. The controller divides its 48 MHz clock by a whole number, so it runs at 48 / 10 = **4.8 MHz**. |
| `-H` | CPHA = 1. With CPOL left at 0, that's **SPI mode 1** |
| `-v` | Print what was sent (TX) and received (RX). Without it, nothing is printed. |
| `-p '…'` | The 8 bytes to send: the command `70 07 FF FA`, then `FF FF FF FF` while the response comes back |

`70 07 FF FA` is "read VOLTAGE, rail 0" (spec §7). Expected, at the
firmware's power-up state:

```
spi mode: 0x1
bits per word: 8
max speed: 5000000 Hz (5000 kHz)
TX | 70 07 FF FA FF FF FF FF __ __ …  |p.......|
RX | FF FF FF FF 14 03 E8 FF __ __ …  |........|
```

The response is the last 4 bytes, **`14 03 E8 FF`**:

| Bits | Value | Meaning |
| --- | --- | --- |
| 31:30 SlaveAck | `00` | Good CRC, data valid |
| 28:24 StatusResp | `0x14` | VDone (`0x10`) + AVSControl (`0x04`): the target is reached |
| 23:8 data | `0x03E8` = 1000 | 1000 mV |
| 7:3 | `11111` | Always ones |
| 2:0 CRC | `111` | The CRC of the other 29 bits |

The first 4 bytes are `FF`: the device sends nothing while the command is
still arriving.

### 6c. More reads

```sh
./spidev_test -D /dev/spidev0.0 -s 5000000 -H -v -p '\x71\x87\xFF\xFD\xFF\xFF\xFF\xFF'   # TEMPERATURE
./spidev_test -D /dev/spidev0.0 -s 5000000 -H -v -p '\x78\x07\xFF\xFF\xFF\xFF\xFF\xFF'   # MFR measured VOUT
./spidev_test -D /dev/spidev0.0 -s 5000000 -H -v -p '\x77\x07\xFF\xF8\xFF\xFF\xFF\xFF'   # STATUS
./spidev_test -D /dev/spidev0.0 -s 5000000 -H -v -p '\x77\x87\xFF\xFC\xFF\xFF\xFF\xFF'   # VERSION
```

Read the data from the middle two response bytes:
* **TEMPERATURE:** signed, 0.1 °C per step. `01 3A` = 314 = 31.4 °C. If the
  first byte of the response is `44` (SlaveAck `01`), the chip's sensor has
  no factory calibration, and the device doesn't report it (spec §3).
* **MFR VOUT:** what the ADC measures on the rail pin, in mV. Close to the
  target, e.g. `03 EA` = 1002 mV.
* **STATUS:** bit 15 (`80 00`) is VDone; other bits are warnings (spec §4.2).
* **VERSION:** `00 00`.

The last byte differs from read to read because its low 3 bits are the CRC.
Running `spidev_test` again a moment later always leaves more than the
2 ms pause the device needs between bursts (spec §1).

## 7. Build the driver on Ubuntu

The same steps as in the PMBus guide: Ubuntu's ARM cross compiler, sd-bus
headers from Ubuntu, and the board's own `libsystemd`.

### 7a. Tools and source

```sh
sudo apt install g++-arm-linux-gnueabihf libsystemd-dev wget g++
cd ~/bbb-avsbus
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main/beaglebone/am13e230-avsbus
wget $BASE/am13e230-avsbus.cpp $BASE/avsbus.hpp $BASE/sim-device.hpp $BASE/am13e230-avsbus.service
mkdir -p test && wget -P test $BASE/test/test-avsbus.cpp
```

**sd-bus.** Reuse the `sysroot` from the LED or PMBus guide:

```sh
cp -r ~/bbb-led-cpp/sysroot .
```

Otherwise, make it:

```sh
mkdir -p sysroot/include sysroot/lib
cp -r /usr/include/systemd sysroot/include/
scp root@evb-beaglebone.local:/usr/lib/libsystemd.so.0 sysroot/lib/
```

### 7b. Run the tests on the PC (optional, recommended)

```sh
g++ -std=c++17 -Wall -Wextra -I. -o test-avsbus test/test-avsbus.cpp && ./test-avsbus
```

Expected: `133 checks, 0 failed`. These check the frames against the spec's
own examples, and the firmware model against its rules.

### 7c. Compile for the board

```sh
arm-linux-gnueabihf-g++ -std=c++17 -Wall -Wextra -O2 -I sysroot/include \
    -o am13e230-avsbus am13e230-avsbus.cpp \
    -L sysroot/lib -l:libsystemd.so.0
arm-linux-gnueabihf-strip am13e230-avsbus
scp am13e230-avsbus am13e230-avsbus.service root@evb-beaglebone.local:
```

**On Ubuntu 22.04**, add `-Wl,--allow-shlib-undefined` to the end of the
first command, as in the LED guide (4e).

`file am13e230-avsbus` must say `ARM, EABI5`. It's about 34 KB.

## 8. Give OpenBMC a chassis (once)

Redfish lists sensors per chassis. **If you did the PMBus guide, the chassis
is already there.** Check on the board:

```sh
busctl tree xyz.openbmc_project.Inventory.Manager | grep chassis
```

If that prints `/xyz/openbmc_project/inventory/system/chassis`, skip to
section 9. Otherwise create it, as in
[PMBus guide section 6](hook-up-the-am13e230-pmbus-sensor.md#6-give-openbmc-a-chassis-once),
which explains each part:

```sh
busctl call xyz.openbmc_project.Inventory.Manager /xyz/openbmc_project/inventory \
    xyz.openbmc_project.Inventory.Manager Notify "a{oa{sa{sv}}}" 1 \
    /system/chassis 3 \
      xyz.openbmc_project.Inventory.Item 2 PrettyName s "BeagleBone Black" Present b true \
      xyz.openbmc_project.Inventory.Item.Chassis 1 Type s xyz.openbmc_project.Inventory.Item.Chassis.ChassisType.StandAlone \
      xyz.openbmc_project.Inventory.Decorator.Asset 2 Manufacturer s BeagleBoard.org Model s "BeagleBone Black"
```

## 9. Run the driver by hand

### 9a. First without the device: simulated

```sh
cd ~
chmod +x am13e230-avsbus
echo "temp=31.4 offset=2" > /tmp/avs-sim
./am13e230-avsbus --simulate --sim-file /tmp/avs-sim
```

Expected:

```
am13e230-avsbus: found AVSBus target on rail 0: version 0 (PMBus 1.3 Part III), target 1000 mV, transition rate 10/10 mV/us
am13e230-avsbus: serving /xyz/openbmc_project/sensors/voltage/AM13E230_VOUT and /xyz/openbmc_project/sensors/temperature/AM13E230_Die as xyz.openbmc_project.AM13E230AVSBus (simulated device, rail 0)
```

The control file `/tmp/avs-sim` sets the simulated conditions. It holds
words separated by spaces, read again every second:

| Word | Effect |
| --- | --- |
| `temp=31.4` | Die temperature in °C. 110 or more raises the device's OT warning. |
| `temp=none` | The temperature sensor is unavailable (the device answers "no action") |
| `offset=2` | Readback error in mV: measured VOUT = output + offset. More than 15 mV away from the target raises a voltage warning. |
| `absent` | The device stops answering |

A word that isn't in the file keeps its last value. Look at the result in 9c
and section 11, then stop it with **Ctrl-C**.

### 9b. With the real device

After sections 4 to 6:

```sh
./am13e230-avsbus
```

The defaults fit this guide's wiring: `/dev/spidev0.0`, rail 0. Expected:
the same two lines, ending in `(/dev/spidev0.0, rail 0)`. The first line
comes from the device's own VERSION, VOLTAGE and TRANSITION_RATE answers.

All the options:

| Option | Default | Meaning |
| --- | --- | --- |
| `--device PATH` | `/dev/spidev0.0` | The spidev device |
| `--speed-hz N` | `5000000` | The SPI clock to ask for (SPI0 gives 4.8 MHz) |
| `--rail N` | `0` | The device's rail number: the firmware's `CONFIG_AVS_RAIL_SELECT` |
| `--vout-name NAME` | `AM13E230_VOUT` | The voltage sensor's D-Bus name; Redfish shows it as `voltage_NAME` |
| `--temp-name NAME` | `AM13E230_Die` | The temperature sensor's name; Redfish: `temperature_NAME` |
| `--ot-warn C` | `110` | The device's OT warning level (`CONFIG_AVS_OT_WARN_DC`), shown as the temperature's upper warning |
| `--chassis PATH` | `/xyz/openbmc_project/inventory/system/chassis` | The chassis the sensors belong to |
| `--interval-ms N` | `1000` | How often to poll |
| `--simulate` | off | Use the software model instead of `/dev/spidev0.0` |
| `--sim-file F` | none | With `--simulate`: the control file |

### 9c. Look at it on D-Bus

In a second SSH session:

```sh
busctl tree xyz.openbmc_project.AM13E230AVSBus
busctl introspect xyz.openbmc_project.AM13E230AVSBus /xyz/openbmc_project/sensors/voltage/AM13E230_VOUT
busctl introspect xyz.openbmc_project.AM13E230AVSBus /xyz/openbmc_project/sensors/temperature/AM13E230_Die
busctl get-property xyz.openbmc_project.ObjectMapper \
    /xyz/openbmc_project/inventory/system/chassis/all_sensors xyz.openbmc_project.Association endpoints
```

`all_sensors` lists both sensors (plus the PMBus one, if it's running). The
properties, as in the test (rail at 1000 mV, die 31.4 °C):

| Object | Interface | Properties |
| --- | --- | --- |
| `…/voltage/AM13E230_VOUT` | `xyz.openbmc_project.Sensor.Value` | `Value d 1.002` (volts, measured), `Unit s "…Unit.Volts"`, `MinValue d 0`, `MaxValue d 3.3` |
| | `xyz.openbmc_project.Sensor.Threshold.Warning` | `WarningHigh d 1.015`, `WarningLow d 0.985` (target ± 15 mV), `WarningAlarmHigh b false`, `WarningAlarmLow b false` |
| | `…State.Decorator.Availability`, `…OperationalStatus` | `Available b true`, `Functional b true` |
| | `xyz.openbmc_project.Association.Definitions` | `"chassis" "all_sensors" "/xyz/openbmc_project/inventory/system/chassis"` |
| | **`beaglebone.AM13E230.AVSRail`** | `TargetVoltage d 1` (writable), `RiseRate y 10` (writable), `FallRate y 10` (writable), `VoltageDone b true`, `DACCode q 1241`, `StatusWord q 32768`, method `ResetVoltage()` |
| `…/temperature/AM13E230_Die` | `xyz.openbmc_project.Sensor.Value` | `Value d 31.4`, `Unit s "…Unit.DegreesC"`, `MinValue d -40`, `MaxValue d 150` |
| | `xyz.openbmc_project.Sensor.Threshold.Warning` | `WarningHigh d 110`, `WarningLow d nan` (none), alarms |
| | the same availability, status and association interfaces | |

**`beaglebone.AM13E230.AVSRail` isn't a standard OpenBMC interface.**
OpenBMC's standard interfaces have nothing for "set a regulator's voltage",
so the rail's controls get their own, named after this project. bmcweb
ignores it; you use it with `busctl` (section 12).

Stop the driver with **Ctrl-C** before section 10.

## 10. Start it at every boot

```sh
mkdir -p /usr/local/bin
cp ~/am13e230-avsbus /usr/local/bin/am13e230-avsbus
chmod 0755 /usr/local/bin/am13e230-avsbus
cp ~/am13e230-avsbus.service /etc/systemd/system/am13e230-avsbus.service
chmod 0644 /etc/systemd/system/am13e230-avsbus.service
systemctl daemon-reload
systemctl enable --now am13e230-avsbus.service
systemctl status am13e230-avsbus.service
```

Expected: `active (running)`, and in the log the `found AVSBus target` and
`serving …` lines.

The service file:

```ini
[Unit]
Description=AM13E230 AVSBus rail (user-space driver)
Wants=xyz.openbmc_project.ObjectMapper.service
After=xyz.openbmc_project.ObjectMapper.service xyz.openbmc_project.Inventory.Manager.service

[Service]
Type=dbus
BusName=xyz.openbmc_project.AM13E230AVSBus
# Hand the SPI device from the overlay to the spidev driver, which gives /dev/spidev0.0
ExecStartPre=/bin/sh -c 'echo spidev > /sys/bus/spi/devices/spi0.0/driver_override'
ExecStartPre=/sbin/modprobe spidev
ExecStartPre=/bin/sh -c 'echo spi0.0 > /sys/bus/spi/drivers_probe'
ExecStart=/usr/local/bin/am13e230-avsbus --device /dev/spidev0.0 --rail 0
ExecStartPost=/usr/bin/mapper wait /xyz/openbmc_project/sensors/voltage/AM13E230_VOUT
Restart=on-failure
RestartSec=5

[Install]
WantedBy=multi-user.target
```

| Line | Meaning |
| --- | --- |
| `Wants=`/`After=` | Start after the object mapper and the inventory manager, as in the PMBus guide |
| `Type=dbus`, `BusName=` | Count as started once the program owns its D-Bus name |
| The three `ExecStartPre=` | Section 5f's three commands, run before the driver, in order. If one fails, the service stops there. |
| `ExecStartPost=mapper wait …` | …and once the mapper has recorded the sensor |
| `Restart=on-failure`, `RestartSec=5` | If it fails, try again after 5 s |

**Why not load `spidev` the usual way?** Distributions load modules at boot
from `/etc/modules-load.d/`. Our image doesn't have the service that reads
it (`systemd-modules-load`), so the service file does it.

**If the device isn't connected or doesn't answer, the driver keeps
running.** The sensors show as unavailable and come back by themselves.
**If SPI0 itself is missing** (no overlay), the first `ExecStartPre` fails
with `…/spi0.0/driver_override: No such file or directory`. This image's
systemd gives up after 2 failed starts within 30 s; after fixing the cause,
run `systemctl reset-failed am13e230-avsbus.service` and start it again.

**To try the service without the device,** add an override that simulates:

```sh
mkdir -p /etc/systemd/system/am13e230-avsbus.service.d
printf '[Service]\nExecStartPre=\nExecStart=\nExecStart=/usr/local/bin/am13e230-avsbus --simulate --sim-file /var/avs-sim\n' \
    > /etc/systemd/system/am13e230-avsbus.service.d/simulate.conf
echo "temp=31.4 offset=2" > /var/avs-sim
systemctl daemon-reload && systemctl restart am13e230-avsbus.service
```

The empty `ExecStartPre=` and `ExecStart=` lines clear the originals, so it
needs no SPI at all. Remove the override with
`rm -r /etc/systemd/system/am13e230-avsbus.service.d`, then
`systemctl daemon-reload && systemctl restart am13e230-avsbus.service`.

## 11. See it in Redfish and the web UI

**Redfish**, from your PC (replace `BOARD` with the board's address):

```sh
curl -sk -u root:0penBmc https://BOARD/redfish/v1/Chassis/chassis/Sensors
curl -sk -u root:0penBmc https://BOARD/redfish/v1/Chassis/chassis/Sensors/voltage_AM13E230_VOUT
curl -sk -u root:0penBmc https://BOARD/redfish/v1/Chassis/chassis/Sensors/temperature_AM13E230_Die
```

As they appeared in the test:

```json
{
  "@odata.id": "/redfish/v1/Chassis/chassis/Sensors/voltage_AM13E230_VOUT",
  "@odata.type": "#Sensor.v1_11_1.Sensor",
  "Id": "voltage_AM13E230_VOUT",
  "Name": "AM13E230 VOUT",
  "Reading": 1.002,
  "ReadingRangeMax": 3.3,
  "ReadingRangeMin": 0.0,
  "ReadingType": "Voltage",
  "ReadingUnits": "V",
  "Status": { "Health": "OK", "State": "Enabled" },
  "Thresholds": {
    "LowerCaution": { "Reading": 0.985 },
    "UpperCaution": { "Reading": 1.015 }
  }
}
```

```json
{
  "@odata.id": "/redfish/v1/Chassis/chassis/Sensors/temperature_AM13E230_Die",
  "@odata.type": "#Sensor.v1_11_1.Sensor",
  "Id": "temperature_AM13E230_Die",
  "Name": "AM13E230 Die",
  "Reading": 31.4,
  "ReadingRangeMax": 150.0,
  "ReadingRangeMin": -40.0,
  "ReadingType": "Temperature",
  "ReadingUnits": "Cel",
  "Status": { "Health": "OK", "State": "Enabled" },
  "Thresholds": {
    "LowerCaution": { "Reading": null },
    "UpperCaution": { "Reading": 110.0 }
  }
}
```

**The web UI:** log in, then **Hardware status → Sensors**.

![Sensors page: AM13E230 Die 31.4 Cel and AM13E230 VOUT 1.202 V, both OK](am13e230-avsbus/images/webui-avsbus-ok.png)

How each layer names the same thing:

| Device (spec) | D-Bus | Redfish | Web UI column |
| --- | --- | --- | --- |
| MFR VOUT (group 1, type 0), mV | voltage `Value`, volts | `Reading`, `ReadingUnits: V` | Current value |
| VOLTAGE (type 0), the target | `TargetVoltage`; `WarningLow`/`High` = target ∓ 15 mV | `Thresholds.LowerCaution` / `UpperCaution` | Lower / Upper warning |
| Status bit 13 `VOUT_UV` | voltage `WarningAlarmLow` | `Status.Health: Warning` | Status |
| MFR status bit 3 (outside ± 15 mV), not below | voltage `WarningAlarmHigh` | `Status.Health: Warning` | Status |
| TEMPERATURE (type 3), 0.1 °C | temperature `Value`, °C | `Reading`, `ReadingUnits: Cel` | Current value |
| OT warning level, 110.0 °C | temperature `WarningHigh` | `Thresholds.UpperCaution` | Upper warning |
| Status bit 12 `OT` | temperature `WarningAlarmHigh` | `Status.Health: Warning` | Status |
| No answer; or SlaveAck `01` for that value | `Available false`, `Value` NaN | `State: UnavailableOffline`, `Reading: null` | Status |
| VDone, TRANSITION_RATE, DAC code, the status word | `beaglebone.AM13E230.AVSRail` | not shown | not shown |

## 12. Move the rail, and try the warnings and faults

### 12a. Set the voltage

```sh
busctl set-property xyz.openbmc_project.AM13E230AVSBus \
    /xyz/openbmc_project/sensors/voltage/AM13E230_VOUT \
    beaglebone.AM13E230.AVSRail TargetVoltage d 1.2
```

The driver writes VOLTAGE (write and commit, spec §3) with 1200 mV. The log
says `target set to 1200 mV`. Within a second:
* Redfish `Reading` is about 1.2, and the thresholds move to 1.185 / 1.215;
* a multimeter on **J3-30** (to GND) shows about 1.2 V.

The other controls:

```sh
V=/xyz/openbmc_project/sensors/voltage/AM13E230_VOUT
busctl set-property xyz.openbmc_project.AM13E230AVSBus $V beaglebone.AM13E230.AVSRail RiseRate y 5
busctl set-property xyz.openbmc_project.AM13E230AVSBus $V beaglebone.AM13E230.AVSRail FallRate y 5
busctl call xyz.openbmc_project.AM13E230AVSBus $V beaglebone.AM13E230.AVSRail ResetVoltage
busctl get-property xyz.openbmc_project.AM13E230AVSBus $V beaglebone.AM13E230.AVSRail TargetVoltage VoltageDone DACCode
```

| Control | Effect |
| --- | --- |
| `RiseRate`, `FallRate` (`y` = one byte, 0–255) | How fast the output moves, in mV per µs; `0` = jump at once. The driver reads the other byte first, so setting one keeps the other. |
| `ResetVoltage` | VOLTAGE_RESET: back to the power-up 1000 mV |
| `VoltageDone` | VDone: the target is reached and the readback agrees within ± 15 mV. False for about 10 ms after a change (the ramp, then 8 ms of settling). |

**Limits:** the device clamps targets to 100–3000 mV (spec §3). Setting
`3.3` gives 3000 mV, and the log says `target 3300 mV asked, device holds
3000 mV (clamped)`, then `device clamped a VOLTAGE write to its limits`.
`busctl` reads a negative number as an option, so write `d -- -1`; the
driver refuses it (`out of range: -1 V`).

### 12b. Warnings and faults with the simulator

On real hardware, the warnings need a die above 110 °C or a rail that can't
hold its voltage, so they're best tried with the simulator (9a, or the
service override in section 10). Write to the control file:

| `echo … > /var/avs-sim` | Redfish result (from the test) |
| --- | --- |
| `temp=112` | Die: Reading 112.0, Health **Warning** |
| `temp=none` | Die: Reading null, State **UnavailableOffline** |
| `offset=-30` | VOUT: Reading 0.97, Health **Warning** (`WarningAlarmLow`: below target − 15 mV) |
| `offset=30` | VOUT: Reading 1.03, Health **Warning** (`WarningAlarmHigh`) |
| `absent` | Both: Reading null, **UnavailableOffline**; the log says `no response (SData stays high)` |
| `temp=31.4 offset=2` | Back to normal; the log says `reading again` |

![Both sensors at Warning: die 112.5 Cel over 110, VOUT 1.17 V under 1.185](am13e230-avsbus/images/webui-avsbus-warning.png)

**Unplugged, for real:** pull the SData wire. Within a second both sensors
show `UnavailableOffline`, and the log says `no response (SData stays high)
for command 0x7007FFFA`. Put it back and the log says `reading again`.

## 13. How the driver works

**[`avsbus.hpp`](am13e230-avsbus/avsbus.hpp)** is the protocol, straight
from the spec:
* **`crc3()`** is the spec's reference CRC (§2): polynomial x³ + x + 1 over
  bits 31:3. `makeCommand()` builds a command frame with it;
  `decodeResponse()` splits a response.
* **`transact()`** is one transaction: the 4 command bytes and 4 bytes of
  `FF`, sent in one full-duplex transfer; the response is the last 4 bytes.
* **`request()`** checks every response before it is used:
  * the fixed bits must be right (bit 29 = 0, bits 7:3 = `11111`). An
    unconnected SData line reads all ones and fails this, so it's reported as
    `no response`, not as data;
  * the CRC must match. A damaged response is retried, up to 3 times. That's
    also right for a damaged *command*: this target then doesn't run it and
    inverts the response's CRC (spec §8), so the retry is the first time it
    runs;
  * SlaveAck `11` (invalid request: wrong rail, unsupported type) is an
    error. SlaveAck `01` (no action) means "unavailable": `read()` returns
    false and the sensor shows as unavailable.

**[`am13e230-avsbus.cpp`](am13e230-avsbus/am13e230-avsbus.cpp)** is the
driver:
* **`SpidevTransport`**: opens `/dev/spidev0.0`, sets SPI mode 1, 8-bit
  words and the speed, then sends each transaction with one
  `ioctl(fd, SPI_IOC_MESSAGE(1), …)`. Before each one it makes sure the
  clock has been stopped for **2.5 ms**. The device re-aligns its framing
  after any pause of 2 ms or more (spec §1), so a stray clock edge can never
  damage more than one transaction.
* **`poll()`**, every second: VOLTAGE (the target, and VDone from
  StatusResp), MFR VOUT, TEMPERATURE, STATUS, MFR DAC code and
  TRANSITION_RATE. That's 6 transactions, about 20 ms in all.
  * The status word's latched bits become the alarms, then the driver
    **clears the bits it saw** (write 1 to clear, spec §4.2). The device sets
    them again while the condition lasts, so the alarms follow the current
    state.
  * The two one-off events, "a write was clamped" and "bus error", are
    logged when they appear.
  * Any communication error marks both sensors unavailable and logs the
    problem once; the next poll tries again.
* **D-Bus:** as in the PMBus driver: sd-bus vtables, `PropertiesChanged`
  only on real changes, the object manager at `/xyz/openbmc_project/sensors`
  (where bmcweb reads sensor values), and the bus name
  `xyz.openbmc_project.AM13E230AVSBus`.
* **The thresholds are read-only.** They describe what the device itself
  checks (± 15 mV, 110 °C), so changing them on D-Bus would change nothing
  on the device.

**[`sim-device.hpp`](am13e230-avsbus/sim-device.hpp)** models the firmware
from the spec: the ramp at the transition rate, the 8 ms settling before
VDone, the ± 15 mV check, the OT check, latched status bits,
write-1-to-clear, write-and-hold, clamping, StatusResp taken before the
command runs, the inverted CRC after a damaged command, and back-to-back
commands. It's only as correct as my reading of the spec. The real device
decides.

## 14. Troubleshooting

| Symptom | Likely cause | What to do |
| --- | --- | --- |
| After the reboot, `spi@0/status` still says `disabled`, no `spi0.0` | The overlay wasn't applied | Check `cat /boot/extlinux/extlinux.conf` (the `fdtoverlays` line under `fdtdir /`) and `ls /boot/avsbus-spi0.dtbo`. On the serial console, U-Boot prints `Retrieving file: /avsbus-spi0.dtbo`, or why it failed. |
| Service log: `…/spi0.0/driver_override: No such file or directory` | The same: no SPI0 device | As above; then `systemctl reset-failed am13e230-avsbus.service` |
| `modprobe: FATAL: Module spidev not found` | `spidev.ko` isn't in `/lib/modules/$(uname -r)/extra`, or `depmod -a` wasn't run | Section 5e |
| `modprobe: ERROR: could not insert 'spidev': Exec format error`; `dmesg` says `version magic … should be …` | The module was built for a different version string | `kernel.release` must equal `uname -r` (section 5c): check `LOCALVERSION=` and the `.config` |
| `dmesg`: `Unknown symbol __stack_chk_guard` | Built with GCC 11 without `KCFLAGS=-fno-stack-protector` | Section 5d |
| `dmesg`: other `Unknown symbol` lines | The source isn't the board's commit | Section 5b: the commit must match the end of `uname -r` |
| No `/dev/spidev0.0` | `spidev` loaded but not attached | Section 5f, all three commands, in order |
| `spidev_test`: RX all `FF` | Nothing answers on SData | LaunchPad powered and running? SData on P9_21, MData on P9_18 (not swapped)? Ground connected? |
| `spidev_test`: RX all `00` | SData held low | Wiring; the LaunchPad's firmware may be stopped |
| Driver log: `response CRC error` or `malformed response`, often | Damaged frames | Shorter wires, ground next to the signals; check the clock pin's value is `00000020` (section 4d). To diagnose, try `--speed-hz 2000000`: the device is clocked by us and should not mind slower, but the spec only names 5 MHz. |
| Driver log: `device rejected command … (SlaveAck 11)` at start | Wrong rail number | `--rail` must match the firmware's `CONFIG_AVS_RAIL_SELECT` |
| Driver log: `device saw a bus error`, now and then | The device saw a bad CRC or lost framing; our retry handled it | Nothing, unless it's frequent: then as for CRC errors |
| Temperature `UnavailableOffline`, voltage fine | The chip's temperature sensor has no factory calibration; the device answers "no action" (spec §3) | Nothing to fix on the BMC side |
| `error: request bus name: File exists` | Another copy is running (e.g. 9a still open) | Ctrl-C it, or `killall am13e230-avsbus` |
| Service: `Start request repeated too quickly` | It failed twice within 30 s | Fix the cause (`journalctl -u am13e230-avsbus -b`), then `systemctl reset-failed am13e230-avsbus.service` |
| Redfish `/Chassis` empty, or the chassis has no sensors | No chassis, or the `--chassis` path doesn't match | Section 8; check `all_sensors` (9c) |

## 15. The standard OpenBMC way, after a rebuild

With an image rebuild, sections 4 and 5 become part of the image:

| Here | In a rebuilt image |
| --- | --- |
| The overlay on `/boot`, and the `extlinux.conf` line | The same overlay, installed by a recipe in the machine layer (`meta-evb/meta-evb-beaglebone`). Or SPI0 turned on in a device tree patch to the kernel. |
| `spidev.ko` built by hand | One line in a kernel configuration fragment: `CONFIG_SPI_SPIDEV=y` |
| `driver_override` in the service | Stays: it's the kernel's documented way to attach `spidev` to a device |
| `am13e230-avsbus` copied by hand | A recipe that builds and installs it, with its service |

**The driver itself would stay a user-space program.** Linux has no AVSBus
driver framework, and OpenBMC's sensor daemons (dbus-sensors) don't speak
AVSBus. In servers, AVSBus normally runs between the processor and its
voltage regulator, and the BMC watches the regulator over PMBus instead.
So a program like this one is the usual way for a BMC to drive AVSBus
directly. bmcweb and the web UI see standard sensor objects either way.

## 16. Remove it

The driver and its service:

```sh
systemctl disable --now am13e230-avsbus.service
rm -rf /etc/systemd/system/am13e230-avsbus.service /etc/systemd/system/am13e230-avsbus.service.d
rm /usr/local/bin/am13e230-avsbus
systemctl daemon-reload
```

The `spidev` module:

```sh
rmmod spidev
rm /lib/modules/$(uname -r)/extra/spidev.ko
depmod -a
```

The overlay (SPI0 goes back to off after the reboot):

```sh
cp /boot/extlinux/extlinux.conf.orig /boot/extlinux/extlinux.conf
rm /boot/avsbus-spi0.dtbo /boot/extlinux/extlinux.conf.orig
sync
reboot
```

The chassis is shared with the PMBus guide; to remove it, see
[PMBus guide section 14](hook-up-the-am13e230-pmbus-sensor.md#14-remove-it).
Optionally delete the copies in the home folder:
`rm ~/am13e230-avsbus ~/am13e230-avsbus.service ~/spidev.ko ~/spidev_test ~/avsbus-spi0.dtbo`.

## 17. How it was tested

**On the PC:** [`test/test-avsbus.cpp`](am13e230-avsbus/test/test-avsbus.cpp),
**133 checks, 0 failed**:
* the CRC and fixed bits of all 24 frames in spec §7, and IBM's
  `0x7007FFF8` → `7007FFFA` example;
* each of the 11 commands in spec §7 built from its fields, bit for bit;
* **spec §7 replayed against the firmware model: all 12 responses identical
  to the spec's**;
* the model's rules: SlaveAck `01` and `11` cases, broadcast writes, the
  ramp and the 8 ms settling before VDone, clamping and write-1-to-clear,
  write-and-hold, the ± 15 mV warnings in both directions, the 110 °C
  warning, a damaged command (not run, CRC inverted), lost framing,
  back-to-back commands, and the control file;
* the host side: a damaged response retried; no response reported as
  `no response (SData stays high)`; repeated damage giving up after 3
  retries.

**The overlay:** compiled with `dtc` 1.7.0, then applied with `fdtoverlay`
to the image's own `am335x-boneblack.dtb`. The merged tree differs from the
original only by the new pin group, SPI0's `okay`, its pin reference and the
`avsbus@0` node. U-Boot 2026.04's source (`boot/pxe_utils.c`) was checked for
how it handles `fdtoverlays`; the image's U-Boot has overlay support built
in (its messages are in `u-boot.img`).

**The kernel module:** built from linux-yocto `efc05d9`, with the board's
own configuration, by the commands in section 5. Built twice: with Ubuntu
24.04's GCC 13, and with GCC 11 as on Ubuntu 22.04. GCC 11 without
`-fno-stack-protector` produced a module needing `__stack_chk_guard`, which
is why section 5d has it.

**On the released image** (`beaglebone-20261004-0244`, its own 6.18 kernel)
**in QEMU**. QEMU's ARM board has no McSPI, so a **test-only kernel module**
stood in for the overlay and SPI0. It's a software SPI controller, bus 0,
with a simple AVSBus device model behind chip select 0, named `spi0.0` /
`spi:am13e230-avsbus` like the overlay's device. It isn't part of the guide.

| Check | Result |
| --- | --- |
| `zcat /proc/config.gz` | `# CONFIG_SPI_SPIDEV is not set` |
| `spidev.ko` (GCC 11 and GCC 13) | Loads, taint 0, `vermagic` matches |
| Section 5e and 5f, as written | `/dev/spidev0.0` appears; driver `spidev` |
| Section 6b, `spidev_test` | `RX \| FF FF FF FF 14 03 E8 FF`; the controller saw mode 1, 8 bits, 5 000 000 Hz, 8 bytes |
| Driver start through `/dev/spidev0.0` | `found AVSBus target on rail 0: version 0 (PMBus 1.3 Part III), target 1000 mV, transition rate 10/10 mV/us` |
| D-Bus, mapper, association | As in 9c; `all_sensors` lists both sensors |
| Redfish | As in section 11 |
| `TargetVoltage` 1.2, then 3.3 | Reading 1.202; then device holds 3000 mV, both clamp log lines |
| `RiseRate` 5, `ResetVoltage` | Rate 5/10; back to 1000 mV |
| `TargetVoltage d -- -1`; `RiseRate y 300` | Refused: `out of range: -1 V`; `busctl` refuses 300 for a byte |
| Die 112.5 °C, back to 31.4 | Health Warning, then OK |
| Readback −30 mV, +30 mV, back | Warning with `WarningAlarmLow`; Warning with `WarningAlarmHigh`; OK |
| Device "unplugged", then back | `UnavailableOffline` for both; `reading again` |
| One damaged response | Reading unchanged; log `1 damaged response(s) so far, each retried` |
| Service enabled, then a reboot | Started by itself: `modprobe`, `driver_override`, the driver; Redfish read 1.002 V about a minute after boot |
| Service without SPI0 (stand-in not loaded) | Fails at the first `ExecStartPre` with the `driver_override` message, gives up after 2 tries |
| The simulate override (section 10), and section 12b's table | As in the table |
| Section 4c's `extlinux.conf` edit, with the image's busybox `sed` | The line lands under `fdtdir /`; the undo in section 16 restores the original |
| Section 16's removal | Service, module and `/dev/spidev0.0` gone; Redfish lists no sensors |
| Web UI, Hardware status → Sensors | The two screenshots in this guide |

**Not tested:** U-Boot applying the overlay on a real board, the SPI0 pins
and McSPI controller, and the real device. That's sections 3 to 6 on your
boards. If something there doesn't match, send me what section 4d and
`spidev_test` print.
