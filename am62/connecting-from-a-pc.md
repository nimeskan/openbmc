# Connecting to the SK-AM62 from Ubuntu or Windows

> **First draft.** Port numbers and names come from
> [TI's guide (SPRUJ40)](https://www.ti.com/lit/pdf/spruj40), section 2.1.6.9,
> and from the image's configuration. Not tried on a board yet.

| Way in | Cable | Works when | Use it for |
| --- | --- | --- | --- |
| **A. Serial console** | Micro-USB to **J15** | Always, even while the board boots | The first boot, and whenever the network doesn't work |
| **B. Network** | Ethernet to either port | Once Linux runs | SSH, the web UI, Redfish |

## A. Serial console

One USB cable carries four serial ports. Only the first is the console:

| Order on the PC | Port on the chip | What it is |
| --- | --- | --- |
| **1st** | SoC UART0 | **The console**: U-Boot, then Linux (`ttyS2`) |
| 2nd | SoC UART1 | Messages from TI's security firmware |
| 3rd | WKUP UART0 | Messages from TI's power-management firmware |
| 4th | MCU UART0 | Free |

J15's converter gets its power from the PC, so the ports stay even when the
board is off. You can open the console first and power the board afterwards,
which shows you the very first line.

**Use J15.** The other micro-USB port, J16, is the XDS110 debug probe.

### Ubuntu

```sh
sudo usermod -aG dialout $USER      # once, then log out and in again
sudo apt install picocom
ls /dev/ttyUSB*                     # four new names, for example ttyUSB0 to ttyUSB3
picocom -b 115200 /dev/ttyUSB0
```

| Part | Meaning |
| --- | --- |
| `usermod -aG dialout $USER` | Add yourself (`-a` append, `-G` to a group) to the group that may open serial ports |
| `-b 115200` | The speed, in bits per second |
| Ctrl-A, then Ctrl-X | Leave picocom |

If another USB serial cable is plugged in, the numbers start higher. This name
always means the board's first port, whatever the number:

```sh
ls -l /dev/serial/by-id/ | grep if00
```

### Windows

1. Open **Device Manager → Ports (COM & LPT)**. Four new COM ports appear when
   you plug the cable in. If they show up without a driver, install FTDI's
   [VCP driver](https://ftdichip.com/drivers/vcp-drivers/).
2. Open **PuTTY**, choose **Serial**, enter the lowest of the four COM numbers
   and the speed `115200`, and click **Open**.

### Log in

At `evb-am62 login:` use **`root`** and **`0penBmc`** (a zero first). Change it
with `passwd`.

## B. Network

The board asks for an address by DHCP, so there are two easy setups.

**Through your router:** plug the board in, then on the console:

```sh
ip -brief addr
```

It lists each network port with its address. The board has two Ethernet ports,
so expect `eth0` and `eth1`; use the one that has an address.

**One cable straight to the PC:** the same steps as for the BeagleBone. Follow
[the Ubuntu guide, part B](../beaglebone/connecting-from-an-ubuntu-pc.md#b-direct-ethernet-cable-ubuntu--beaglebone-no-router)
or [the Windows guide, part B](../beaglebone/connecting-from-a-windows-pc.md),
and write `evb-am62.local` wherever they say `evb-beaglebone.local`.

### Use it

| What | How |
| --- | --- |
| SSH | `ssh root@evb-am62.local` (works in Ubuntu and in Windows PowerShell) |
| Copy a file to the board | `scp FILE root@evb-am62.local:` |
| Web UI | `https://evb-am62.local/`, user `root`. The browser warns about the certificate because the BMC made it itself; continue anyway. |
| Redfish | `curl -k -u root https://evb-am62.local/redfish/v1/Managers/bmc` (on Windows use `curl.exe`) |

`-k` accepts that self-made certificate, and `-u root` logs in; curl asks for
the password.

## If it doesn't work

| What you see | Likely cause | What to do |
| --- | --- | --- |
| No new serial ports | A charge-only cable, or J16 | A data cable in **J15** |
| Four ports, all silent | The board isn't starting | [README, section 9](README.md#9-troubleshooting) |
| Boot messages, then silence | It's waiting for you | Press Enter |
| `picocom`: permission denied | Not in the `dialout` group yet | Log out and in again after `usermod` |
| `evb-am62.local` isn't found | No name lookup between the PC and board | Use the address from `ip -brief addr` |
| `ssh`: host key has changed | You wrote a new image, which has new keys | `ssh-keygen -R evb-am62.local` |
