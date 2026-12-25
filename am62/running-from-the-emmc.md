# Running the SK-AM62 from its eMMC, and firmware updates

> **First draft, and the least certain guide here.** The switch settings, file
> positions and U-Boot commands come from
> [TI's guide](https://www.ti.com/lit/pdf/spruj40), U-Boot's AM62x documentation
> and its settings files. **None of it has been run on a board.** Do it only
> after the board boots reliably from the SD card. You can always go back: set
> the switches to SD card again.

The eMMC is a storage chip on the board, like a built-in SD card: 16 GB, or
32 GB on the SK-AM62B. In Linux it's `/dev/mmcblk0`, and the SD card is
`/dev/mmcblk1`. **That's the other way round from the BeagleBone.**

## 1. Why it isn't just a copy

An eMMC has a main area, and two small separate **boot areas**. In eMMC mode,
the chip reads its first file from a boot area, not from the FAT partition:

| What | On the SD card | On the eMMC |
| --- | --- | --- |
| `tiboot3.bin` | File in partition 1 | Boot area, from sector 0 |
| `tispl.bin` | File in partition 1 | Boot area, from sector 0x400 = 1024 |
| `u-boot.img` | File in partition 1 | Boot area, from sector 0x1400 = 5120 |
| Linux and OpenBMC | Partition 2 | Partition 2 of the main area |

A sector is 512 bytes.

## 2. Copy the system

Boot from the SD card. On the board, **check first which disk is which**:

```sh
cat /sys/block/mmcblk0/size /sys/block/mmcblk1/size
ls -d /sys/block/mmcblk*boot0
mount | grep ' / '
```

| Command | Expected |
| --- | --- |
| `cat …/size` | The sizes in sectors. 16 GB is about 31 million, 32 GB about 61 million. |
| `ls -d …boot0` | `mmcblk0boot0`. Only an eMMC has a boot area, so this proves `mmcblk0` is the eMMC. |
| `mount` | `/dev/mmcblk1p2`: you're running from the SD card |

Then, on the PC, with the same image you use on the SD card. **This erases the
eMMC**, including anything TI delivered on it:

```sh
xzcat obmc-phosphor-image-evb-am62-gp.wic.xz | ssh root@evb-am62.local "dd of=/dev/mmcblk0 bs=4M conv=fsync"
```

## 3. Write the boot files

On the board:

```sh
mkdir -p /mnt/boot
mount /dev/mmcblk1p1 /mnt/boot
ls -l /mnt/boot
echo 0 > /sys/block/mmcblk0boot0/force_ro
dd if=/mnt/boot/tiboot3.bin of=/dev/mmcblk0boot0 bs=512 seek=0    conv=fsync
dd if=/mnt/boot/tispl.bin   of=/dev/mmcblk0boot0 bs=512 seek=1024 conv=fsync
dd if=/mnt/boot/u-boot.img  of=/dev/mmcblk0boot0 bs=512 seek=5120 conv=fsync
echo 1 > /sys/block/mmcblk0boot0/force_ro
umount /mnt/boot
```

| Part | Meaning |
| --- | --- |
| `force_ro` | The boot area is write-protected; `0` lifts that, `1` puts it back |
| `seek=1024` | Start writing at sector 1024 |

Before the `dd` commands, check in the `ls -l` output that `tiboot3.bin` is
smaller than 524288 bytes and `tispl.bin` smaller than 2097152, so that neither
runs into the next one.
(In our build they are about 307,000 and 1,337,000 bytes, so both fit. With
`u-boot.img` the three end just below 4 MiB, the smallest boot area to expect;
`cat /sys/block/mmcblk0boot0/size` shows yours in sectors and must be at least
8192.)

## 4. Tell the eMMC to start from its boot area (once)

Restart the board, press a key on the serial console to stop U-Boot, and type:

```
mmc partconf 0 1 1 1
mmc bootbus 0 2 0 0
```

| Part | Meaning |
| --- | --- |
| `mmc partconf 0 1 1 1` | eMMC 0: send the start signal, boot from boot area 1, and let U-Boot access that area |
| `mmc bootbus 0 2 0 0` | eMMC 0: 8 data lines, keep the defaults otherwise |

The eMMC remembers both settings.

## 5. Try it

Unplug the power, **take the SD card out**, and set the switches to eMMC:

| Switch | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **SW3** | ON | ON | off | ON | off | off | ON | off |
| **SW2** | off | off | off | off | off | off | off | off |

(As in [the README](README.md#4-set-the-boot-switches), this is for board
revision E2 and later.)

U-Boot normally looks for Linux on the SD card. Stop it with a key once more and
point it at the eMMC by hand:

```
setenv mmcdev 0
setenv bootpart 0:2
run envboot
```

If that starts OpenBMC, the eMMC is good.

**Take the SD card out whenever you boot from the eMMC.** Both hold a copy of
the same image with the same partition IDs, so with both present Linux may pick
the wrong one as its main disk.

## 6. Make it automatic

This U-Boot can't save its settings (`saveenv` is off). With no SD card in the
slot, it searches the eMMC for a script called `boot.scr`. Make one on the PC:

```sh
sudo apt install u-boot-tools
printf 'setenv mmcdev 0\nsetenv bootpart 0:2\nrun envboot\n' > boot.txt
mkimage -A arm64 -T script -C none -n "boot from eMMC" -d boot.txt boot.scr
scp boot.scr root@evb-am62.local:
```

On the board, running from the eMMC:

```sh
mkdir -p /mnt/boot && mount /dev/mmcblk0p1 /mnt/boot
cp boot.scr /mnt/boot/ && umount /mnt/boot
```

This step is the one I'm least sure of. If the board stops at `=>` instead,
save what the console printed.

## 7. Firmware updates from the web UI: the plan

With the steps above, updating means writing the whole eMMC again. OpenBMC's
standard answer is to keep **two copies** of the system:

```
eMMC main area
├─ boot A    kernel, copy A          ◄─ running
├─ boot B    kernel, copy B
├─ rofs A    system, read-only, A    ◄─ running
├─ rofs B    system, read-only, B    ◄─ an upload from the web UI goes here
└─ rwfs      your settings, shared by both
```

An upload fills the copy that isn't running, then the BMC restarts into it. The
old one stays as a way back. OpenBMC has this ready as a distro feature called
`phosphor-mmc`. What this board still needs:

1. a partition layout file for this eMMC;
2. a U-Boot script that picks copy A or B;
3. the image built with `phosphor-mmc`, and a test of an update that fails
   halfway.

OpenBMC's Arm FVP machine
([`meta-evb-fvp-base`](../meta-evb/meta-evb-arm/meta-evb-fvp-base/)) already
does this, so it's the model to follow. It starts once this simple image boots
on your board.
