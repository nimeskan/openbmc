# Connecting over USB (NCM), built with configfs

This sets up the **same USB network link** as
[`connecting-over-usb-ncm.md`](connecting-over-usb-ncm.md):
* the board is `192.168.7.2` on `usb0`;
* it hands the PC an address;
* your Ethernet connection is unaffected.

The difference is how the USB device is made. That guide loads the ready-made
**`g_ncm`** module. This one **builds the device from parts with configfs**,
the kernel's newer and standard method. You choose every part yourself, which
gives two things `g_ncm` can't:

* **Windows can choose its driver automatically.** The gadget sends the
  "Microsoft OS descriptor" naming Windows' NCM driver (`WINNCM`), so the
  manual driver selection in the `g_ncm` guide shouldn't be needed. That's
  the theory; it hasn't been confirmed on a Windows PC yet.
* **It can grow.** The same method combines several functions on one cable:
  a second network interface, or a USB drive (`mass_storage`). A serial port
  (ACM) would need an image rebuild (see the note below).

> **No rebuild needed.** An earlier version of the `g_ncm` guide said the
> configfs method needed an image rebuild. That was wrong for NCM. Our
> released image (`beaglebone-20261004-0244`) has it:
> * `libcomposite.ko` contains the configfs gadget interface
>   (`CONFIG_USB_CONFIGFS`);
> * `usb_f_ncm.ko` has its configfs settings (`CONFIG_USB_CONFIGFS_NCM`).
>
> The image has no serial gadget function (`usb_f_acm`), so network plus
> serial on one cable still needs the rebuild.

