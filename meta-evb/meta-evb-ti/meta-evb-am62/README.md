# OpenBMC on the TI SK-AM62

This layer adds the `evb-am62` machine: OpenBMC running on TI's AM62x starter
kit (SK-AM62, SK-AM62B), booting from an SD card.

It reuses TI's BSP (`am62xx-evm` from `meta-ti-bsp`) for the boot loaders,
firmware, kernel, device tree and SD card layout, and builds the standard
`obmc-phosphor-image` on top of it.

The full guide, including which image fits which board, the boot switches and
troubleshooting, is in [`am62/`](../../../am62/README.md).

## Build

```sh
. setup evb-am62
bitbake obmc-phosphor-image
```

The image is written to
`deploy-ti/images/evb-am62/obmc-phosphor-image-evb-am62.wic.xz`.

`evb-am62-k3r5` also shows up in the list of machines. It builds the first boot
stage for the chip's Cortex-R5 core and is used automatically; don't select it.
