#!/usr/bin/env bash
# =============================================================================
#  make-gp-image.sh IMAGE.wic.xz OUTPUT.wic.xz
#
#  Turns the SK-AM62 SD card image into one that starts on "GP" silicon.
#
#  AM62x chips come in two security types that matter here: HS-FS (SK-AM62B)
#  and GP (plain SK-AM62). The chip's built-in boot code loads tiboot3.bin from
#  the card, and that file must match the chip type. The image's boot partition
#  holds all versions; tiboot3.bin is the HS-FS one. This script replaces it
#  with tiboot3-am62x-gp-evm.bin. Nothing else differs between the two images.
#
#  Needs: xz-utils, mtools, fdisk (sfdisk). No root needed.
# =============================================================================
set -euo pipefail                       # stop at the first error

IN=${1:?usage: make-gp-image.sh IMAGE.wic.xz OUTPUT.wic.xz}
OUT=${2:?usage: make-gp-image.sh IMAGE.wic.xz OUTPUT.wic.xz}
WORK=$(mktemp -d)                       # a private temporary folder ...
trap 'rm -rf "$WORK"' EXIT              # ... removed again when the script ends

xz -dc "$IN" > "$WORK/card.wic"         # unpack the image

# Where the first partition (the FAT boot partition) starts, in bytes.
START=$(sfdisk --json "$WORK/card.wic" |
    python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][0]["start"] * 512)')
BOOT="$WORK/card.wic@@$START"           # mtools syntax: file@@offset

mcopy -i "$BOOT" ::tiboot3-am62x-gp-evm.bin "$WORK/gp.bin"   # read the GP version out
mcopy -o -i "$BOOT" "$WORK/gp.bin" ::tiboot3.bin             # overwrite tiboot3.bin with it

mcopy -i "$BOOT" ::tiboot3.bin "$WORK/check.bin"             # read it back ...
cmp "$WORK/gp.bin" "$WORK/check.bin"                         # ... and make sure it's the same

xz -T0 -c "$WORK/card.wic" > "$OUT"     # pack the result, using all CPU cores
echo "Wrote $OUT (GP boot file)"
