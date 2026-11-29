#!/bin/bash
# Downloads Linux 6.18 and builds a small 32-bit ARM kernel for QEMU's "virt"
# board, with module support and the kernel's locking checkers turned on.
# It also leaves behind what building fuart.ko needs (Module.symvers etc.).
#
# Usage:   ./build-test-kernel.sh WORKDIR
# Needs:   sudo apt install gcc-arm-linux-gnueabihf make flex bison bc \
#              libssl-dev libelf-dev curl xz-utils
# Takes:   about 5 minutes on 4 cores; uses about 2 GB in WORKDIR.

set -euo pipefail                                    # stop at the first error or unset variable
WORK=$(realpath -m "${1:?usage: build-test-kernel.sh WORKDIR}")  # where to put everything, as an absolute path
HERE=$(cd "$(dirname "$0")" && pwd)                  # this script's folder (holds qemu-virt.config)
KVER=6.18                                            # the kernel version (the same series as our BeagleBone image)
KMAKE="make ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-"  # build for 32-bit ARM with the cross compiler

mkdir -p "$WORK"                                     # create the work folder
cd "$WORK"                                           # work there
if [ ! -d "linux-$KVER" ]; then                      # not downloaded yet?
	curl -fL -o "linux-$KVER.tar.xz" \
		"https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVER.tar.xz"  # the official source tarball
	tar xf "linux-$KVER.tar.xz"                  # unpack it to linux-6.18/
fi
cd "linux-$KVER"                                     # into the kernel source

$KMAKE allnoconfig                                   # start with every option off
scripts/kconfig/merge_config.sh -m -O . .config "$HERE/qemu-virt.config"  # turn on our options
$KMAKE olddefconfig                                  # fill in everything that depends on them
$KMAKE -j"$(nproc)" zImage modules                   # build the kernel image, plus the files module builds need

echo "Kernel: $WORK/linux-$KVER/arch/arm/boot/zImage"  # where the result is
