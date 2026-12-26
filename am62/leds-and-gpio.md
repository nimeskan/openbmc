# LEDs and GPIO on the SK-AM62

1. Make the web UI's **identify** switch blink a real LED, with standard
   OpenBMC parts only.
2. Drive a pin of the 40-pin header from the shell.
3. Drive it from your own C program.

> **First draft.** Checked: the overlay against this kernel's device tree, the
> LED names against the source of OpenBMC's LED program, and that the C program
> compiles for this board. In a virtual machine with the released image, the LED
> configuration loads, the identify switch works in Redfish, and the boot fix in
> 1c works. No LED or pin on a real board has been tried.

## The two user LEDs

| LED | Connected to | Out of the box |
| --- | --- | --- |
| **LD1** | GPIO1_49, straight to the processor | Linux blinks it as a "heartbeat" |
| **LD11** | Line 23 of the GPIO expander, `IO_EXP_TEST_LED` | Off. TI's device tree doesn't describe it as an LED. |

The BeagleBone needed a [stand-in program](../beaglebone/hook-up-identify-and-heartbeat-leds_cpp.md)
because its kernel had no LED driver. This kernel has one, so OpenBMC's own
program (`phosphor-led-sysfs`) works directly:

```
web UI switch ─► bmcweb ─► phosphor-ledmanager ─► phosphor-led-sysfs ─► /sys/class/leds/identify ─► LD11
                           (groups, from our         (one D-Bus object
                            configuration file)       per kernel LED)
```

## 1. The identify switch

### 1a. Try the LED by hand first

```sh
gpiofind IO_EXP_TEST_LED
gpioset --mode=wait $(gpiofind IO_EXP_TEST_LED)=1
```

`gpiofind` prints the controller and line, for example `gpiochip0 23`.
`gpioset` drives it high and keeps it until you press **Enter**. LD11 should
light up.

### 1b. Make it a kernel LED

Install `identify-led.dtbo` as in
[`device-tree-overlays.md`](device-tree-overlays.md), reboot, then:

```sh
ls /sys/class/leds/
busctl tree --list xyz.openbmc_project.LED.Controller
```

Expect `identify` and `am62-sk:green:heartbeat` in the first list. The second
shows the same two on D-Bus. A kernel name `device:color:function` becomes
`device_function_color`, with `-` turned into `_`:

| Kernel | D-Bus object under `/xyz/openbmc_project/led/physical/` |
| --- | --- |
| `identify` | `identify` |
| `am62-sk:green:heartbeat` | `am62_sk_heartbeat_green` |

### 1c. Say which LED belongs to which purpose

On the board:

```sh
mkdir -p /etc/phosphor-led-manager
```

On the PC:

```sh
wget https://raw.githubusercontent.com/nimeskan/openbmc/main/am62/files/led-group-config.json
scp led-group-config.json root@evb-am62.local:/etc/phosphor-led-manager/
```

On the board again:

```sh
systemctl restart xyz.openbmc_project.LED.GroupManager.service
```

| Group | LED | Meaning |
| --- | --- | --- |
| `enclosure_identify_blink` | LD11 | Identify is on: blinks once a second |
| `bmc_booted` | LD1 | OpenBMC has finished booting: a short flash each second instead of the double heartbeat |

**`bmc_booted` needs one more step.** The boot waits forever for a power
controller this board doesn't have, just as on the BeagleBone. The fix is the
same:

```sh
systemctl list-jobs                 # is anything still waiting?
systemctl mask --now mapper-wait@-org-openbmc-control-power0.service
```

The reason is explained in
[step 5e of the BeagleBone guide](../beaglebone/hook-up-identify-and-heartbeat-leds_cpp.md#5e-let-the-boot-finish-which-turns-on-the-bmc-booted-led).

### 1d. Use it

* **Web UI:** Overview → **Inventory and LEDs** → **System identify LED**.
* **Redfish**, from the PC:

  ```sh
  curl -k -u root -X PATCH -H "Content-Type: application/json" \
       -d '{"LocationIndicatorActive": true}' https://evb-am62.local/redfish/v1/Systems/system
  ```

LD11 blinks. `false` turns it off.

## 2. A pin on the 40-pin header

Most header pins start without a function. TI ships an overlay that sets the
free ones up as GPIO and turns on the header's 3.3 V and 5 V. It's already in
the image, so add it to the list in `uEnv.txt`:

```
name_overlays=ti/k3-am625-sk-rpi-hdr-ehrpwm.dtbo ti/identify-led.dtbo
```

After a reboot:

```sh
gpiodetect
gpioset --mode=wait 600000.gpio 38=1
```

| Part | Meaning |
| --- | --- |
| `gpiodetect` | Lists the GPIO controllers: `600000.gpio` is GPIO0, `601000.gpio` is GPIO1, and the 24-line one is the expander |
| `600000.gpio 38=1` | Line 38 of GPIO0 to 1. That's **pin 16** of the header. |

Measure pin 16 against pin 14 (ground) with a multimeter: about 3.3 V until you
press Enter. The number in a pin's name is the line, so `GPIO0_38` is line 38 of
GPIO0. The GPIO0 pins this overlay sets up are:

| Header pin | 13 | 16 | 18 | 22 | 29 | 31 | 32 | 37 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| GPIO0 line | 42 | 38 | 39 | 14 | 36 | 33 | 40 | 41 |

> **3.3 V only.** Never connect 5 V to a signal pin, and never connect an LED
> without a resistor (330 Ω to 1 kΩ).

## 3. Your own C program

The [BeagleBone blink program](../beaglebone/cross-compile-a-gpio-program.md)
finds its pin by name, and `IO_EXP_TEST_LED` has a name. So it works on LD11
unchanged, as long as `identify-led.dtbo` isn't loaded (otherwise the LED
driver owns the line, and you get `Device or resource busy`). On Ubuntu:

```sh
sudo apt install gcc-aarch64-linux-gnu
wget https://raw.githubusercontent.com/nimeskan/openbmc/main/beaglebone/cross-compile-gpio/gpio-blink-uapi.c
aarch64-linux-gnu-gcc -Wall -O2 -o gpio-blink-uapi gpio-blink-uapi.c
file gpio-blink-uapi                # must say: ARM aarch64
scp gpio-blink-uapi root@evb-am62.local:
```

On the board:

```sh
./gpio-blink-uapi IO_EXP_TEST_LED 5 500      # 5 blinks, 500 ms on, 500 ms off
```

The C++ and Rust guides work the same way. For Rust, the target is
`aarch64-unknown-linux-gnu`.

## If something doesn't work

| What you see | Likely cause | What to do |
| --- | --- | --- |
| No `identify` in `/sys/class/leds` | The overlay wasn't applied | [Overlay guide, section 3](device-tree-overlays.md#3-check) |
| It's there, but not on D-Bus | OpenBMC's LED program didn't pick it up | `systemctl status 'sysfs-led@*' phosphor-ledcontroller`, and send me the output |
| The web UI switch does nothing | The group manager has no configuration | Check that the file is at `/etc/phosphor-led-manager/led-group-config.json`, then restart it as in 1c |
| `gpioset`: busy | A kernel driver owns the line | `gpioinfo` shows who. Remove the overlay that claims it. |
