# SK-AM62: what to read, and in what order

> **All of these are first drafts.** The image has booted in a
> virtual machine, but not on a real board yet. Each guide says at the top what has been checked and
> what hasn't. When something on your board differs, note what it prints, and
> the guide gets corrected.

## Read these, in this order

| # | Guide | What you have at the end |
| --- | --- | --- |
| 1 | [`README.md`](README.md) | The right image for your board on an SD card, and the board booting it |
| 2 | [`connecting-from-a-pc.md`](connecting-from-a-pc.md) | Serial console, SSH, the web UI and Redfish from Ubuntu or Windows |
| 3 | [`device-tree-overlays.md`](device-tree-overlays.md) | How to tell Linux about extra hardware without rebuilding. Guides 4, 5 and 7 use it. |
| 4 | [`show-the-boards-own-sensors.md`](show-the-boards-own-sensors.md) | **The first real sensors in Redfish, with nothing to wire**: the board has 2 temperature and 6 power sensors fitted |
| 5 | [`leds-and-gpio.md`](leds-and-gpio.md) | The web UI's identify switch blinking a real LED; GPIO pins from the shell and from C |
| 6 | [`hook-up-the-am13e230-pmbus-sensor.md`](hook-up-the-am13e230-pmbus-sensor.md) | Your LaunchPad's PMBus temperature sensor in Redfish |
| 7 | [`hook-up-the-am13e230-avsbus-rail.md`](hook-up-the-am13e230-avsbus-rail.md) | Your LaunchPad's AVSBus rail in Redfish |
| 8 | [`running-from-the-emmc.md`](running-from-the-emmc.md) | The board booting without an SD card, and the plan for firmware updates from the web UI |

## The BeagleBone guides that apply as they are

They explain OpenBMC itself, so they fit this board too:

| Guide | Note |
| --- | --- |
| [`description-of-tools.md`](../beaglebone/description-of-tools.md) | Yocto, BitBake, layers, recipes |
| [`cheatsheets/`](../beaglebone/cheatsheets/README.md) | The one-page diagrams |
| [`web-ui-explained.md`](../beaglebone/web-ui-explained.md) | The web UI, page by page |
| [`redfish-dashboard/`](../beaglebone/redfish-dashboard/README.md) | Point it at `evb-am62.local`. It shows whatever sensors the BMC has. |

## What's different from the BeagleBone

Keep this at hand when you follow a BeagleBone guide on this board:

| | BeagleBone Black | SK-AM62 |
| --- | --- | --- |
| Host name | `evb-beaglebone.local` | `evb-am62.local` |
| Processor | 32-bit ARM | **64-bit ARM** |
| Cross compiler on Ubuntu | `arm-linux-gnueabihf-g++` | `aarch64-linux-gnu-g++` (package `g++-aarch64-linux-gnu`) |
| For kernel modules | `ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-` | `ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-` |
| Serial console | 6-pin header, 3.3 V cable | Micro-USB **J15**, `ttyS2` in Linux |
| SD card / eMMC in Linux | `mmcblk0` / `mmcblk1` | `mmcblk1` / `mmcblk0` (**the other way round**) |
| Kernel and device tree | On the FAT partition | In `/boot` on the main partition |
| Adding an overlay | `extlinux.conf` | `uEnv.txt` |
| LEDs in `/sys/class/leds` | None (no kernel driver) | Yes, so no stand-in program is needed |
| `spidev`, and drivers for common sensor chips | Not in the image | In the image, as modules |
| I2C bus for wiring | `/dev/i2c-2` on P9 | `/dev/i2c-2` on J3 |
| SPI bus for wiring | `/dev/spidev0.0` on P9 | `/dev/spidev1.0` on J3 |

A program built for the BeagleBone doesn't run here (`Exec format error` or
`not found`), and the other way round. Compile it again; the source is the same.

![The 40-pin header and where the guides connect](images/header-j3.svg)

The pin list is from table 2-28 of
[TI's guide (SPRUJ40)](https://www.ti.com/lit/pdf/spruj40).

## Not written yet

* A device or host USB network link (the BeagleBone's USB NCM guides).
* Serial-over-LAN, event logs and an editable asset tag.
* The `fuart` driver on 64-bit ARM. Its source has nothing specific to 32-bit
  ARM, but it hasn't been built or run for this board.
