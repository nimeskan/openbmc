# Telling Linux about extra hardware: overlays on the SK-AM62

> **First draft.** All three overlays below were applied to the exact device
> tree this kernel builds, with `fdtoverlay`, on their own and together with
> TI's header overlay, and the results were read back. **Not yet tried:**
> U-Boot applying them on a board.

Linux learns which chips a board has, and on which pins, from the **device
tree**: the file `/boot/dtb/ti/k3-am625-sk.dtb`. An **overlay** is a small
extra file that U-Boot merges into it at boot. It's the normal way to add
hardware without rebuilding the image, and the original file stays untouched.

## The overlays in this folder

| File | What it adds | Used by |
| --- | --- | --- |
| [`overlays/board-sensors.dtso`](overlays/board-sensors.dtso) | The temperature and power sensor chips fitted on the board | [Board sensors](show-the-boards-own-sensors.md) |
| [`overlays/identify-led.dtso`](overlays/identify-led.dtso) | The second user LED (LD11), named `identify` | [LEDs and GPIO](leds-and-gpio.md) |
| [`overlays/avsbus-spi0-am62.dtso`](overlays/avsbus-spi0-am62.dtso) | SPI0 on the header, set up for AVSBus | [AVSBus rail](hook-up-the-am13e230-avsbus-rail.md) |

The image also has TI's own overlays in `/boot/dtb/ti/`. One is useful here:
`k3-am625-sk-rpi-hdr-ehrpwm.dtbo` sets the free header pins up as GPIO.

## 1. Compile on your PC

`.dtso` is the readable source; `.dtbo` is the compiled form U-Boot reads. On
Ubuntu:

```sh
sudo apt install device-tree-compiler wget
mkdir -p ~/am62-overlays && cd ~/am62-overlays
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main/am62/overlays
for n in board-sensors identify-led avsbus-spi0-am62; do
    wget -q $BASE/$n.dtso
    dtc -@ -I dts -O dtb -o $n.dtbo $n.dtso
done
ls -l *.dtbo
scp *.dtbo root@evb-am62.local:/boot/dtb/ti/
```

| Part | Meaning |
| --- | --- |
| `dtc` | The device tree compiler |
| `-@` | Keep the names of the parts, which an overlay needs |
| `-I dts -O dtb` | Input is source text, output is the binary form |

`dtc` prints nothing when all is well. Copying all three does no harm: only
the ones named in the next step are used.

## 2. Say which ones to use

U-Boot reads settings from a text file, `uEnv.txt`, on the SD card's first
partition. That partition isn't mounted while OpenBMC runs, so mount it first.
On the board:

```sh
mkdir -p /mnt/boot
mount /dev/mmcblk1p1 /mnt/boot
cat /mnt/boot/uEnv.txt               # "No such file" the first time
echo 'name_overlays=ti/board-sensors.dtbo ti/identify-led.dtbo' > /mnt/boot/uEnv.txt
cat /mnt/boot/uEnv.txt
umount /mnt/boot
reboot
```

| Part | Meaning |
| --- | --- |
| `/dev/mmcblk1p1` | The SD card (`mmcblk1`), partition 1. If you boot from the eMMC, it's `/dev/mmcblk0p1`. |
| `name_overlays=` | The list U-Boot applies, in order, separated by spaces |
| `ti/board-sensors.dtbo` | The path inside `/boot/dtb/` |

**There is one list for everything.** To add an overlay later, write the whole
line again with all the names you want. `>` replaces the file, so if `cat`
showed other settings, add those lines back too.

## 3. Check

After the reboot:

```sh
ls -d /proc/device-tree/identify-leds
ls /proc/device-tree/bus@f0000/i2c@20010000/
```

`/proc/device-tree` is the merged tree Linux received. The first line exists
only if `identify-led` was applied; the second lists `temperature-sensor@48`
and `power-sensor@40` if `board-sensors` was.

## If something goes wrong

| What you see | What to do |
| --- | --- |
| Nothing new in `/proc/device-tree` | Watch the serial console during boot. U-Boot prints an error if it can't load a file or apply it. Check the spelling, and that the file is in `/boot/dtb/ti/`. |
| The board no longer boots | Put the SD card in your PC, open the small `boot` partition (Windows shows it too) and delete `uEnv.txt`. The next boot uses the original device tree. |

## Writing your own

Copy the closest `.dtso`. Two things differ from the BeagleBone:

* **Names work.** This device tree keeps its part names, so an overlay can say
  `&main_spi0` or `&main_i2c2` instead of a long path.
* **A pin takes two numbers, not three:** the pin's offset, and one value that
  holds both its settings and its function. Three numbers are accepted by
  `dtc` without a warning, and then set the wrong pins.
