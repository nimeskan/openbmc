# How to create fuart: your own character device and ioctls, at every level

**fuart** ("fake UART") is a small Linux driver written from scratch. It
behaves like a simple UART: it has a baud rate and a data format, and it
sends and receives bytes. It shows every layer you'd write for a new
peripheral:
* the hardware (simulated here);
* how the hardware is described to Linux (device tree);
* the kernel driver;
* the `/dev` file;
* the `ioctl` contract;
* a user-space tool.

Each instance appears as `/dev/fuart0`, `/dev/fuart1` and so on.

> **Status: tested.** Built and run in three kernels:
> * **Linux 6.18 for 32-bit ARM**: the same version and CPU family as our
>   BeagleBone image. Run in QEMU twice: once with the module's fake
>   devices, once with a device-tree node.
> * **Ubuntu 24.04's own kernels, 6.8 and 7.0**, run in QEMU.
>
> In all three, every one of the tool's 12 self-tests passed, and the kernel's
> locking checkers reported nothing. The logs are in
> [`qemu-test/logs/`](qemu-test/logs/).
>
> It has **not** been run on the BeagleBone itself yet:
> [section 9](#9-running-it-on-the-beaglebone-not-done-yet) explains what
> that needs.

## Contents

1. [The files in this folder](#1-the-files-in-this-folder)
2. [Should a UART-like device be a character device?](#2-should-a-uart-like-device-be-a-character-device)
3. [The levels, and who writes each one](#3-the-levels-and-who-writes-each-one)
4. [How `open("/dev/fuart3")` reaches the driver](#4-how-opendevfuart3-reaches-the-driver)
5. [The code, file by file](#5-the-code-file-by-file)
6. [Instances: which code is used for fuart3](#6-instances-which-code-is-used-for-fuart3)
7. [Build and test it on your Ubuntu PC](#7-build-and-test-it-on-your-ubuntu-pc)
8. [How it was tested, and what testing found](#8-how-it-was-tested-and-what-testing-found)
9. [Running it on the BeagleBone (not done yet)](#9-running-it-on-the-beaglebone-not-done-yet)
10. [Real hardware: register addresses, interrupts and the device tree](#10-real-hardware-register-addresses-interrupts-and-the-device-tree)
11. [Removing it](#11-removing-it)

---

## 1. The files in this folder

Every line of code has a comment saying what it does.

| File | What it is |
| --- | --- |
| [`fuart.h`](fuart.h) | **The contract** between the driver and programs: the two structs passed through `ioctl()` and the four ioctl numbers. Both sides include it. |
| [`fuart.c`](fuart.c) | **The kernel module** (`fuart.ko`): the simulated hardware, the file operations (`open`, `read`, `write`, `poll`, `ioctl`), and creating and removing devices. |
| [`fuartctl.c`](fuartctl.c) | **The user-space tool**: one command per feature (`info`, `set`, `send`, `recv`, `stats`, `flush`), plus `test`, which checks everything. |
| [`Makefile`](Makefile) | Builds both, for your PC or (with a cross compiler) for ARM. |
| [`images/`](images/) | The four diagrams in this guide. [`diagrams/fuart_diagrams.py`](diagrams/fuart_diagrams.py) draws the two in sections 6 and 10, and [`diagrams/kernel_objects_diagrams.py`](diagrams/kernel_objects_diagrams.py) the two in section 4. |
| [`qemu-test/`](qemu-test/) | The scripts that test fuart in a virtual machine, and the logs of the runs (see [section 8](#8-how-it-was-tested-and-what-testing-found)). |

## 2. Should a UART-like device be a character device?

For a **real** UART, Linux already has a subsystem: the **serial core** (the
tty layer). A UART driver that registers with it gets `/dev/ttyXXX` for free,
and then all of these work with it unchanged:
* `stty` and `picocom`;
* a login prompt (getty);
* OpenBMC's serial-console server.

Programs set the baud rate with the standard `tcsetattr()` call instead of
your own ioctls.

A **custom character device with its own ioctls**, like fuart, is the right
choice for hardware that has **no** subsystem: a custom CPLD, an FPGA
mailbox, a test fixture. Doing fuart this way shows every layer, which is
the point of this guide. Just remember that only your own programs will
understand `/dev/fuart0`.

## 3. The levels, and who writes each one

| Level | Normally provided by | For fuart, we write |
| --- | --- | --- |
| Hardware | The chip's registers and interrupt | A **simulation**: two 256-byte FIFOs, plus a kernel timer that moves bytes at the baud rate. The timer stands in for the interrupt. |
| Description of the hardware | The board's device tree | Optional: a node with `compatible = "example,fuart"`. The module parameter `fake_count` can create devices instead. |
| Driver | A kernel module | A `platform_driver` with `probe()` and `remove()` |
| Device number and `/dev` file | The kernel's chrdev table, devtmpfs, udev | `alloc_chrdev_region`, `cdev_add`, `device_create` |
| What `open`, `read`, `write`, `poll` and `ioctl` do | The driver's `file_operations` | Five functions |
| The contract with user space | A uapi header | `fuart.h` |
| User-space tool | e.g. libgpiod's tools for GPIO | `fuartctl` |
| OpenBMC (optional) | A phosphor-* daemon | Not done here: a daemon that publishes fuart on D-Bus |

This matches the GPIO cheat sheets: `/dev/gpiochip0` is a character device
that the kernel's `gpiolib-cdev` creates, and `<linux/gpio.h>` is its uapi
header.

## 4. How `open("/dev/fuart3")` reaches the driver

1. In `probe()`, `device_create()` creates `/sys/class/fuart/fuart3` and
   announces the new device.
2. **devtmpfs**, the kernel's own file system mounted on `/dev`, creates
   `/dev/fuart3` straight away. It's a *character special file*: it holds
   only a device number, `254:3` in our test (major 254 = "the fuart driver",
   minor 3 = "instance 3"). Then systemd-udevd applies any rules you've
   written, for permissions or extra names.
3. When a program calls `open("/dev/fuart3")`, the kernel's file layer (the
   VFS) sees a character device and calls `chrdev_open()`.
4. `chrdev_open()` looks up `254:3` in the table that `cdev_add()` filled. It
   finds fuart3's `struct cdev`, installs our `file_operations` on the open
   file, and calls `fuart_open()`.
5. After that, `read`, `write`, `poll` and `ioctl` on that file descriptor go
   straight to our functions: `ioctl(fd, cmd, arg)` becomes
   `fuart_ioctl(file, cmd, arg)`.

### The kernel objects behind it

![Kernel objects: how they fit together](images/kernel-objects.svg)

Two parts of the kernel are involved, and fuart uses both:

* **The driver model** keeps track of what hardware exists, how it's
  connected, and which code handles it. It's what you see under `/sys`.
* **The file interface** is how a program reaches the hardware. It's what
  you see under `/dev`.

| Name | What it is |
| --- | --- |
| `struct device` | The base object for anything the kernel knows about: its parent, its bus, its driver, its class. It's almost never used alone; it's built into a more specific type. |
| **bus** | A kind of connection with a rule for pairing devices with drivers: `platform`, `i2c`, `spi`, `usb`, `pci`. |
| **platform device** | A device on the **platform bus**, a software-only bus for hardware the kernel can't detect: the SoC's own blocks at fixed addresses (UARTs, I2C and SPI controllers, GPIO banks). They normally come from device tree nodes. `i2c_client`, `spi_device` and `usb_device` are the same idea on the other buses. |
| **driver** | The code for one kind of device (`platform_driver`, `i2c_driver`, `spi_driver`). The bus pairs it with every matching device and calls its `probe()` once **for each one**. |
| **class** | A grouping by **what** a device does, not how it's connected: `leds`, `gpio`, `tty`, `net`, `hwmon`. |
| **class device** | A `struct device` that belongs to a class, made by `device_create()`. When it has a device number, devtmpfs makes the `/dev` file for it. |
| **character device** | A `/dev` file whose `open`, `read`, `write` and `ioctl` go to a driver's `file_operations`. It holds only a major:minor number; in the kernel, `cdev_add()` connects that number to the driver. |
| **module** | A `.ko` file of kernel code. Not the same as a driver: a module can hold several drivers, and a driver can be built into the kernel with no module. |

Following fuart3 through the diagram:

1. `platform_driver_register()` puts the driver on the platform bus, and
   `platform_device_register_simple()` adds the device `fuart.3`.
2. The bus sees that both are named `fuart` and calls `fuart_probe(fuart.3)`.
3. `probe()` calls `cdev_add()` (number 254:3 now leads to `fuart_fops`)
   and `device_create()` (the class device `fuart3`: child of `fuart.3`,
   member of class `fuart`, number 254:3).
4. devtmpfs makes `/dev/fuart3` from that number, and `open()` on it goes
   from 254:3, to the `cdev`, to `fuart_open()`.

### The folders in /sys

![/sys: one real tree, two indexes](images/sysfs-layout.svg)

Only `/sys/devices` holds the real directories, arranged by how each device
is connected. `/sys/bus` and `/sys/class` are indexes: every entry in them is
a shortcut (symlink) into `/sys/devices`. Each device's own `driver`,
`device` and `subsystem` entries are shortcuts too. From the test run:

```
$ ls /sys/devices/platform/fuart.3 /sys/devices/platform/fuart.3/fuart/fuart3
/sys/devices/platform/fuart.3:
driver           fuart            subsystem
driver_override  modalias         uevent

/sys/devices/platform/fuart.3/fuart/fuart3:
dev        device     subsystem  uevent
$ for l in ...; do echo "$l -> $(readlink $l)"; done      # each shortcut, and where it points
/sys/devices/platform/fuart.3/driver -> ../../../bus/platform/drivers/fuart
/sys/devices/platform/fuart.3/subsystem -> ../../../bus/platform
/sys/devices/platform/fuart.3/fuart/fuart3/device -> ../../../fuart.3
/sys/devices/platform/fuart.3/fuart/fuart3/subsystem -> ../../../../../class/fuart
/sys/bus/platform/devices/fuart.3 -> ../../../devices/platform/fuart.3
/sys/bus/platform/drivers/fuart/fuart.3 -> ../../../../devices/platform/fuart.3
/sys/class/fuart/fuart3 -> ../../devices/platform/fuart.3/fuart/fuart3
```

### Can a program open the `dev` file in /sys instead?

No. It only holds the number as text. What sends `open()` to a driver is the
**type** of the file, not where it is: when the kernel opens a file of type
`c` (character device), it takes the major:minor number stored in it and
looks up the `cdev`. The `dev` file in `/sys` is an ordinary read-only
attribute, and sysfs can't hold device files at all.

| | `/sys/class/fuart/fuart3/dev` | `/dev/fuart3` |
| --- | --- | --- |
| File type | A sysfs attribute (behaves like a plain text file) | A character special file |
| `open()` reaches | sysfs's own code, which prints the number | `fuart_open()`, through `fuart_fops` |
| `read()` returns | The text `254:3` | Whatever `fuart_read()` returns |
| `write()` and `ioctl()` | Refused | `fuart_write()` and `fuart_ioctl()` |
| Who uses it | devtmpfs and udev, to know which number to give `/dev/fuart3` | Programs |

`fuartctl` opens its file for reading and writing, so on the `dev` file it
fails at `open()` already. Opened read-only, the file would only give back
the text.

A device file also works outside `/dev`. `/dev` is only where devtmpfs puts
them; `mknod` makes one anywhere, but the kernel won't open it on a file
system mounted with the `nodev` option. From the test run (the test's `/tmp`
is a plain folder in its RAM disk, not a separate mount):

```
$ ls -l /sys/class/fuart/fuart3/dev /dev/fuart3
crw-------    1 0        0         254,   3 Jan  1 00:00 /dev/fuart3                  <- 'c': character device file
-r--r--r--    1 0        0             4096 Jan  1 00:00 /sys/class/fuart/fuart3/dev   <- '-': ordinary file, read-only
$ cat /sys/class/fuart/fuart3/dev
254:3
$ echo 1:1 > /sys/class/fuart/fuart3/dev; echo exit code $?
/init: eval: line 12: can't create /sys/class/fuart/fuart3/dev: Permission denied
exit code 1
$ fuartctl /sys/class/fuart/fuart3/dev info; echo exit code $?
/sys/class/fuart/fuart3/dev: Permission denied
exit code 1
$ mknod /tmp/myfuart c $(awk '$2=="fuart"{print $1}' /proc/devices) 3
$ ls -l /tmp/myfuart
crw-r--r--    1 0        0         254,   3 Jan  1 00:00 /tmp/myfuart
$ fuartctl /tmp/myfuart info                       # reaches fuart3, like /dev/fuart3
/tmp/myfuart: 9600 baud, 8N1, loopback on
$ mkdir -p /mnt; mount -t tmpfs -o nodev tmpfs /mnt
$ mknod /mnt/myfuart c $(awk '$2=="fuart"{print $1}' /proc/devices) 3
$ fuartctl /mnt/myfuart info; echo exit code $?     # same number, but nodev: refused
/mnt/myfuart: Permission denied
exit code 1
```

| Part | Meaning |
| --- | --- |
| `mknod <path> c <major> <minor>` | Create a device file: `c` for character device, then the two numbers |
| `$(awk '$2=="fuart"{print $1}' /proc/devices)` | fuart's major number, looked up in `/proc/devices` |
| `mount -t tmpfs -o nodev tmpfs /mnt` | A RAM file system where the kernel refuses to open device files |

On systemd systems `/tmp` is usually mounted with `nodev`; `findmnt /tmp`
shows its options. Use another folder there.

Sysfs files can talk to a driver in a different way. A driver can add its
own attribute files under its device, such as
`/sys/class/leds/<name>/brightness`. Reading or writing one calls the
driver's `show()` or `store()` function, for one value as text. That is
separate from `file_operations`, and has no `ioctl`. The `dev` file is one of
these attributes, but it belongs to the driver core, not to fuart.

### Does a driver have to create its own class?

No. fuart creates one so that this guide shows every piece. Most drivers
join a class that a kernel framework already owns, and the framework makes
the `/dev` file:

| Register with | Class you join | What you get |
| --- | --- | --- |
| `misc_register()` | `misc` | `/dev/<name>` with major 10. The simplest choice for a one-off device. |
| The serial core: `uart_register_driver()` + `uart_add_one_port()` | `tty` | A real serial port, `/dev/ttyXXX`, that works with `stty`, `picocom` and OpenBMC's console server (section 2) |
| `led_classdev_register()` | `leds` | `/sys/class/leds/<name>`, with no `/dev` file |
| `hwmon_device_register_with_info()` | `hwmon` | Sensor files that phosphor-hwmon reads |
| `gpiochip_add_data()` | `gpio` | `/dev/gpiochipN` |
| `register_netdev()` | `net` | A network interface such as `eth1`, with no `/dev` file |

With `misc_register()`, fuart would replace its class,
`alloc_chrdev_region()`, `cdev_add()` and `device_create()` with one
`struct miscdevice`. Its `file_operations` and ioctls would stay the same.

What happens with no class at all:

* `device_create()` refuses: Linux 6.18's `drivers/base/core.c` returns
  `-ENODEV` when the class is `NULL`.
* `cdev_add()` alone still works, but nothing creates `/dev/fuart3`
  (devtmpfs makes a file only when a `struct device` with a number is
  added), so you'd run `mknod` yourself, and there'd be no `/sys/class` entry
  for programs and udev rules to find.

Create your own class only for a new kind of device that no framework
covers.

### How an ioctl number is built

The `_IO`, `_IOR` and `_IOW` macros pack four fields into the 32-bit `cmd`:

```
bits 31-30  direction   01 = _IOW (user -> kernel), 10 = _IOR (kernel -> user), 11 = both
bits 29-16  size of the argument struct
bits 15-8   "magic" type number: one per driver
bits  7-0   command number inside the driver
```

These are the real values, printed by a program compiled with `fuart.h`:

| ioctl | Value | Direction, size, magic, number |
| --- | --- | --- |
| `FUART_IOC_GET_CONFIG` | `0x8008F501` | kernel -> user, 8 bytes, 0xF5, 1 |
| `FUART_IOC_SET_CONFIG` | `0x4008F502` | user -> kernel, 8 bytes, 0xF5, 2 |
| `FUART_IOC_GET_STATS` | `0x8018F503` | kernel -> user, 24 bytes, 0xF5, 3 |
| `FUART_IOC_FLUSH` | `0x0000F504` | no argument, 0xF5, 4 |

The GPIO code `0xC250B407` from the GPIO cheat sheet has the same layout:
both directions, size 0x250, magic 0xB4, command 7.

**Choosing the magic number:**
* The kernel lists the ones in use in
  `Documentation/userspace-api/ioctl/ioctl-number.rst`.
* In Linux 6.18's list, 0xF5 is free; 0xF3, 0xF6, 0xF8 and 0xF9 are taken.
* A clash wouldn't break anything, because only our driver interprets our
  codes. A unique number still helps catch "ioctl sent to the wrong file"
  mistakes.

## 5. The code, file by file

### 5.1 `fuart.h`: the contract

It holds:
* `struct fuart_config`: baud rate, data bits, parity, stop bits and flags
  (only `FUART_F_LOOPBACK` so far);
* `struct fuart_stats`: bytes sent, bytes received, and overruns;
* the four ioctl numbers.

Once programs use a header like this, it becomes an **ABI**: a binary
contract you can't change later. So:
* Use only fixed-size `__u8`, `__u32` and `__u64` types. Never use `int`,
  `long` or pointers, because a 32-bit program on a 64-bit kernel must see
  the same layout.
* Avoid padding holes. `fuart_config` is exactly 4 + 1 + 1 + 1 + 1 = 8
  bytes.
* The driver rejects flag bits it doesn't know (`FUART_F_ALL`), so a later
  version can add flags safely.
* To change a struct, add a new ioctl number; never edit an existing one.

### 5.2 `fuart.c`: the module

The file has five parts, in this order.

**1. The data.** `struct fuart` holds everything about **one** device. The
variables at file scope, marked `SHARED` in the comments, exist once for
all devices. [Section 6](#6-instances-which-code-is-used-for-fuart3) covers
this in detail.

**2. The simulated hardware: `fuart_hw_tick()`.** A kernel timer calls this
function about every tick (a tick is 1/HZ of a second: 10 ms on our test
kernel, 1 ms on Ubuntu's). Each time, it moves as many characters from the
TX FIFO to the RX FIFO as the line could carry since the last run:

* At 9600 baud with 8N1 framing, one character is 10 bits on the wire:
  start bit, 8 data bits, stop bit. So the line carries 960 characters per
  second.
* The function **measures** how many ticks really passed (`now -
  last_tick`) instead of assuming one. Testing showed why: the kernel's timer
  wheel never fires a timer early, so a timer re-armed for "the next tick"
  from inside its own callback runs **two** ticks later. See
  [section 8](#8-how-it-was-tested-and-what-testing-found).
* It keeps the leftover fraction of a character in `credit`, so no line time
  is lost to rounding.
* With loopback off, bytes are "sent" and counted, but they go nowhere.
* If RX is full, the byte is dropped and counted as an **overrun**, as a real
  UART does.

**3. The file operations.**

| Function | Called for | What it does |
| --- | --- | --- |
| `fuart_open` | `open()` | Finds this instance's `struct fuart` from the cdev and stores it in `file->private_data` |
| `fuart_read` | `read()` | Sleeps until RX has data (or returns `EAGAIN` with `O_NONBLOCK`), then copies it to the program |
| `fuart_write` | `write()` | Sleeps until TX has room, then copies in as much as fits. It may take fewer bytes than offered, so callers loop. |
| `fuart_poll` | `poll()`, `select()`, `epoll` | Reports "readable" if RX has data and "writable" if TX has room |
| `fuart_ioctl` | `ioctl()` | `GET_CONFIG`, `SET_CONFIG` (checked by `fuart_config_ok`; `EINVAL` if wrong), `GET_STATS`, `FLUSH`. Any other number gets `ENOTTY`, the convention for "not mine". |

Rules these follow, which apply to any driver:
* **Never dereference a user-space pointer.** Use `copy_to_user()` and
  `copy_from_user()` (or `kfifo_to_user()`); they return an error instead of
  crashing if the address is bad.
* **Validate everything** that comes from user space before using it.
* **Don't sleep while holding a spinlock.** The FIFO copies, which can sleep
  on a page fault, happen outside `hw_lock`.
* **Return `-ERESTARTSYS`** when a signal (Ctrl-C) interrupts a sleep. The
  kernel then restarts the call or fails it with `EINTR`.

**Locking:**
* **No lock around the FIFO data.** Each FIFO has exactly one producer and
  one consumer: TX is filled by `write()` and emptied by the timer, and RX
  the other way round. A kfifo is safe without a lock in that case. The two
  mutexes make sure there's only ever one reader and one writer.
* **`hw_lock` protects the settings and counters** against the timer. The
  timer runs as a *softirq*, so other code takes the lock with
  `spin_lock_bh()`, which also keeps the timer off this CPU while the lock is
  held.

**4. Creating and removing devices: `fuart_probe()` and `fuart_remove()`.**
`probe` runs once per device. It allocates that device's `struct fuart`,
reads `current-speed` from the device tree if there is one, takes the lowest
free number, registers `254:N`, creates `/dev/fuartN`, and starts the timer.
`remove` undoes each step in reverse.

**5. Loading and unloading the module: `fuart_init()` and `fuart_exit()`.**
`fuart_init` runs once:
* it reserves a major number with 8 minors (`alloc_chrdev_region`);
* it creates `/sys/class/fuart` (`class_register`);
* it registers the driver, and the driver's `probe` then runs for any
  matching device-tree nodes;
* it creates `fake_count` fake devices, which also triggers `probe` for each.

**Kernel-version differences.** Two small blocks let the same file build on
Linux 6.4 to 7.0:
* `timer_container_of()` was called `from_timer()` before 6.16;
* a `void` remove function was registered as `.remove_new` before 6.11.

### 5.3 `fuartctl.c`: the tool

```
fuartctl DEVICE info                       show the settings          (FUART_IOC_GET_CONFIG)
fuartctl DEVICE set BAUD [8N1] [loop|noloop]  change settings         (FUART_IOC_SET_CONFIG)
fuartctl DEVICE send TEXT                  write TEXT                 (write)
fuartctl DEVICE recv [TIMEOUT_MS]          print what arrives         (poll + read)
fuartctl DEVICE stats                      show the counters          (FUART_IOC_GET_STATS)
fuartctl DEVICE flush                      empty both FIFOs           (FUART_IOC_FLUSH)
fuartctl DEVICE test                       run every check, print PASS or FAIL
```

* `DEVICE` is a path such as `/dev/fuart3`. **The path is the only thing
  that chooses the instance.**
* Settings and buffered bytes live in the driver, not in the tool. So
  `send` in one run and `recv` in a later run works, as the test output in
  section 6 shows.

`test` checks:
1. the settings can be read and set;
2. 200 bytes come back unchanged through loopback;
3. the transfer takes about as long as 200 characters do at 9600 baud
   (208 ms), so it isn't instant;
4. bad settings and unknown flags are rejected with `EINVAL`;
5. an unknown ioctl gets `ENOTTY`;
6. a non-blocking read on an empty FIFO gets `EAGAIN`;
7. with loopback off, nothing comes back;
8. 256 bytes sent into a full RX FIFO are counted as exactly 256 overruns.

### 5.4 `Makefile`

| Command | Does |
| --- | --- |
| `make` | Builds `fuart.ko` and `fuartctl` for the kernel your PC is running |
| `make module` / `make fuartctl` | Only one of them |
| `make KDIR=/path/to/kernel-build ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf-` | Builds for another kernel and CPU |
| `make modules_install` | Installs `fuart.ko` under `/lib/modules/<version>/updates/`. Yocto's module class runs this; it also accepts Yocto's `KERNEL_SRC` in place of `KDIR`. |
| `make clean` | Deletes everything built |

The file has two halves. The kernel's build system reads the
`ifneq ($(KERNELRELEASE),)` half, which says only "build `fuart.c` as a
module". You run the other half.

## 6. Instances: which code is used for fuart3

![fuart: one driver, many instances](images/fuart-instances.svg)

There is one copy of the driver code, and it serves every instance. The only
thing that makes a call "about fuart3" is **which `struct fuart` pointer the
code is handed**. The code finds the right one in three places:

| When | How it finds fuart3's struct (`fu3`) |
| --- | --- |
| `open("/dev/fuart3")` | The kernel finds `&fu3->cdev` from the number 254:3; `fuart_open` steps back to `fu3` with `container_of` |
| every later `read`, `write`, `poll`, `ioctl` | `struct fuart *fu = file->private_data;` (saved by `fuart_open`) |
| the simulated hardware | the timer passes `&fu3->tick`; `timer_container_of` steps back to `fu3` |
| `rmmod` | `fuart_remove(fuart.3)` gets `fu3` back with `platform_get_drvdata` |

### What gets created, once and per instance

This is from the real test run, loaded with `insmod fuart.ko fake_count=4`:

```
$ grep fuart /proc/devices                  # ONCE: our major number
254 fuart
$ ls /sys/bus/platform/drivers/fuart         # ONCE: the driver, bound to 4 devices
fuart.0  fuart.1  fuart.2  fuart.3  module   uevent
$ ls -l /dev/fuart*                          # PER INSTANCE: one device file each
crw-------    1 0        0         254,   0 Jan  1 00:00 /dev/fuart0
crw-------    1 0        0         254,   1 Jan  1 00:00 /dev/fuart1
crw-------    1 0        0         254,   2 Jan  1 00:00 /dev/fuart2
crw-------    1 0        0         254,   3 Jan  1 00:00 /dev/fuart3
$ cat /sys/class/fuart/fuart3/dev            # PER INSTANCE: fuart3's number
254:3
$ readlink -f /sys/class/fuart/fuart3        # fuart3 belongs to platform device fuart.3
/sys/devices/platform/fuart.3/fuart/fuart3
```

Each instance keeps its own state:

```
$ fuartctl /dev/fuart3 set 9600 8N1 loop
/dev/fuart3: 9600 baud, 8N1, loopback on
$ fuartctl /dev/fuart3 send 'hello from fuart3'
sent 17 bytes
$ fuartctl /dev/fuart2 recv 300              # fuart2 has its own FIFOs: nothing there
received 0 bytes:
$ fuartctl /dev/fuart3 recv 1000
received 17 bytes: hello from fuart3
$ fuartctl /dev/fuart0 info                  # fuart0 still has its own settings
/dev/fuart0: 115200 baud, 8N1, loopback on
```

### The fuartN number is not the platform device's number

Instances get the **lowest free number** (`ida_alloc_max`), in the order
they are probed. The number in `fuart.3` is a separate thing. In the
device-tree test run, the device-tree node probes first, while the driver is
being registered, and takes 0:

```
fuart fuart-demo: fuart0 ready, 9600 baud      <- the device-tree node (current-speed = <9600>)
fuart fuart.0: fuart1 ready, 115200 baud
fuart fuart.1: fuart2 ready, 115200 baud
fuart fuart.2: fuart3 ready, 115200 baud
fuart fuart.3: fuart4 ready, 115200 baud       <- platform device fuart.3 is now /dev/fuart4
```

Real drivers give devices fixed numbers with device-tree **aliases**
([section 10.5](#105-fixed-numbers-aliases)).

## 7. Build and test it on your Ubuntu PC

Because the hardware is simulated, fuart runs on any Linux PC. There are two
ways to try it.

### 7.1 In a virtual machine, with your own Ubuntu kernel version (no risk)

This builds fuart against Ubuntu's real kernel headers and boots Ubuntu's
real kernel in QEMU. Nothing is loaded into your PC's kernel, and nothing is
installed:

```sh
sudo apt install build-essential qemu-system-x86 fakeroot cpio
cd beaglebone/how-to-create-fuart/qemu-test
uname -r                                     # e.g. 6.8.0-151-generic
./run-ubuntu-kernel-test.sh ~/fuart-work 6.8.0-151   # your version, without "-generic"
```

It prints the whole test run and ends with the PASS lines. The log is saved
as `~/fuart-work/test-log-ubuntu-6.8.0-151.txt`. It takes a minute or two.

### 7.2 Loading it into your PC's own kernel

```sh
sudo apt install build-essential linux-headers-$(uname -r)   # compiler + this kernel's build files
cd beaglebone/how-to-create-fuart
make                                         # builds fuart.ko and fuartctl
sudo insmod fuart.ko fake_count=4            # load: creates /dev/fuart0 ... /dev/fuart3
sudo dmesg | grep fuart                      # kernel messages
ls -l /dev/fuart*                            # the device files
sudo ./fuartctl /dev/fuart3 test             # every check
sudo rmmod fuart                             # unload: the /dev files disappear
make clean                                   # delete the build output
```

What to expect:
* **`make` prints two harmless notes.** "the compiler differs from the one
  used to build the kernel" appears when it's the same gcc under a different
  name. "Skipping BTF generation" means no debug type information, which
  fuart doesn't need.
* **`dmesg` says the module taints the kernel:** "loading out-of-tree module
  taints kernel", and on Ubuntu also "module verification failed: signature
  and/or required key missing". That only marks the kernel as running code
  that isn't part of it, which matters for bug reports. It goes away at the
  next reboot. In the tests, `/proc/sys/kernel/tainted` read 4096 ("O",
  out-of-tree module) on ARM, and 12288 on Ubuntu ("O" plus 8192, "E":
  unsigned module).
* **If Secure Boot is on, `insmod` fails** with "Key was rejected by
  service". Ubuntu then accepts only signed modules. Either sign `fuart.ko`
  with a key enrolled through `mokutil`, or use the virtual-machine method
  in 7.1. `mokutil --sb-state` shows whether Secure Boot is on.
* **The device files are root-only** (mode 0600), so `fuartctl` needs `sudo`.
  A udev rule such as `KERNEL=="fuart[0-9]*", MODE="0660", GROUP="dialout"`
  in `/etc/udev/rules.d/99-fuart.rules` would open them to a group. I haven't
  tested that rule.

The commands in 7.2 are exactly what the test scripts run inside the virtual
machines, but they haven't been run on a physical PC.

## 8. How it was tested, and what testing found

### The test setup

This repository's build machine can't load kernel modules, so the tests boot
real kernels in **QEMU**. All four runs use the same test script,
[`qemu-test/init`](qemu-test/init). It's the first program the test kernel
runs, and it:
1. loads fuart with `fake_count=4`;
2. lists what was created;
3. uses fuart3 alone;
4. checks the `/sys` shortcuts, that the `dev` file in `/sys` doesn't lead
   to the driver, and that a device file made with `mknod` does (outside
   `/dev`, and not on a `nodev` file system);
5. runs `fuartctl /dev/fuart3 test`;
6. checks that the module can't be unloaded while a file is open;
7. searches the kernel log for warnings.

Step 4 was added later, for section 4's diagrams. It runs in the ARM
fake-device run, which was repeated with it (both ARM runs were). The Ubuntu
logs are from the earlier script, without step 4.

| Run | Kernel | How | Log |
| --- | --- | --- | --- |
| ARM, fake devices | Linux 6.18, 32-bit ARM (ARMv7, like the BeagleBone's Cortex-A8) | [`build-test-kernel.sh`](qemu-test/build-test-kernel.sh) + [`run-qemu-test.sh`](qemu-test/run-qemu-test.sh) | [`arm-6.18-plain.txt`](qemu-test/logs/arm-6.18-plain.txt) |
| ARM, device tree | the same kernel, with [`fuart-demo.dtsi`](qemu-test/fuart-demo.dtsi) added to QEMU's device tree | same | [`arm-6.18-dt.txt`](qemu-test/logs/arm-6.18-dt.txt) |
| Ubuntu 24.04 | Ubuntu's `6.8.0-151-generic` (x86-64) | [`run-ubuntu-kernel-test.sh`](qemu-test/run-ubuntu-kernel-test.sh) | [`ubuntu-6.8.0-151.txt`](qemu-test/logs/ubuntu-6.8.0-151.txt) |
| Ubuntu 24.04 HWE | Ubuntu's `7.0.0-44-generic` (x86-64) | same | [`ubuntu-7.0.0-44.txt`](qemu-test/logs/ubuntu-7.0.0-44.txt) |

The ARM test kernel has the kernel's own checkers turned on (see
[`qemu-virt.config`](qemu-test/qemu-virt.config)):
* **lockdep** checks lock order and spinlocks used inconsistently with
  softirqs;
* **sleep-in-atomic checking** catches sleeping while holding a spinlock;
* **timer debug objects** catch timers freed while still running.

None of them reported anything. Both builds also use `W=1`, the kernel's
extra warnings, and they compile with no warnings.

### Results

All three kernels gave the same results:
* all 12 self-tests passed, on fuart3 (and on fuart0 in the device-tree run);
* the 200-byte round trip at 9600 baud took 198-218 ms on ARM (over two test
  sessions) and 208-209 ms on Ubuntu, against 208 ms of real line time. It
  can come in under 208 ms because the first timer run after `write()`
  counts all the line time since the previous run, up to 2 ticks (20 ms at
  the test kernel's `HZ=100`), including time before the bytes were written;
* 256 bytes sent into a full RX FIFO were counted as exactly 256 overruns;
* while a file was open, the module's reference count was 2 and `rmmod`
  failed with "Resource temporarily unavailable". Once the file was closed
  it was 0, and `rmmod` succeeded. This is what `.owner = THIS_MODULE` in
  `fuart_fops` does.
* step 4 (ARM): every shortcut in `/sys` pointed where
  [the diagram](images/sysfs-layout.svg) shows, and the `dev` file and the
  two `mknod` files behaved as section 4 describes.

### What testing found and fixed

1. **The simulated line ran at half speed.** The first version assumed the
   timer ran every tick and moved `baud / (10 x HZ)` characters each time. The
   200-byte test took 452 ms instead of about 210. Sampling the byte counter
   every 50 ms showed 9 characters every **20** ms.
   * The cause is in Linux 6.18's `kernel/time/timer.c`: `calc_index()` rounds
     a timer's expiry up ("The timer wheel has to guarantee that a timer does
     not fire early … Round up with level granularity to prevent this").
   * So a timer that re-arms itself for `jiffies + 1` runs two ticks later.
   * **Fix:** `fuart_hw_tick()` now measures the elapsed ticks and carries any
     leftover line time in `credit`.
2. **The test kernel couldn't sleep.** Starting from `allnoconfig` had
   switched off `CONFIG_COMPAT_32BIT_TIME`. Without it, glibc's `nanosleep()`
   fails with `ENOSYS` on 32-bit ARM, so every `sleep` returned at once and
   the overrun test failed. Normal 32-bit kernels have it on, including the
   BeagleBone's, because it defaults to on. The fix was in
   [`qemu-virt.config`](qemu-test/qemu-virt.config), not in fuart.
3. **My first "can't unload while open" test was wrong, not the driver.** It
   kept the file open from a background `sleep`, which had already exited
   when `rmmod` ran. The test now keeps the file open in the shell itself
   (`exec 3</dev/fuart1`), which shows the refusal.

### Running the ARM tests yourself

```sh
sudo apt install gcc-arm-linux-gnueabihf make flex bison bc libssl-dev libelf-dev \
                 curl xz-utils qemu-system-arm device-tree-compiler
cd beaglebone/how-to-create-fuart/qemu-test
./build-test-kernel.sh ~/fuart-work          # downloads Linux 6.18, builds it (about 5 minutes on 4 cores)
./run-qemu-test.sh ~/fuart-work              # builds fuart, boots twice, saves the logs
```

The QEMU console also prints a few lines that have nothing to do with fuart:
"Spectre v2: firmware did not set …" and "missing clock-frequency property".
They come from QEMU's virtual board.

## 9. Running it on the BeagleBone (not done yet)

A module only loads into the exact kernel it was built against: the same
version and the same configuration. The kernel checks a string called
**vermagic**. Our test kernel's says `6.18.0 SMP mod_unload ARMv7 thumb2
p2v8`. The BeagleBone's kernel is `linux-yocto` 6.18 with its own
configuration, and its build files exist only inside the image build. So
fuart.ko for the board has to be built **by the image build**.

The steps would be:

1. **Add a recipe** to `meta-evb/meta-evb-beaglebone`, for example
   `recipes-kernel/fuart/fuart_1.0.bb`. Copy Yocto's own example, which is in
   this repository at
   `upstream-layers/openembedded-core/meta-skeleton/recipes-kernel/hello-mod/hello-mod_0.1.bb`:
   * `inherit module`;
   * `SRC_URI` listing `fuart.c`, `fuart.h` and `Makefile`.

   Our `Makefile` already accepts Yocto's `KERNEL_SRC` and has the
   `modules_install` target that Yocto's module class runs. Both were tested
   against the 6.18 tree above. The recipe would set `MAKE_TARGETS =
   "module"`, so only the module is built there.
2. **Build `fuartctl`** with the cross compiler from
   [`cross-compile-a-gpio-program.md`](../cross-compile-a-gpio-program.md),
   the same way as the GPIO programs. Or add a second small recipe for it.
3. **Add `kernel-module-fuart`** to the image (`IMAGE_INSTALL:append`) and
   rebuild.
4. **Load it at boot with a small systemd service.** Our image has no
   `systemd-modules-load`, so Yocto's usual `KERNEL_MODULE_AUTOLOAD` won't
   load it. The service would run `modprobe fuart fake_count=4`, the same
   approach as the `g_ncm` service in the USB NCM guide.

None of this has been built or run yet. It needs an image rebuild, which
takes hours in the cloud build.

## 10. Real hardware: register addresses, interrupts and the device tree

fuart's "hardware" is two FIFOs and a timer. For a real chip, four things
change: where the registers are, how the chip tells the driver something
happened, how the device gets a fixed number, and the clocks, pins and power.
Everything from "the driver has bytes in a kfifo" upwards stays the same:
the file operations, the ioctls, `fuart.h` and the tool.

![From simulated to real hardware](images/fuart-real-hardware.svg)

The right-hand column is the BeagleBone's real UART0, from Linux 6.18's
`arch/arm/boot/dts/ti/omap/am33xx-l4.dtsi` and
`drivers/tty/serial/8250/8250_omap.c`.

### 10.1 The device-tree node of a real UART on our board

```dts
target-module@9000 {                    /* the UART0 module, at 0x44e09000 */
	...
	ranges = <0x0 0x9000 0x1000>;   /* child address 0 = parent address 0x9000 (inside 0x44e00000) */

	uart0: serial@0 {
		compatible = "ti,am3352-uart";    /* which driver: 8250_omap matches this */
		clock-frequency = <48000000>;     /* the UART's input clock, 48 MHz */
		reg = <0x0 0x1000>;               /* registers: 4 KB at child address 0 -> 0x44e09000 */
		interrupts = <72>;                /* line 72 on the AM335x interrupt controller (INTC) */
		status = "disabled";              /* the board's .dts sets "okay" to use it */
		dmas = <&edma 26 0>, <&edma 27 0>;
		dma-names = "tx", "rx";
	};
};
```

And in `am33xx.dtsi`: `aliases { serial0 = &uart0; … serial3 = &uart3; }`.

A device-tree node for a **real** fuart chip would look like this. The
address and interrupt line are made up for the example:

```dts
fuart0: serial@4a100000 {
	compatible = "example,fuart";     /* matches fuart_of_match in fuart.c */
	reg = <0x4a100000 0x1000>;        /* its registers: 4 KB at this physical address */
	interrupts = <99>;                /* its interrupt line on the interrupt controller */
	clocks = <&fuart_clk>;            /* the clock that drives it */
	pinctrl-names = "default";
	pinctrl-0 = <&fuart0_pins>;       /* pad mux: put its pins in UART mode */
	current-speed = <115200>;         /* start-up baud rate (fuart already reads this) */
};
```

### 10.2 Register addresses: `reg` → `ioremap` → `readl` and `writel`

The physical address in `reg` reaches `probe()` as a "memory resource". The
CPU can't use a physical address directly from kernel code, so the driver
**maps** it into kernel virtual memory and accesses registers through that
mapping. (The `devmem` tool in the LED guide uses the physical address,
from user space.)

The sketch below replaces fuart's kfifo with an imaginary register block. It
shows the shape of the code; it isn't part of the tested files.

```c
#define FUART_REG_DATA      0x00          /* write: send a byte; read: take a received byte */
#define FUART_REG_STATUS    0x04          /* bit 0: RX has data; bit 1: TX FIFO full */
#define FUART_REG_IRQ_EN    0x08          /* which events raise the interrupt */
#define FUART_REG_IRQ_STAT  0x0C          /* which events happened; write 1s to clear them */
#define FUART_ST_RX_READY   BIT(0)        /* "a received byte is waiting" */

struct fuart {
	void __iomem *base;               /* the mapped register block */
	int irq;                          /* Linux's number for our interrupt */
	...                               /* everything else as before */
};

/* in fuart_probe(): */
	fu->base = devm_platform_ioremap_resource(pdev, 0);  /* reg = <...> -> a usable kernel address; unmapped automatically */
	if (IS_ERR(fu->base))                                 /* no reg, or the range is taken */
		return PTR_ERR(fu->base);
```

`readl(fu->base + FUART_REG_STATUS)` reads a 32-bit register, and
`writel(value, fu->base + FUART_REG_DATA)` writes one. They also make sure the
compiler and CPU don't reorder or skip the access, which matters for
hardware.

### 10.3 Interrupts: `interrupts` → `platform_get_irq` → your handler

The interrupt line in the device tree is a *hardware* number on the
interrupt controller. `platform_get_irq()` turns it into Linux's own IRQ
number, which is a different number. `devm_request_irq()` then says "call
this function when that interrupt fires". On the BeagleBone the controller
is the AM335x's **INTC**, and `/proc/interrupts` lists every registered
handler.

```c
/* in fuart_probe(), after the ioremap: */
	fu->irq = platform_get_irq(pdev, 0);                  /* interrupts = <99> -> Linux IRQ number */
	if (fu->irq < 0)
		return fu->irq;
	ret = devm_request_irq(&pdev->dev, fu->irq, fuart_irq, 0,
			       dev_name(&pdev->dev), fu);     /* the last argument comes back to the handler */
	if (ret)
		return ret;
	writel(FUART_ST_RX_READY, fu->base + FUART_REG_IRQ_EN);  /* interrupt us when a byte arrives */

/* replaces fuart_hw_tick(): runs when the chip raises its interrupt */
static irqreturn_t fuart_irq(int irq, void *data)
{
	struct fuart *fu = data;                              /* the 'fu' given to devm_request_irq: this instance */
	u32 pending = readl(fu->base + FUART_REG_IRQ_STAT);   /* what happened? */

	if (!pending)                                         /* nothing: the line is shared with another device */
		return IRQ_NONE;
	spin_lock(&fu->hw_lock);                              /* we're in hard-IRQ context: plain spin_lock */
	while (readl(fu->base + FUART_REG_STATUS) & FUART_ST_RX_READY) {  /* each waiting byte */
		u8 c = readl(fu->base + FUART_REG_DATA);      /* take it from the chip */
		if (kfifo_put(&fu->rx, c))                    /* into the same RX kfifo as before */
			fu->stats.rx_bytes++;
		else
			fu->stats.overruns++;
	}
	spin_unlock(&fu->hw_lock);
	writel(pending, fu->base + FUART_REG_IRQ_STAT);       /* acknowledge, so the line goes quiet */
	wake_up_interruptible(&fu->rx_wait);                  /* exactly as fuart_hw_tick() does */
	return IRQ_HANDLED;
}
```

Notes:
* **Finding the instance.** The last argument of `devm_request_irq()` is
  how the handler knows which instance fired. It's the interrupt version of
  `file->private_data` and `timer_container_of`.
* **Locking changes with it.** The handler runs as a *hard* interrupt, so
  everywhere else `hw_lock` must be taken with `spin_lock_irqsave()` instead
  of `spin_lock_bh()`. Otherwise the handler could interrupt code holding
  the lock, on the same CPU, and wait for it forever. Lockdep reports exactly
  this mistake.
* **Handlers can't sleep.** If one needs to do slow work, use
  `devm_request_threaded_irq()`: a short handler runs in hard-IRQ context and
  the rest in a kernel thread.
* **Transmit** works the other way: enable a "TX FIFO has room" interrupt
  while the kfifo has bytes, and `writel` them to `FUART_REG_DATA` in the
  handler.

How the real driver does it, with line numbers in Linux 6.18 (`8250_omap.c`
calls into the serial core's `serial_port.c`):

| Step | Where |
| --- | --- |
| Get the `reg` resource | `platform_get_resource(pdev, IORESOURCE_MEM, 0)`, `8250_omap.c:1419` |
| Map it | `devm_ioremap(...)`, `8250_omap.c:1429` |
| Read the standard serial properties | `uart_read_port_properties()`, `8250_omap.c:1475` |
| Turn `interrupts` into an IRQ number | `platform_get_irq()`, `serial_port.c:267` |
| Turn the alias into the port number | `of_alias_get_id(..., "serial")`, `serial_port.c:262` |
| Install the handler | `devm_request_irq(..., omap8250_irq, ...)`, `8250_omap.c:1578` |
| Power management | `pm_runtime_enable()`, `8250_omap.c:1524` |

### 10.4 Clocks, pins and power

* **Clocks:** `clocks = <...>` in the node; in `probe`,
  `devm_clk_get_enabled()` turns the clock on and `clk_get_rate()` gives its
  frequency, for working out the baud-rate divisor. On the AM335x, the
  `ti,sysc` "target-module" around each peripheral also manages its clock
  and reset.
* **Pins:** `pinctrl-0 = <&...>` points to a pad-mux setting that puts the
  pins into UART mode. That's the same pad-mux register idea as in
  [`turn-on-led-guide.md`](../turn-on-led-guide.md), where USR3's pad is in
  mode 7 (GPIO). The kernel applies it before calling `probe`.
* **Power:** `pm_runtime_enable()` and `pm_runtime_get` / `pm_runtime_put`
  turn the block on only while it's in use.

### 10.5 Fixed numbers: aliases

fuart numbers instances in probe order. A real board needs stable names:
UART3 must always be `ttyS3`. The device tree does this with
`aliases { serial3 = &uart3; }`, and the serial core reads it with
`of_alias_get_id(np, "serial")`. For fuart it would look like this (a sketch,
not in the tested code):

```dts
aliases {
	fuart3 = &fuart_demo;               /* "the node labelled fuart_demo is fuart3" */
};
```

```c
#include <linux/of.h>                                  /* of_alias_get_id() */

/* in fuart_probe(), instead of ida_alloc_max(): */
	int alias = of_alias_get_id(pdev->dev.of_node, "fuart");  /* 3 for the node above; negative if none */

	if (alias >= 0)                                    /* the device tree chose a number */
		fu->id = ida_alloc_range(&fuart_ida, alias, alias, GFP_KERNEL);  /* exactly that one, or -ENOSPC if taken */
	else                                               /* no alias, e.g. a fake device */
		fu->id = ida_alloc_max(&fuart_ida, FUART_MAX - 1, GFP_KERNEL);  /* lowest free, as now */
```

### 10.6 Describing a new device properly

* **`compatible` strings** are `"vendor,device"`. Vendor prefixes are
  registered in the kernel's
  `Documentation/devicetree/bindings/vendor-prefixes.yaml`. `example` is fine
  for a private test, not for real hardware.
* **Each compatible needs a binding document**: a YAML schema under
  `Documentation/devicetree/bindings/` saying which properties are required
  (`reg`, `interrupts`, `clocks` …). `make dt_binding_check` validates the
  schema, and `make dtbs_check` checks device trees against it.
* **Adding a node to our BeagleBone:**
  * **Live:** use a device-tree overlay loaded by U-Boot. Our board's `.dtb`
    has no `__symbols__`, so the overlay has to target nodes by path
    (`target-path = "/"`), not by label.
  * **Permanently:** put it in the board's `.dts` through the Yocto layer.

## 11. Removing it

Nothing in this guide changes the BeagleBone image or your PC permanently.

* **On a PC where you loaded it:** `sudo rmmod fuart`. The `/dev/fuart*`
  files and `/sys/class/fuart` disappear at once. The kernel stays marked as
  tainted until the next reboot.
* **Build output:** `make clean` in this folder.
* **Test work folders:** delete the folder you gave the scripts, e.g.
  `rm -rf ~/fuart-work`.
