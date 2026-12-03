#!/bin/sh
# usb-ncm-configfs.sh - the USB network gadget (CDC-NCM), built through configfs.
#
# Does the same job as "modprobe g_ncm" with ../usb-ncm/g_ncm.conf, but builds
# the USB device from parts under /sys/kernel/config/usb_gadget/. That also
# lets it tell Windows which driver to use (the "Microsoft OS descriptor").
#
#   usb-ncm-configfs.sh start     build the gadget and connect it to the USB port
#   usb-ncm-configfs.sh stop      disconnect it and take it apart
#   usb-ncm-configfs.sh status    show what exists
#
# Set UDC=name to choose the USB device controller (default: the first one in
# /sys/class/udc; on the BeagleBone that is the mini-USB port, musb-hdrc.0).

set -e                                                   # stop at the first failing command

CFG=/sys/kernel/config                                   # where configfs is mounted
G=$CFG/usb_gadget/bbb-ncm                                # our gadget's folder ("bbb-ncm" is our own name)
F=$G/functions/ncm.usb0                                  # its NCM function ("ncm" = type, "usb0" = our name for it)
C=$G/configs/c.1                                         # its one configuration ("c" = name, 1 = number)
DEV_MAC=02:bb:00:00:00:02                                # the board's MAC on the USB link (same as g_ncm.conf)
HOST_MAC=02:bb:00:00:00:01                               # the PC's MAC on the USB link (same as g_ncm.conf)

start() {
	modprobe usb_f_ncm                                   # the NCM function; also loads libcomposite, u_ether and configfs
	grep -q " $CFG configfs " /proc/mounts \
		|| mount -t configfs none "$CFG"                 # mount configfs if systemd hasn't already
	if [ -d "$G" ]; then                                 # left over from an earlier start?
		echo "$G already exists; run '$0 stop' first" >&2
		exit 1
	fi

	mkdir "$G"                                           # create the gadget: the kernel fills the folder with settings files
	trap 'stop >/dev/null 2>&1' EXIT                     # if any step below fails, take the half-built gadget apart again
	echo 0x1d6b > "$G/idVendor"                          # USB vendor ID: the Linux Foundation
	echo 0x0104 > "$G/idProduct"                         # its product ID for "Multifunction Composite Gadget"
	echo 0x0100 > "$G/bcdDevice"                         # our device version: 1.00
	echo 0x0200 > "$G/bcdUSB"                            # USB 2.0
	echo 0xEF > "$G/bDeviceClass"                        # these three say "the functions are described by
	echo 0x02 > "$G/bDeviceSubClass"                     #   Interface Association Descriptors", which NCM uses;
	echo 0x01 > "$G/bDeviceProtocol"                     #   Windows needs them to treat each function separately

	mkdir "$G/strings/0x409"                             # text shown to the PC, in US English (language 0x409)
	echo OpenBMC > "$G/strings/0x409/manufacturer"
	echo BeagleBone-OpenBMC-USB-network > "$G/strings/0x409/product"  # same name as the g_ncm version
	echo evb-beaglebone > "$G/strings/0x409/serialnumber"  # fixed, so the PC recognises the board each time

	mkdir "$C"                                           # the configuration the PC will select
	mkdir "$C/strings/0x409"
	echo "CDC NCM" > "$C/strings/0x409/configuration"    # its name
	echo 500 > "$C/MaxPower"                             # may draw up to 500 mA from the PC (the board can run from USB power)

	mkdir "$F"                                           # create the NCM function: this makes the board's usb0 interface
	echo $DEV_MAC > "$F/dev_addr"                        # fixed MAC addresses, so the PC sees the same adapter every time
	echo $HOST_MAC > "$F/host_addr"

	echo 1 > "$G/os_desc/use"                            # send the Microsoft OS descriptor
	echo 0xcd > "$G/os_desc/b_vendor_code"               # the request code Windows uses to ask for the details (any 0x01-0xfe)
	echo MSFT100 > "$G/os_desc/qw_sign"                  # the fixed signature Windows looks for
	echo WINNCM > "$F/os_desc/interface.ncm/compatible_id"  # "use Windows' built-in NCM driver for this function"

	ln -s "$F" "$C/"                                     # put the NCM function into the configuration
	ln -s "$C" "$G/os_desc/"                             # the configuration Windows reads the OS descriptor from

	UDC=${UDC:-$(ls /sys/class/udc | head -n 1)}         # the USB device controller to use
	if [ -z "$UDC" ]; then                               # none: no device-mode USB port in this kernel
		echo "no USB device controller in /sys/class/udc; nothing to connect the gadget to" >&2
		exit 1                                           # (the trap above removes the gadget again)
	fi
	echo "$UDC" > "$G/UDC"                               # connect: from now on the PC sees a USB network adapter
	trap - EXIT                                          # success: keep the gadget
	echo "bbb-ncm connected to $UDC, interface $(cat "$F/ifname")"
}

stop() {
	[ -d "$G" ] || return 0                              # nothing to do
	echo "" > "$G/UDC" 2>/dev/null || true               # disconnect from the USB port (the PC sees it unplugged)
	rm -f "$G/os_desc/c.1"                               # undo the links ...
	rm -f "$C/ncm.usb0"
	rmdir "$C/strings/0x409" "$C"                        # ... then remove the folders, innermost first
	rmdir "$F"                                           # removing the function removes usb0
	rmdir "$G/strings/0x409"
	rmdir "$G"
	echo "bbb-ncm removed"
}

status() {
	if [ ! -d "$G" ]; then echo "bbb-ncm: not built"; return 0; fi
	echo "bbb-ncm: built, UDC=[$(cat "$G/UDC")], interface $(cat "$F/ifname")"
	for u in /sys/class/udc/*; do [ -e "$u" ] && echo "$(basename "$u"): $(cat "$u/state")"; done
}

case "$1" in
	start) start ;;
	stop) stop ;;
	status) status ;;
	*) echo "usage: $0 start|stop|status" >&2; exit 2 ;;
esac
