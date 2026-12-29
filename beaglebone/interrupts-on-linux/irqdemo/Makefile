# Builds irqdemo.ko for the BeagleBone's kernel.
#   make KDIR=~/bbb-avsbus/linux-yocto
obj-m := irqdemo.o
KDIR ?= $(HOME)/bbb-avsbus/linux-yocto

# The options are explained in the AVSBus guide, step 5.
ARGS := ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- LOCALVERSION= \
        KCFLAGS=-fno-stack-protector KBUILD_MODPOST_WARN=1

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) $(ARGS) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) $(ARGS) clean
