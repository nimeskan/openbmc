# Show the board's own sensors in Redfish and the web UI

The SK-AM62 already has sensor chips soldered on. This guide makes them
OpenBMC sensors **the standard way**: with the kernel's own drivers and
OpenBMC's own sensor program. There's nothing to wire and nothing to compile
except a small device tree overlay.

> **First draft. What has been checked:**
> * the overlay, against this kernel's device tree;
> * OpenBMC's sensor program with settings like these, on our BeagleBone image
>   in QEMU, reading files that stood in for a TMP100 and an INA231. The
>   voltage, current, power and temperature came out with the right names and
>   units, Redfish showed them, and crossing the warning limit turned the
>   sensor's health to `Warning`;
> * the chassis step and the chassis's sensor list in section 4, on the
>   released SK-AM62 image in a virtual machine, with a stand-in for
>   `Board_Temp_1`.
>
> **Not yet:** the real chips, and the automatic start in section 3.

## What's on the board

All on I2C bus 1 (tables 2-17 to 2-19 and 2-31 of
[TI's guide](https://www.ti.com/lit/pdf/spruj40)):

| Chip | Address | Measures | Name used here |
| --- | --- | --- | --- |
| TMP100 | `0x48` | Temperature | `Board_Temp_1` |
| TMP100 | `0x49` | Temperature | `Board_Temp_2` |
| INA231 | `0x40` | The processor core supply | `VDD_CORE` |
| INA231 | `0x41` | The processor's memory-array supply | `VDDR_CORE` |
| INA231 | `0x45` | The processor's 1.8 V supply | `SOC_1V8` |
| INA231 | `0x4c` | The processor's 3.3 V supply | `SOC_3V3` |

* One TMP100 sits near the processor and the other near the memory. TI's guide
  doesn't say which address is which, hence the plain names.
* Each INA231 gives a voltage, a current and a power.
* There are two more INA231, for the 1.2 V memory supply and the 1.8 V analog
  supply. Their addresses depend on the board revision, so they're left out for
  now: `0x46` and `0x4e` on E2; `0x47` and `0x4d` on E3, A and B.

## How a reading travels

```
TMP100 chip ──I2C1──► lm75 driver ──► /sys/class/hwmon/hwmonN/temp1_input      (kernel)
                                              │
                         phosphor-hwmon reads it every second                  (OpenBMC)
                         settings: /etc/default/obmc/hwmon/<device tree path>.conf
                                              │
                         D-Bus: /xyz/openbmc_project/sensors/temperature/Board_Temp_1
                                              │
                         bmcweb ──► Redfish ──► web UI
```

The device tree says which chips exist, so the kernel loads the right driver by
itself. The `.conf` file says what the reading is called and where its limits
are. You only write those two.

## 1. Look at the chips by hand

```sh
i2cdetect -y -r 1
```

| Option | Meaning |
| --- | --- |
| `-y` | Don't ask for confirmation |
| `-r` | Look for each chip with a read |
| `1` | Bus 1 |

Expect `40 41 45 48 49 4c` among others. `22`, or `UU` in its place, is the
board's GPIO expander. To be sure which bus is which:

```sh
ls -l /sys/class/i2c-dev/
```

Each link shows the controller's address: `20010000.i2c` is I2C1, the one we
want.

## 2. Tell Linux about them

Install `board-sensors.dtbo` as described in
[`device-tree-overlays.md`](device-tree-overlays.md), and reboot. Then:

```sh
for h in /sys/class/hwmon/hwmon*; do echo "$h $(cat $h/name)"; done
```

Expect two `tmp100` and four `ina231` (possibly others too, such as the
processor's own temperature). Read them:

```sh
for h in /sys/class/hwmon/hwmon*; do grep -H . $h/temp1_input $h/in1_input $h/curr1_input $h/power1_input 2>/dev/null; done
```

| File | Unit |
| --- | --- |
| `temp1_input` | Thousandths of a °C (`41500` = 41.5 °C) |
| `in1_input` | mV: the supply's voltage |
| `curr1_input` | mA |
| `power1_input` | µW |

## 3. Name them for OpenBMC

`phosphor-hwmon` is started for a chip only if there's a settings file named
after the chip's place in the device tree. Create all six, on the board:

```sh
D="/etc/default/obmc/hwmon/bus@f0000/i2c@20010000"
mkdir -p $D

for n in 1:48 2:49; do
cat > "$D/temperature-sensor@${n#*:}.conf" <<EOF
HW_SENSOR_ID=board_temp_${n%:*}
LABEL_temp1=Board_Temp_${n%:*}
WARNHI_temp1=70000
WARNLO_temp1=0
CRITHI_temp1=85000
CRITLO_temp1=-10000
EOF
done

for n in VDD_CORE:40 VDDR_CORE:41 SOC_1V8:45 SOC_3V3:4c; do
cat > "$D/power-sensor@${n#*:}.conf" <<EOF
HW_SENSOR_ID=${n%:*}
LABEL_in1=${n%:*}
LABEL_curr1=${n%:*}
LABEL_power1=${n%:*}
EOF
done

ls $D
udevadm trigger --action=add --subsystem-match=hwmon
```

| Part | Meaning |
| --- | --- |
| `for n in 1:48 2:49` | Two pairs, number and address. `${n%:*}` is the part before the colon, `${n#*:}` the part after. |
| `HW_SENSOR_ID` | Makes the program's D-Bus name unique: `xyz.openbmc_project.Hwmon-board_temp_1.Hwmon1` |
| `LABEL_temp1` | Publish `temp1_input` under this name. Readings without a label aren't published. |
| `WARNHI`, `WARNLO`, `CRITHI`, `CRITLO` | The limits, in thousandths of a °C. **These numbers are examples I chose, not TI's**; adjust them. |
| `udevadm trigger …` | Announce the sensor chips again, which starts the programs now. At every boot it happens by itself. |

Check:

```sh
systemctl list-units 'xyz.openbmc_project.Hwmon@*'
busctl tree --list $(mapper get-service /xyz/openbmc_project/sensors/temperature/Board_Temp_1)
busctl get-property $(mapper get-service /xyz/openbmc_project/sensors/temperature/Board_Temp_1) \
    /xyz/openbmc_project/sensors/temperature/Board_Temp_1 xyz.openbmc_project.Sensor.Value Value
```

Six units should be `active`, and the last command prints something like
`d 41.5`.

## 4. Give OpenBMC a chassis (once)

Redfish lists sensors per chassis, so OpenBMC needs to know there is one:

```sh
busctl call xyz.openbmc_project.Inventory.Manager /xyz/openbmc_project/inventory \
    xyz.openbmc_project.Inventory.Manager Notify "a{oa{sa{sv}}}" 1 \
    /system/chassis 3 \
      xyz.openbmc_project.Inventory.Item 2 PrettyName s "SK-AM62" Present b true \
      xyz.openbmc_project.Inventory.Item.Chassis 1 Type s xyz.openbmc_project.Inventory.Item.Chassis.ChassisType.StandAlone \
      xyz.openbmc_project.Inventory.Decorator.Asset 2 Manufacturer s "Texas Instruments" Model s "SK-AM62"
```

It's saved, so you do this once. Each part is explained in
[section 6 of the BeagleBone PMBus guide](../beaglebone/hook-up-the-am13e230-pmbus-sensor.md#6-give-openbmc-a-chassis-once).

**How the sensors get onto the chassis's list.** The image has a file,
`associations.json`, that says "these sensors belong to `system/chassis`". The
inventory manager adds that link when the chassis is created. The file uses the
names from section 3, so if you rename a sensor, it drops off the list until
you change
[the file in the machine layer](../meta-evb/meta-evb-ti/meta-evb-am62/recipes-phosphor/inventory/phosphor-inventory-manager/associations.json)
and rebuild. Check the link:

```sh
busctl get-property xyz.openbmc_project.ObjectMapper \
    /xyz/openbmc_project/inventory/system/chassis/all_sensors \
    xyz.openbmc_project.Association endpoints
```

## 5. See them

From the PC:

```sh
B=https://evb-am62.local/redfish/v1/Chassis/chassis/Sensors
curl -sk -u root:0penBmc $B
curl -sk -u root:0penBmc $B/temperature_Board_Temp_1
curl -sk -u root:0penBmc $B/power_VDD_CORE
```

In the web UI: **Hardware status → Sensors**. The
[dashboard](../beaglebone/redfish-dashboard/README.md) shows them too.

**Try a warning:** touch a TMP100 with your finger after lowering its limit to
just above the present reading. Set `WARNHI_temp1` in its file, then restart its
program: `systemctl restart 'xyz.openbmc_project.Hwmon@*temperature*48*'`. Its
status in the web UI turns to **Warning** when the reading crosses the limit.

## If something is missing

| What you see | Likely cause | What to do |
| --- | --- | --- |
| No `tmp100` in section 2 | The overlay wasn't applied, or the driver isn't in the image | `ls /proc/device-tree/bus@f0000/i2c@20010000/` must list `temperature-sensor@48`; `modprobe lm75` (and `ina2xx`) must not fail |
| `modprobe`: module not found | An image built before kernel modules were added | Use a newer `am62-…` release |
| The chips are there, but no `Hwmon@` units | The settings file is in the wrong place | Its path must match `cat /sys/class/hwmon/hwmonN/uevent \| grep OF_FULLNAME`, plus `.conf` |
| A sensor's own Redfish page works, but the list is empty | The chassis link is missing | The check in section 4. An older image has no `associations.json`. |

## Building it into the image

Once this works on your board, the overlay and the six files can move into the
machine layer, so that a freshly written SD card has the sensors from the first
boot. That's the usual place for them in OpenBMC.
