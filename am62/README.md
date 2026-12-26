# OpenBMC on the TI SK-AM62

OpenBMC for the TI AM62x starter kit: how it's put together, how to get the
image, and how to boot it. This is the first guide of the folder;
[`START-HERE.md`](START-HERE.md) lists the others in reading order.

> **Status: not booted on a real board yet.** The configuration has been
> checked with BitBake (see [section 8](#8-what-has-been-checked)). QEMU can't
> emulate the AM62x, so the first boot has to happen on your board. Keep the
> serial console connected for it, and save what it prints.
>
> Board facts here (switches, connectors, chip types) come from TI's
> [SK-AM62 User's Guide (SPRUJ40)](https://www.ti.com/lit/pdf/spruj40) and
> from U-Boot's and Linux's source.

## Contents

1. [Which board do you have?](#1-which-board-do-you-have)
2. [What you need](#2-what-you-need)
3. [Get the image and write it to an SD card](#3-get-the-image-and-write-it-to-an-sd-card)
4. [Set the boot switches](#4-set-the-boot-switches)
5. [Connect the serial console and boot](#5-connect-the-serial-console-and-boot)
6. [How it boots](#6-how-it-boots)
7. [How the support is built](#7-how-the-support-is-built)
8. [What has been checked](#8-what-has-been-checked)
9. [Troubleshooting](#9-troubleshooting)
10. [What doesn't work, and what's next](#10-what-doesnt-work-and-whats-next)

---

## 1. Which board do you have?

This matters, because the chip on the board comes in different **security
types**, and the very first file it loads (`tiboot3.bin`) must match. With the
wrong one the board stays completely silent.

| Name on the board or box | Board number (PROC…) | Chip type | Image to use |
| --- | --- | --- | --- |
| **SK-AM62** or SK-AM62-P1 | PROC114E1, E2, E3 / PROC142E1 | **GP** (general purpose) | `…-evb-am62-gp.wic.xz` |
| **SK-AM62B** or SK-AM62B-P1 | PROC114A / PROC142A, B | **HS-FS** (security features present, not locked) | `…-evb-am62.wic.xz` |

TI's web page for all of these is titled "SK-AM62", so go by the label on the
board itself. If you can't tell, try one image; if the serial console shows
nothing at all, try the other. A wrong image does no harm. Once the right one
starts, U-Boot prints the type, for example `SoC:   AM62X SR1.0 GP`.

The two images are identical except for that one file.

SK-AM62-LP and SK-AM62-SIP are different boards with other memory. These
images are not for them.

## 2. What you need

* The board, and a **microSD card** of 4 GB or more.
* A **USB-C power supply** that can give 5 V to 15 V at 3 A. A PC's USB port may
  not be enough.
* A **micro-USB cable that carries data** (not a charge-only one), for the
  serial console.
* An **Ethernet cable**, to your router or straight to your PC.

## 3. Get the image and write it to an SD card

Download these from the newest `am62-…` release on the
[Releases page](https://github.com/nimeskan/openbmc/releases):

| File | What it is |
| --- | --- |
| `obmc-phosphor-image-evb-am62-gp.wic.xz` | SD card image for **GP** boards (SK-AM62) |
| `obmc-phosphor-image-evb-am62.wic.xz` | SD card image for **HS-FS** boards (SK-AM62B) |
| `obmc-phosphor-image-evb-am62.wic.bmap` | Block map for `bmaptool`. Only fits the HS-FS image. |
| `SHA256SUMS` | Checksums, to confirm the downloads aren't damaged |

**Windows, macOS or Linux:** open [balenaEtcher](https://etcher.balena.io/),
pick the `.wic.xz` file (no need to unpack it) and the SD card, and flash.

**Ubuntu, from a terminal:** find the card's name as in
[step 3 of the BeagleBone flashing guide](../beaglebone/flashing-the-sd-card-on-ubuntu.md#step-3-find-the-sd-cards-device-name),
then write it. **This erases everything on that disk**, so be sure of the name:

```sh
xzcat obmc-phosphor-image-evb-am62-gp.wic.xz | sudo dd of=/dev/sdX bs=4M conv=fsync status=progress
```

| Part | Meaning |
| --- | --- |
| `xzcat FILE` | Unpack the image and pass it on, without saving it |
| `of=/dev/sdX` | Where to write: replace `sdX` with your card's name |
| `bs=4M` | Write 4 MB at a time, which is faster than the default |
| `conv=fsync` | Only finish once everything is really on the card |

## 4. Set the boot switches

Two rows of eight small switches tell the chip where to boot from. With the
board **unpowered**, set them for **SD card**:

| Switch (label on the board) | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **SW3** (boot mode bits 0-7) | ON | ON | off | off | off | off | ON | off |
| **SW2** (boot mode bits 8-15) | off | ON | off | off | off | off | off | off |

* SW3 1-3 say the board's clock is 25 MHz, SW3 4-7 choose "MMC/SD card", and
  SW2 2 chooses the SD slot rather than the eMMC.
* TI's drawing also has SW2 5 ON. That only sets Ethernet as the fallback if the
  card doesn't boot, so either position works.
* TI's text calls the pair SW1 and SW2, and its drawing SW3 and SW2. Go by the
  **ON** marking and the numbers printed on the switches.
* This is for board revision E2 and later. On a PROC114**E1** the switches are
  the other way round: use figure 2-20 of
  [TI's guide](https://www.ti.com/lit/pdf/spruj40).

## 5. Connect the serial console and boot

1. Put the SD card in the microSD slot.
2. Connect the micro-USB cable from your PC to **J15** (the UART port). The
   other micro-USB port, J16, is the XDS110 debug probe, not the console.
   J15 is powered by your PC, so it works before the board is switched on.
3. Your PC now has **four** new serial ports. The **first** is the console:

   | PC | Port | Open it with |
   | --- | --- | --- |
   | Ubuntu | `/dev/ttyUSB0` (the first new one) | `picocom -b 115200 /dev/ttyUSB0` |
   | Windows | The lowest new COM number in Device Manager | PuTTY: Serial, that COM port, speed 115200 |

4. Connect Ethernet to either port.
5. Plug the power supply into **J11** (the power-only USB-C port). LED LD10
   lights up, and text should appear on the console within a second or two.
6. Wait for `evb-am62 login:`. Log in as **`root`** with password **`0penBmc`**
   (a zero, not the letter O). Change it with `passwd`.
7. Find the address with `ip addr`, then open `https://<address>/` or
   `https://evb-am62.local/`, and log in with the same user and password.

More on the console, a direct cable to your PC, SSH and Redfish:
[`connecting-from-a-pc.md`](connecting-from-a-pc.md).

## 6. How it boots

![SD card layout and boot sequence of the SK-AM62](images/boot-sequence.svg)

The BeagleBone needs two boot files. The AM62x needs three, because two kinds
of processor core take part:

| # | File | Runs on | What it does |
| --- | --- | --- | --- |
| 1 | (in the chip) boot ROM | Cortex-R5 | Reads the switches and loads `tiboot3.bin` from the card's first partition |
| 2 | `tiboot3.bin` | Cortex-R5 | Starts TI's security firmware (TIFS), sets up the DDR memory, and loads `tispl.bin` |
| 3 | `tispl.bin` | Cortex-A53 | Holds Trusted Firmware-A, OP-TEE, the power-management firmware and a small U-Boot (SPL), which loads `u-boot.img` |
| 4 | `u-boot.img` | Cortex-A53 | The full U-Boot. Loads the kernel and device tree from the second partition and starts Linux |
| 5 | `/boot/Image`, `/boot/dtb/ti/k3-am625-sk.dtb` | Cortex-A53 | Linux 6.18, then systemd and OpenBMC |

**Changing U-Boot settings without rebuilding:** U-Boot reads a text file
called `uEnv.txt` from the first partition, if there is one. That's how device
tree overlays are added: see
[`device-tree-overlays.md`](device-tree-overlays.md).

## 7. How the support is built

It follows the way OpenBMC adds any board: TI's own board support layer, plus a
small machine layer under `meta-evb`. No existing OpenBMC file was changed.

| Added | What it is |
| --- | --- |
| [`upstream-layers/meta-ti/`](../upstream-layers/meta-ti/), and the `meta-ti` shortcut | TI's official Yocto layer, unmodified (branch `wrynose`; the exact commit is in its `IMPORT` file) |
| [`meta-evb/meta-evb-ti/meta-evb-am62/`](../meta-evb/meta-evb-ti/meta-evb-am62/) | The OpenBMC machine layer for this board |
| [`…/conf/machine/evb-am62.conf`](../meta-evb/meta-evb-ti/meta-evb-am62/conf/machine/evb-am62.conf) | **The machine.** Takes TI's `am62xx-evm` and OpenBMC's evaluation-board settings, leaves out display, sound and PCI, and installs the kernel's modules |
| [`…/conf/machine/evb-am62-k3r5.conf`](../meta-evb/meta-evb-ti/meta-evb-am62/conf/machine/evb-am62-k3r5.conf) | The same board seen from its R5 core. BitBake uses it by itself to build `tiboot3.bin` |
| [`…/recipes-phosphor/inventory/`](../meta-evb/meta-evb-ti/meta-evb-am62/recipes-phosphor/inventory/) | Links the board's own sensors to the chassis, so Redfish can list them |
| [`…/conf/templates/default/`](../meta-evb/meta-evb-ti/meta-evb-am62/conf/templates/default/) | The starting configuration `. setup evb-am62` copies into a new build folder |
| [`.github/workflows/build-am62.yml`](../.github/workflows/build-am62.yml) | The cloud build: Actions tab → *Build SK-AM62 image* → *Run workflow* |
| [`make-gp-image.sh`](make-gp-image.sh) | Makes the GP image from the normal one by swapping `tiboot3.bin` |

### Build it yourself

On an Ubuntu 24.04 PC with about 100 GB free (see
[the BeagleBone build script](../beaglebone/build-beaglebone.sh) for the
packages to install):

```sh
git clone https://github.com/nimeskan/openbmc.git
cd openbmc
. setup evb-am62                 # makes build/evb-am62 and goes into it
bitbake obmc-phosphor-image
```

The result is in `deploy-ti/images/evb-am62/` inside the build folder. (TI's
layer uses `deploy-ti/`, not the usual `tmp/deploy/`.) For a GP board, then
run:

```sh
sudo apt install mtools fdisk
D=deploy-ti/images/evb-am62
../../am62/make-gp-image.sh $D/obmc-phosphor-image-evb-am62.wic.xz evb-am62-gp.wic.xz
```

## 8. What has been checked

| Check | Result |
| --- | --- |
| `upstream-layers/meta-ti` against TI's repository | Identical, apart from the added `IMPORT` note |
| Yocto series | meta-ti's `wrynose` branch supports the series this OpenBMC tree accepts |
| `. setup` lists `evb-am62` | Yes |
| BitBake loads the configuration | Yes, no errors |
| Dry run of the whole image (`bitbake -n obmc-phosphor-image`) | All 8,392 tasks resolve, including the R5 boot stage; no display or GPU packages |
| `make-gp-image.sh` on a small made-up card image | Swaps `tiboot3.bin` and leaves the other files alone |
| U-Boot's source: do `tispl.bin` and `u-boot.img` work on both chip types? | Yes. On a GP chip it skips the signature in front of them. |
| Building only the boot loaders (`tiboot3.bin`, `tispl.bin`, `u-boot.img`) | Built without errors, for GP and HS-FS. U-Boot's built-in settings match this guide: SD card first, console on `ttyS2`, `uEnv.txt` is read. |
| A complete image build | Done: release [`am62-20261226-0515`](https://github.com/nimeskan/openbmc/releases/tag/am62-20261226-0515), all 8,392 tasks |
| What's in that image | Checksums match. The GP image has the GP `tiboot3.bin`, the other one the HS-FS one. Kernel, `k3-am625-sk.dtb`, the sensor, SPI and `spidev` modules and the sensor list are there. |
| Its kernel and root filesystem in a 64-bit virtual machine (QEMU `virt`) | Boots. SSH, web UI and Redfish work. This doesn't test U-Boot, the switches or the board's own hardware. |
| Booting on a real board | Not done yet |

## 9. Troubleshooting

| What you see | Likely cause | What to do |
| --- | --- | --- |
| Nothing at all on the console | Wrong image for the chip type, or wrong switches | Recheck [section 4](#4-set-the-boot-switches), then try the other image from [section 1](#1-which-board-do-you-have) |
| No new serial ports on the PC | Charge-only cable, or plugged into J16 | Use a data cable in **J15** |
| Four ports, but the first is silent | You opened another one of the four | Try each at 115200 while pressing the board's reset button |
| Only `CCCC…` | The chip is set to boot from the serial port | Recheck the switches |
| Stops at the U-Boot prompt (`=>`) | It didn't find the kernel | Type `printenv boot` and `ls mmc 1:2 /boot` and note the output |
| The board turns off or restarts early | Weak power supply | Use a 5 V to 15 V, 3 A USB-C supply |

**Already flashed the wrong image?** You don't need to flash again. Put the card
in your PC and open the small partition called `boot` (Windows shows it too).
Delete `tiboot3.bin`, make a copy of `tiboot3-am62x-gp-evm.bin` (GP) or
`tiboot3-am62x-hs-fs-evm.bin` (HS-FS), and name the copy `tiboot3.bin`.

## 10. What doesn't work, and what's next

**No host connection.** Like the BeagleBone, the AM62x has no LPC/eSPI, PCIe
video or PECI, so KVM, POST codes and host power control stay empty.

**No firmware update from the web UI yet.** This first image is a plain SD card
image with one writable system partition. The board's eMMC can hold OpenBMC's
standard two-copy layout, which is what makes the web UI's Firmware page work.
The plan is in
[`running-from-the-emmc.md`](running-from-the-emmc.md#7-firmware-updates-from-the-web-ui-the-plan).

**Sensors, LEDs and GPIO** need a few files of your own at first. The guides in
[`START-HERE.md`](START-HERE.md) go through them. Once they're proven on a board,
they can be built into the image.
