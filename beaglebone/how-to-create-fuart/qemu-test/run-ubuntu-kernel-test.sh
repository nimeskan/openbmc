#!/bin/bash
# Tests fuart inside a real Ubuntu kernel, booted in QEMU, without loading
# anything into your own PC's kernel. Downloads Ubuntu's kernel image and
# header packages (no root needed, nothing is installed), builds fuart.ko
# against those headers, and boots the kernel with the same test script
# ("init") as run-qemu-test.sh. The console output is saved as
# WORKDIR/test-log-ubuntu-KVERSION.txt.
#
# Usage:   ./run-ubuntu-kernel-test.sh WORKDIR KVERSION
#          KVERSION is like 6.8.0-151 (Ubuntu 24.04's kernel) or 7.0.0-44 (its HWE kernel);
#          "uname -r" on your PC shows yours (drop the "-generic").
# Needs:   Ubuntu 24.04, and: sudo apt install build-essential qemu-system-x86 fakeroot cpio

set -euo pipefail                                    # stop at the first error or unset variable
WORK=$(realpath -m "${1:?usage: run-ubuntu-kernel-test.sh WORKDIR KVERSION}")  # work folder, absolute
KV=${2:?usage: run-ubuntu-kernel-test.sh WORKDIR KVERSION}  # e.g. 6.8.0-151
HERE=$(cd "$(dirname "$0")" && pwd)                  # this script's folder (qemu-test/)
SRC=$(dirname "$HERE")                               # the guide folder with fuart.c etc.
PKG=$WORK/ubuntu-$KV                                 # downloads and unpacked packages go here

# --- 1. download Ubuntu's packages and unpack them (nothing is installed) ---
mkdir -p "$PKG/debs"                                 # a folder for the .deb files
cd "$PKG/debs"                                       # apt-get download saves into the current folder
COMMON=$(apt-cache depends "linux-headers-$KV-generic" | awk '/Depends: linux.*headers/{print $2; exit}')  # the shared headers package
apt-get download "linux-image-$KV-generic" "linux-headers-$KV-generic" "$COMMON" busybox-static  # kernel, headers, busybox
for f in *.deb; do dpkg-deb -x "$f" "$PKG/root"; done  # unpack each into one folder tree
KDIR=$PKG/root/usr/src/linux-headers-$KV-generic     # the headers: what "make" needs to build a module
VMLINUZ=$PKG/root/boot/vmlinuz-$KV-generic           # the kernel image QEMU boots
BB=$(find "$PKG/root" -name busybox -type f | head -1)  # the static busybox binary

# --- 2. build fuart.ko against those headers, and a static fuartctl ---
rm -rf "$PKG/fuart-build" && mkdir -p "$PKG/fuart-build"  # a clean copy of the sources
cp "$SRC"/{fuart.c,fuart.h,fuartctl.c,Makefile} "$PKG/fuart-build/"
make -C "$PKG/fuart-build" KDIR="$KDIR" TOOL_LDFLAGS=-static W=1  # module + tool; W=1 = extra warnings

# --- 3. the RAM disk: busybox, the tool, the module, the test script ---
RD=$PKG/ramdisk                                      # the folder that becomes the RAM disk
rm -rf "$RD" && mkdir -p "$RD"/{bin,dev,proc,sys,tmp}  # its empty folders
cp "$BB" "$RD/bin/busybox"                           # the shell and basic commands
cp "$PKG/fuart-build/fuartctl" "$RD/bin/"            # our tool
cp "$PKG/fuart-build/fuart.ko" "$RD/"                # our module
cp "$HERE/init" "$RD/init" && chmod 755 "$RD/init"   # the test script, run as the first program
(cd "$RD" && fakeroot sh -c 'mknod dev/console c 5 1 && find . | cpio -o -H newc --quiet') \
	| gzip > "$PKG/initramfs.cpio.gz"            # fakeroot lets mknod work without root; cpio packs the folder

# --- 4. boot the Ubuntu kernel and keep the console output ---
timeout 900 qemu-system-x86_64 -m 512 -smp 2 -nographic -no-reboot \
	-kernel "$VMLINUZ" -initrd "$PKG/initramfs.cpio.gz" \
	-append "console=ttyS0 quiet fuart_test=plain" \
	| tr -d '\r' | tee "$WORK/test-log-ubuntu-$KV.txt"  # boot, strip serial line-ends, show and save

grep -E '^(PASS|FAIL)|failure\(s\)' "$WORK/test-log-ubuntu-$KV.txt"  # summary of the self-test
