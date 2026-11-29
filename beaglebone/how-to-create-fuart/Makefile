# Builds the fuart kernel module (fuart.ko) and the fuartctl tool.
#
#   make                         both, for the kernel this PC is running
#   make module                  only fuart.ko
#   make fuartctl                only the tool
#   make clean                   delete everything built
#   make modules_install         copy fuart.ko into /lib/modules (Yocto's module class runs this)
#
# For another kernel or CPU, name its build folder and the cross compiler:
#   make KDIR=/path/to/linux-build ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-
# TOOL_LDFLAGS=-static links fuartctl with no shared libraries (used by the QEMU test).

ifneq ($(KERNELRELEASE),)                         # true when the kernel's build system reads this file
obj-m := fuart.o                                  # "build fuart.c as a loadable module, fuart.ko"
else                                              # true when you run "make" yourself

KDIR ?= $(or $(KERNEL_SRC),/lib/modules/$(shell uname -r)/build)  # KDIR, else Yocto's KERNEL_SRC, else the running kernel's build files
TOOL_CC ?= $(CROSS_COMPILE)gcc                    # the C compiler for fuartctl (cross compiler if given)
TOOL_LDFLAGS ?=                                   # extra link options, e.g. -static

all: module fuartctl                              # "make" with no target builds both

module:                                           # the kernel module
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules    # -C: use the kernel's build system; M=: build the module in this folder

fuartctl: fuartctl.c fuart.h                      # the tool; rebuilt when either file changes
	$(TOOL_CC) -Wall -Wextra -O2 -o $@ fuartctl.c $(TOOL_LDFLAGS)  # all warnings, optimised

modules_install:                                  # install fuart.ko under /lib/modules/<version>/updates
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules_install  # the kernel's own install step (honours INSTALL_MOD_PATH)

clean:                                            # "make clean"
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean      # remove the module build files
	rm -f fuartctl                            # remove the tool

.PHONY: all module modules_install clean          # these names are actions, not files

endif                                             # end of the two cases