> **Status: partly tested.**
> * **On our real image**, booted in QEMU: the script loaded all the modules,
>   built the gadget, and every setting was accepted, including the Windows
>   OS descriptor. It then stopped with its "no USB device controller"
>   message, because QEMU's virtual board has no device-mode USB port. A
>   failed start removed the half-built gadget again, and `stop` removed it
>   completely. Under systemd, the service ran the script and logged its
>   message.
> * **End to end on a Linux 6.18 ARM test kernel** with `dummy_hcd`, a
>   software-only USB controller that plays both the board's port and the
>   PC's. Results:
>   * the script connected the gadget, and the "PC" side accepted it at high
>     speed (480 Mbit/s) as `1d6b:0104` "BeagleBone-OpenBMC-USB-network";
>   * the PC's `cdc_ncm` driver created its interface with MAC
>     `02:bb:00:00:00:01`, and the board's `usb0` got `…:02`;
>   * pings crossed the USB link both ways with no loss;
>   * `stop` unplugged it cleanly;
>   * no kernel warnings.
> * **Not yet:** on the board itself, and with real Linux and Windows PCs.
>   The full record is in [section 7](#7-how-it-was-tested).

## Contents

1. [What changes compared with `g_ncm`](#1-what-changes-compared-with-g_ncm)
2. [The files](#2-the-files)
3. [Set up the board](#3-set-up-the-board)
4. [Connect from the PC](#4-connect-from-the-pc)
5. [How the script builds the gadget](#5-how-the-script-builds-the-gadget)
6. [Go back to `g_ncm`, or remove it](#6-go-back-to-g_ncm-or-remove-it)
7. [How it was tested](#7-how-it-was-tested)

---

## 1. What changes compared with `g_ncm`

| | `g_ncm` guide | This guide |
| --- | --- | --- |
| Creates the USB device | `modprobe g_ncm` (fixed design) | A script writes it into `/sys/kernel/config/usb_gadget/` |
| Settings live in | `/etc/modprobe.d/g_ncm.conf` | The script `usb-ncm-configfs.sh` |
| Started by | `usb-ncm-gadget.service` | `usb-ncm-configfs.service` |
| USB IDs the PC sees | `0525:a4a1` (g_ncm's own) | `1d6b:0104` (Linux Foundation, "Multifunction Composite Gadget") |
| Board's interface, MACs, address | `usb0`, `02:bb:00:00:00:02` (board) and `…:01` (PC), `192.168.7.2` | **The same** |
| Network file | `50-usb0.network` | **The same file** |
| Windows driver | Chosen by hand, once | Should be chosen automatically |

Because the USB IDs differ, a PC treats this as a **new device** the first
time. On Windows the adapter may get a new name, such as "Ethernet 4".

**Use one or the other, not both:** only one gadget can use the USB port at a
time. The new service is set to stop the old one (`Conflicts=`), and section 3
also disables it.

## 2. The files

All in [`usb-ncm-configfs/`](usb-ncm-configfs/), plus the network file from
the `g_ncm` guide:

| File | Goes to (on the board) | What it does |
| --- | --- | --- |
| [`usb-ncm-configfs.sh`](usb-ncm-configfs/usb-ncm-configfs.sh) | `/usr/local/bin/` | Builds the gadget (`start`), takes it apart (`stop`), or shows it (`status`). Every line is commented. |
| [`usb-ncm-configfs.service`](usb-ncm-configfs/usb-ncm-configfs.service) | `/etc/systemd/system/` | Runs the script at boot (`start`) and at shutdown (`stop`) |
| [`../usb-ncm/50-usb0.network`](usb-ncm/50-usb0.network) | `/etc/systemd/network/` | Unchanged from the `g_ncm` guide: `192.168.7.2/24` on `usb0`, plus a DHCP server for the PC |

The service file:

```ini
[Unit]
Description=USB network gadget (CDC-NCM) via configfs, on the mini-USB port
# The g_ncm version uses the same USB port: starting one stops the other.
Conflicts=usb-ncm-gadget.service
After=usb-ncm-gadget.service

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/local/bin/usb-ncm-configfs.sh start
ExecStop=/usr/local/bin/usb-ncm-configfs.sh stop

[Install]
WantedBy=multi-user.target
```

| Line | Meaning |
| --- | --- |
| `Conflicts=usb-ncm-gadget.service` | Starting this service stops the `g_ncm` one, and the other way round |
| `After=usb-ncm-gadget.service` | If both are switching at once, finish stopping the old one first |
| `Type=oneshot` | The script runs, does its work and exits. It isn't a daemon that keeps running. |
| `RemainAfterExit=yes` | Still count the service as "active" after the script exits, so `systemctl stop` (or shutdown) runs `ExecStop` |
| `WantedBy=multi-user.target` | `enable` makes it start at every normal boot |

## 3. Set up the board

Do this over your **existing** connection: SSH over Ethernet, or the serial
console.

### 3a. Copy the files to the board (on the PC)

```sh
mkdir -p ~/bbb-usb-ncm-configfs && cd ~/bbb-usb-ncm-configfs
BASE=https://raw.githubusercontent.com/nimeskan/openbmc/main/beaglebone
wget $BASE/usb-ncm-configfs/usb-ncm-configfs.sh $BASE/usb-ncm-configfs/usb-ncm-configfs.service \
     $BASE/usb-ncm/50-usb0.network
scp usb-ncm-configfs.sh usb-ncm-configfs.service 50-usb0.network root@evb-beaglebone.local:
```

### 3b. If you set up the `g_ncm` guide, switch it off (on the board)

```sh
systemctl disable --now usb-ncm-gadget.service
```

`disable` stops it starting at boot, and `--now` also stops it now: `g_ncm` is
unloaded and `usb0` disappears. Its `50-usb0.network` file stays, because
this guide uses the same one. If you never set up the `g_ncm` guide, skip
this step; the command would only say the unit doesn't exist.

### 3c. Install the files (on the board)

```sh
mkdir -p /usr/local/bin
cp ~/usb-ncm-configfs.sh /usr/local/bin/usb-ncm-configfs.sh
chmod 0755 /usr/local/bin/usb-ncm-configfs.sh
cp ~/usb-ncm-configfs.service /etc/systemd/system/usb-ncm-configfs.service
chmod 0644 /etc/systemd/system/usb-ncm-configfs.service
cp ~/50-usb0.network /etc/systemd/network/50-usb0.network
chmod 0644 /etc/systemd/network/50-usb0.network
systemctl daemon-reload
networkctl reload
```

| Command | Meaning |
| --- | --- |
| `cp <from> <to>` | Copy a file. (The image's busybox has no `install` command, which would also set the permissions.) |
| `chmod 0755 …` | Make the script executable (owner: read, write, run; others: read, run) |
| `chmod 0644 …` | Readable by everyone, writable by the owner |
| `systemctl daemon-reload` | systemd re-reads its unit files, so it sees the new service |
| `networkctl reload` | systemd-networkd re-reads its `.network` files; `eth0` keeps working |

### 3d. Start it now, and at every boot

```sh
systemctl enable --now usb-ncm-configfs.service
```

### 3e. Check the board side

```sh
usb-ncm-configfs.sh status
ip addr show usb0
networkctl status usb0
ip addr show eth0
```

| Command | Expected |
| --- | --- |
| `usb-ncm-configfs.sh status` | `bbb-ncm: built, UDC=[musb-hdrc.0], interface usb0`, then the controller's state: `not attached` with no cable, `configured` once a PC has accepted the device |
| `ip addr show usb0` | `link/ether 02:bb:00:00:00:02` and `inet 192.168.7.2/24`. With no PC connected the state shows `NO-CARRIER`/`DOWN`, which is normal. |
| `networkctl status usb0` | `Network File: /etc/systemd/network/50-usb0.network`; with a PC connected, `routable` or `configured` |
| `ip addr show eth0` | **Unchanged**: your Ethernet connection isn't affected |

If `status` says `not built`, look at the log: `journalctl -u usb-ncm-configfs`.

## 4. Connect from the PC

Plug the PC into the BeagleBone's **mini-USB** port. Then follow the PC
sections of the `g_ncm` guide. They're the same, except for the Windows
driver step:

* **Linux (Ubuntu):** [section 4](connecting-over-usb-ncm.md#4-connect-from-linux-ubuntu)
  of the `g_ncm` guide. The PC's `cdc_ncm` driver picks the device up
  automatically. `lsusb` now shows `1d6b:0104 Linux Foundation Multifunction
  Composite Gadget`, and a new network interface appears.
* **Windows:** [section 5](connecting-over-usb-ncm.md#5-connect-from-windows)
  of the `g_ncm` guide. **Expected difference:** Windows should install
  "UsbNcm Host Device" **by itself**, because of the OS descriptor, with no
  manual driver selection. If an unknown device still appears, do that
  section's manual step once. Either way, please tell me which happened: it's
  the one part I couldn't test.

Then use `ssh root@192.168.7.2` or `https://192.168.7.2/`, as before.

## 5. How the script builds the gadget

configfs is a pretend file system, mounted at `/sys/kernel/config`. You
build kernel objects in it with `mkdir`, `echo` and `ln -s`:
* **`mkdir`** creates an object, and the kernel fills the new folder with its
  settings files;
* **`echo`** sets a value;
* **`ln -s`** connects two objects.

After `start`, the gadget looks like this. Only the files the script writes
are shown:

```
/sys/kernel/config/usb_gadget/bbb-ncm/        ← mkdir: the gadget
├── idVendor  0x1d6b    idProduct  0x0104      ← USB IDs
├── bDeviceClass 0xEF  bDeviceSubClass 0x02  bDeviceProtocol 0x01
│                                              ← "functions are grouped by IADs" (NCM uses one)
├── strings/0x409/                             ← text in US English
│   ├── manufacturer  OpenBMC
│   ├── product       BeagleBone-OpenBMC-USB-network
│   └── serialnumber  evb-beaglebone
├── functions/ncm.usb0/                        ← mkdir: the NCM function (creates the usb0 interface)
│   ├── dev_addr   02:bb:00:00:00:02           ← the board's MAC
│   ├── host_addr  02:bb:00:00:00:01           ← the PC's MAC
│   └── os_desc/interface.ncm/compatible_id  WINNCM   ← "Windows: use your NCM driver"
├── configs/c.1/                               ← mkdir: the configuration the PC selects
│   ├── MaxPower  500                          ← may draw 500 mA from the PC
│   ├── strings/0x409/configuration  "CDC NCM"
│   └── ncm.usb0 -> functions/ncm.usb0         ← ln -s: the function is part of this configuration
├── os_desc/
│   ├── use 1   b_vendor_code 0xcd   qw_sign MSFT100   ← turn the Microsoft OS descriptor on
│   └── c.1 -> configs/c.1                     ← ln -s: which configuration it describes
└── UDC  musb-hdrc.0                           ← echo: connect to the USB port. The PC sees the device now.
```

The order matters:
* **The `UDC` line comes last.** Writing a controller name there is like
  plugging the device in. Before that you can change anything; afterwards
  most settings are locked.
* **`stop` reverses everything.** It writes an empty `UDC` (unplug), removes
  the two links, then the folders, innermost first. The kernel won't remove
  a folder that still has links or subfolders. Removing `functions/ncm.usb0`
  removes the `usb0` interface.

**UDC** (USB Device Controller) is the hardware that makes a USB port act as a
device. `ls /sys/class/udc` lists them. On the BeagleBone it's
**`musb-hdrc.0`**, the mini-USB port. The script uses the first one listed,
or the one you name with `UDC=name usb-ncm-configfs.sh start`.

**If a step fails** during `start`, the script removes the half-built gadget
again (its `trap … EXIT` line), so the next `start` begins cleanly.

**Adding a second function**, for example a second network interface, means
one more `mkdir functions/ncm.<name>` and one more `ln -s` into `configs/c.1`.
The board then gets `usb1` as well. That hasn't been tested here.

## 6. Go back to `g_ncm`, or remove it

**Back to the `g_ncm` version:**

```sh
systemctl disable --now usb-ncm-configfs.service
systemctl enable --now usb-ncm-gadget.service
```

**Remove this guide's setup completely:**

```sh
systemctl disable --now usb-ncm-configfs.service
rm /etc/systemd/system/usb-ncm-configfs.service /usr/local/bin/usb-ncm-configfs.sh
rm /etc/systemd/network/50-usb0.network      # only if the g_ncm guide doesn't use it any more
systemctl daemon-reload
networkctl reload
rm ~/usb-ncm-configfs.sh ~/usb-ncm-configfs.service ~/50-usb0.network   # optional: the copies
```

`disable --now` runs `stop`: `usb0` disappears and the PC sees the device
unplugged. The modules stay loaded until the next reboot, which is harmless.

## 7. How it was tested

Two tests. Their logs and files are in
[`usb-ncm-configfs/tests/`](usb-ncm-configfs/tests/).

### 7a. On the released image (QEMU)

The released image (`beaglebone-20261004-0244`) was booted in QEMU with its
own kernel (6.18.35), the script and service were added, and they were run
over SSH. Log:
[`log-released-image.txt`](usb-ncm-configfs/tests/log-released-image.txt).

| Check | Result |
| --- | --- |
| `configfs` mounted at boot | Yes, by systemd already (the script mounts it only if needed) |
| `modprobe usb_f_ncm` | Loaded `configfs`, `libcomposite`, `u_ether`, `usb_f_ncm` |
| Every setting in section 5, including the OS descriptor (`WINNCM`) | Accepted; the log shows the whole tree as built |
| Connecting (`UDC`) | Not possible: QEMU's board has no device-mode USB port. The script reported `no USB device controller in /sys/class/udc` and exited with 1. |
| A failed `start` | Removed the half-built gadget; a second `start` behaved the same |
| `stop` | Removed everything |
| The service under systemd | Ran the script; its message appeared in `journalctl` |
| `systemd-analyze verify` on the service file (on the build PC) | No errors |

### 7b. End to end, with `dummy_hcd` (Linux 6.18, 32-bit ARM)

`dummy_hcd` is a kernel driver that pretends to be both a USB device port
(for the gadget, the board's side) and a USB host port (the PC's side),
joined in software. A Linux 6.18 ARM test kernel was built:
* the same as the fuart guide's test kernel
  ([`qemu-virt.config`](how-to-create-fuart/qemu-test/qemu-virt.config));
* plus networking, `dummy_hcd`, configfs NCM and the host-side `cdc_ncm`
  driver ([`dummy-hcd.config`](usb-ncm-configfs/tests/dummy-hcd.config)).

The test script
[`dummy-hcd-init.sh`](usb-ncm-configfs/tests/dummy-hcd-init.sh) ran **this
guide's `usb-ncm-configfs.sh` unchanged**. To make pings really cross the USB
link instead of short-cutting inside one system, it moved the PC-side
interface into its own network namespace. Log:
[`log-dummy-hcd.txt`](usb-ncm-configfs/tests/log-dummy-hcd.txt).

```
$ usb-ncm-configfs.sh start
bbb-ncm connected to dummy_udc.0, interface usb0
USB device 1-1: 1d6b:0104 'OpenBMC' 'BeagleBone-OpenBMC-USB-network' serial 'evb-beaglebone' class ef, speed 480 Mbit/s
cdc_ncm 1-1:1.0 usb1: register 'cdc_ncm' at usb-dummy_hcd.0-1, CDC NCM (NO ZLP), 02:bb:00:00:00:01
$ ping -c 3 192.168.7.1                      # board -> PC
3 packets transmitted, 3 packets received, 0% packet loss
$ nsenter -t 102 -n ping -c 3 192.168.7.2    # PC -> board
3 packets transmitted, 3 packets received, 0% packet loss
$ usb-ncm-configfs.sh stop
bbb-ncm removed
usb 1-1: USB disconnect, device number 2
```

The ping times in the log (40–110 ms) come from the emulation, not the link.

### 7c. Not tested yet

* **On the BeagleBone itself,** with its real controller `musb-hdrc.0`.
* **The DHCP server on `usb0`.** It comes from the unchanged
  `50-usb0.network`, and neither test ran systemd-networkd on a connected
  `usb0`.
* **Real PCs:** Linux, and whether Windows picks its driver automatically.
