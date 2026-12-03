#!/bin/busybox sh
/bin/busybox --install -s /bin
export PATH=/bin:/usr/local/bin
mount -t proc proc /proc; mount -t sysfs sysfs /sys; mount -t devtmpfs devtmpfs /dev
run() { echo "\$ $*"; eval "$*"; }
section() { echo; echo "### $*"; }
echo "===== configfs NCM test with dummy_hcd: Linux $(uname -r) $(uname -m) ====="

section "1. A USB device controller: dummy_hcd (board side) + its host controller (PC side)"
run "modprobe dummy_hcd"
run "modprobe cdc_ncm"
run "ls /sys/class/udc"

section "2. Build and connect the gadget with the guide's script"
run "usb-ncm-configfs.sh start"
sleep 3
run "usb-ncm-configfs.sh status"
run "cat /sys/class/udc/dummy_udc.0/state"

section "3. What the PC side (USB host) sees"
for d in /sys/bus/usb/devices/*; do [ -f $d/idVendor ] && [ "$(cat $d/idVendor)" = 1d6b ] && [ "$(cat $d/idProduct)" = 0104 ] && \
  echo "USB device $(basename $d): $(cat $d/idVendor):$(cat $d/idProduct) '$(cat $d/manufacturer)' '$(cat $d/product)' serial '$(cat $d/serial)' class $(cat $d/bDeviceClass), speed $(cat $d/speed) Mbit/s"; done
run "dmesg | grep -E 'cdc_ncm|usb [0-9-]+:|g_|configfs|dummy' | tail -n 12"

section "4. Network interfaces on both sides"
for n in /sys/class/net/*; do echo "$(basename $n)  mac $(cat $n/address)"; done
HOSTIF=""; for n in /sys/class/net/*; do [ "$(cat $n/address)" = 02:bb:00:00:00:01 ] && HOSTIF=$(basename $n); done
echo "board side: usb0 (02:bb:00:00:00:02); PC side: $HOSTIF (02:bb:00:00:00:01)"

section "5. Traffic across the USB link (PC side in its own network namespace)"
unshare -n sleep 600 &
NS=$!
sleep 1
run "ip link set dev $HOSTIF netns $NS"
run "nsenter -t $NS -n ip addr add 192.168.7.1/24 dev $HOSTIF"
run "nsenter -t $NS -n ip link set $HOSTIF up"
run "ip addr add 192.168.7.2/24 dev usb0"
run "ip link set usb0 up"
sleep 2
run "ping -c 3 192.168.7.1"
run "nsenter -t $NS -n ping -c 3 192.168.7.2"
run "cat /sys/class/net/usb0/statistics/tx_packets /sys/class/net/usb0/statistics/rx_packets"

section "6. Stop: the PC side sees it unplugged"
run "usb-ncm-configfs.sh stop"
sleep 2
run "ls /sys/class/net"
run "dmesg | grep -E 'disconnect|cdc_ncm' | tail -n 3"
kill $NS 2>/dev/null

section "Kernel warnings"
run "dmesg | grep -E 'WARNING:|BUG:|circular locking|inconsistent lock|sleeping function|ODEBUG' || echo none"
echo; echo "===== end ====="
poweroff -f
