#!/bin/bash
# Builds fuart.ko and fuartctl for 32-bit ARM, puts them in a small RAM disk
# with busybox and the test script "init", and boots the test kernel in QEMU
# twice:
#   1. "plain": only the fake devices from fake_count=4
#   2. "dt":    QEMU's device tree plus the node in fuart-demo.dtsi
# The console output of each run is saved as WORKDIR/test-log-plain.txt and
# WORKDIR/test-log-dt.txt.
#
# Usage:   ./run-qemu-test.sh WORKDIR      (the same WORKDIR as build-test-kernel.sh)
# Needs:   sudo apt install qemu-system-arm device-tree-compiler curl

set -euo pipefail                                    # stop at the first error or unset variable
WORK=$(realpath -m "${1:?usage: run-qemu-test.sh WORKDIR}")  # the work folder, as an absolute path
HERE=$(cd "$(dirname "$0")" && pwd)                  # this script's folder (qemu-test/)
SRC=$(dirname "$HERE")                               # the guide folder with fuart.c etc.
KSRC=$WORK/linux-6.18                                # the kernel built by build-test-kernel.sh
QEMU=(qemu-system-arm -cpu cortex-a15 -smp 2 -m 256 -nographic -no-reboot)  # a 2-core ARMv7 machine with 256 MB

# --- 1. build the module and the tool for ARM ---
rm -rf "$WORK/fuart-build"                           # start clean
mkdir -p "$WORK/fuart-build"                         # a copy, so the guide folder stays free of build files
cp "$SRC"/{fuart.c,fuart.h,fuartctl.c,Makefile} "$WORK/fuart-build/"  # the four source files
make -C "$WORK/fuart-build" KDIR="$KSRC" ARCH=arm \
	CROSS_COMPILE=arm-linux-gnueabihf- TOOL_LDFLAGS=-static W=1  # fuart.ko + a static fuartctl; W=1 = extra warnings

# --- 2. get a static ARM busybox (shell, ls, insmod ...) from Ubuntu ---
BB=$WORK/busybox/usr/bin/busybox                     # where it ends up
if [ ! -x "$BB" ]; then                              # not there yet?
	mkdir -p "$WORK/busybox"                     # its own folder
	curl -fL -o "$WORK/busybox/busybox-static.deb" \
		http://ports.ubuntu.com/pool/main/b/busybox/busybox-static_1.37.0-7ubuntu1_armhf.deb  # Ubuntu's armhf package (the release build: update builds are deleted when replaced)
	dpkg-deb -x "$WORK/busybox/busybox-static.deb" "$WORK/busybox"  # unpack it
fi

# --- 3. the RAM disk (initramfs) ---
cat > "$WORK/initramfs.list" <<EOF
dir /bin 0755 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
dir /proc 0755 0 0
dir /sys 0755 0 0
dir /tmp 0755 0 0
file /bin/busybox $BB 0755 0 0
file /bin/fuartctl $WORK/fuart-build/fuartctl 0755 0 0
file /fuart.ko $WORK/fuart-build/fuart.ko 0644 0 0
file /init $HERE/init 0755 0 0
EOF
"$KSRC/usr/gen_init_cpio" "$WORK/initramfs.list" | gzip > "$WORK/initramfs.cpio.gz"  # pack the list into a cpio archive

# --- 4. a device tree with our fuart node added ---
"${QEMU[@]}" -M virt,dumpdtb="$WORK/virt.dtb"       # ask QEMU for the device tree it would give this machine
dtc -q -I dtb -O dts -o "$WORK/virt.dts" "$WORK/virt.dtb"  # binary -> text
cat "$WORK/virt.dts" "$HERE/fuart-demo.dtsi" > "$WORK/virt-fuart.dts"  # add our node (dtc merges the two "/ { }" blocks)
dtc -q -I dts -O dtb -o "$WORK/virt-fuart.dtb" "$WORK/virt-fuart.dts"  # text -> binary

# --- 5. boot twice and keep the console output ---
for mode in plain dt; do                             # the two runs
	extra=()                                     # no extra QEMU options for the plain run
	[ "$mode" = dt ] && extra=(-dtb "$WORK/virt-fuart.dtb")  # the dt run uses our device tree
	timeout 600 "${QEMU[@]}" -M virt "${extra[@]}" \
		-kernel "$KSRC/arch/arm/boot/zImage" -initrd "$WORK/initramfs.cpio.gz" \
		-append "console=ttyAMA0 quiet fuart_test=$mode" \
		| tr -d '\r' | tee "$WORK/test-log-$mode.txt"  # boot, strip serial line-ends, show and save
done

grep -h -E '^(PASS|FAIL)|failure\(s\)' "$WORK"/test-log-*.txt  # summary of the self-tests
