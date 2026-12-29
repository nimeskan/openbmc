# Interrupts on Linux, for an engineer who knows MCUs

This guide follows an interrupt through Linux on our BeagleBone Black, from
the hardware line to the driver's handler and on to a program. The main
example is the board's **UART driver**, which is already running on your
board. At the end you write and load an interrupt handler of your own.

It assumes you know interrupts well on a Cortex-M or similar MCU, and that
Linux is new to you.

> **Status**
> * The kernel source links and line numbers are for **Linux 6.18.35**, the
>   version in our image. The image's kernel has a few Yocto patches on top;
>   none of them changes the files linked here.
> * The example driver, `gpiomon` and the trace commands were run **on the
>   image's own kernel, in QEMU**. QEMU has no AM335x, so its interrupt
>   controller, UART and GPIO are different ones there.
> * **Nothing here has been run on the BeagleBone itself yet.** Where a
>   section shows output that you should expect on the board, it says so.
>   [Section 15](#15-what-was-tested) has the details.

## Contents

1. [The short version](#1-the-short-version)
2. [The hardware: UART, INTC and CPU](#2-the-hardware-uart-intc-and-cpu)
3. [The first instructions: vector table and entry code](#3-the-first-instructions-vector-table-and-entry-code)
4. [From the entry code to the driver](#4-from-the-entry-code-to-the-driver)
5. [How the handler gets connected at boot](#5-how-the-handler-gets-connected-at-boot)
6. [The UART driver's handler](#6-the-uart-drivers-handler)
7. [After the handler: where the rest of the work runs](#7-after-the-handler-where-the-rest-of-the-work-runs)
8. [The UART with DMA](#8-the-uart-with-dma)
9. [GPIO pins: a second interrupt controller](#9-gpio-pins-a-second-interrupt-controller)
10. [Sharing data with a handler](#10-sharing-data-with-a-handler)
11. [Priorities and latency](#11-priorities-and-latency)
12. [Watch it on your board](#12-watch-it-on-your-board)
13. [Write your own interrupt handler](#13-write-your-own-interrupt-handler)
14. [When it goes wrong](#14-when-it-goes-wrong)
15. [What was tested](#15-what-was-tested)

---

## 1. The short version

On a Cortex-M, the hardware finds your handler. On this board, the hardware
only says "there is an interrupt", and **software finds the handler**.

![Who finds the handler?](images/cortex-m-and-a8.svg)

What you know, and what Linux has in its place:

| On your MCU | On the BeagleBone with Linux |
| --- | --- |
| NVIC | **INTC**, the AM335x's interrupt controller. It has 128 inputs and one output to the CPU. |
| `UART0_IRQHandler` in the vector table | `omap8250_irq()`, registered at run time with `devm_request_irq()` |
| `UART0_IRQn` in the vendor header | `interrupts = <72>;` in the device tree |
| `NVIC_EnableIRQ(UART0_IRQn)` | `enable_irq(irq)`. Registering a handler normally does it too. |
| `NVIC_SetPriority()` | Nothing. Linux gives all interrupts the same priority. |
| A handler interrupted by a more urgent one | Doesn't happen. A handler always runs to its end. |
| `__disable_irq()` / `__enable_irq()` | `spin_lock_irqsave()` / `spin_unlock_irqrestore()` |
| "Set a flag, do the work in `main()`" | Wake a thread, or queue a work item |
| The handler reads a global variable | The handler gets a pointer (`dev_id`) to its device's data |

Three consequences to keep in mind:

* **Handlers must be short.** While one runs, every other interrupt waits.
* **A handler can't wait for anything.** It has no thread of its own that
  could be put to sleep.
* **Latency varies.** A Cortex-M enters a handler in a fixed, small number of
  cycles. Here it depends on what the kernel was doing.

## 2. The hardware: UART, INTC and CPU

### The UART

UART0 is at `0x44e09000`. Its receive FIFO holds 64 bytes. It raises its
interrupt line when:

* the FIFO holds **48 bytes** (the driver's setting), or
* bytes are waiting and nothing new has arrived for about **4 character
  times**, or
* there was a line error (overrun, parity, framing, break), or
* there is room in the transmit FIFO, if the driver asked for that.

The line stays active until the cause is gone. For received data, that means
until the driver has read the FIFO. This is a **level** interrupt, and all
INTC inputs are treated as level interrupts.

### The INTC

The INTC is at `0x48200000`. The driver for it,
[`irq-omap-intc.c`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/irqchip/irq-omap-intc.c#L28), uses these registers:

| Register | Offset | What the driver does with it |
| --- | --- | --- |
| `INTC_SIR` | `0x40` | Reads the number of the active interrupt (bits 6:0) |
| `INTC_CONTROL` | `0x48` | Writes 1: "I have the number, look for the next interrupt" |
| `INTC_MIR_CLEAR0..3` | `0x88`, `0xa8`, `0xc8`, `0xe8` | Writes a 1 to **unmask** an input. 32 inputs per register. |
| `INTC_MIR_SET0..3` | `0x8c`, `0xac`, `0xcc`, `0xec` | Writes a 1 to **mask** an input |
| `INTC_ILR0..127` | `0x100` up | Priority of each input. The driver **never sets these**, except to restore them after sleep. |

Some of the inputs, from the AM335x device tree:

| Input | Source | | Input | Source |
| --- | --- | --- | --- | --- |
| 12 | EDMA (DMA finished) | | 70 | I2C0 |
| 28 | eMMC | | 72 | **UART0** |
| 30 | I2C2 | | 73, 74 | UART1, UART2 |
| 41, 42 | Ethernet receive, transmit | | 44, 45, 46 | UART3, UART4, UART5 |
| 64 | SD card | | 96, 98, 32, 62 | GPIO0, GPIO1, GPIO2, GPIO3 |

### The CPU

The Cortex-A8 has two interrupt inputs: **IRQ** and **FIQ** (a second, faster
one). Linux uses only IRQ here. So all 128 INTC inputs arrive at the CPU on
**one wire**.

## 3. The first instructions: vector table and entry code

### What the CPU does by itself

When the IRQ input is active and interrupts are enabled, the Cortex-A8:

1. copies the status register (CPSR) to `SPSR_irq`;
2. puts the return address, plus 4, in `LR_irq`;
3. switches to **IRQ mode**, which has its own SP and LR;
4. disables further IRQs;
5. jumps to address **`0xffff0018`**.

That's all. Compare it with a Cortex-M:

| | Cortex-M | Cortex-A8 |
| --- | --- | --- |
| Registers saved by hardware | R0–R3, R12, LR, PC, xPSR, on the stack | None. The return address and status go to two special registers. |
| A vector table slot contains | The **address** of a handler | An **instruction** (here: a branch) |
| Slots for interrupts | One per interrupt | One for all of them |
| Interrupts during the handler | Higher priorities allowed | Off, until software turns them on |

### The vector table

It has 8 slots, for all the reasons the CPU can leave normal execution:

```asm
	W(b)	vector_rst          @ 0xffff0000  reset
	W(b)	vector_und          @ 0xffff0004  undefined instruction
	W(ldr)	pc, .               @ 0xffff0008  system call (patched to jump to vector_swi)
	W(b)	vector_pabt         @ 0xffff000c  instruction fetch failed
	W(b)	vector_dabt         @ 0xffff0010  data access failed (also: page faults)
	W(b)	vector_addrexcptn   @ 0xffff0014  unused
	W(b)	vector_irq          @ 0xffff0018  every interrupt
	W(b)	vector_fiq          @ 0xffff001c  FIQ, unused
```

It's in [`entry-armv.S`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/kernel/entry-armv.S#L1091).
At boot, the kernel copies it to `0xffff0000`
([`traps.c`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/kernel/traps.c#L882)).

### `vector_irq`: leave IRQ mode at once

Linux doesn't handle interrupts in IRQ mode. IRQ mode has a stack of only
**4 words**, and [`vector_irq`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/kernel/entry-armv.S#L952) uses 3 of them:

1. subtracts 4 from LR, so that it's the exact return address;
2. saves R0, LR and the old status there;
3. switches to **SVC mode**, the mode the kernel normally runs in. IRQs stay
   off;
4. looks at which mode was interrupted, and branches:

| The interrupt arrived while the CPU was running | Next |
| --- | --- |
| A program (user mode) | [`__irq_usr`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/kernel/entry-armv.S#L440) |
| The kernel (SVC mode) | [`__irq_svc`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/kernel/entry-armv.S#L226) |

### `__irq_svc` and `__irq_usr`: save everything

Both save **all** registers on the current thread's kernel stack, as a
`struct pt_regs` (18 words). Then
[`irq_handler`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/kernel/entry-armv.S#L42) switches the stack pointer to a separate
**interrupt stack** of 8 KB and calls the first C function,
`generic_handle_arch_irq()`.

So there are three stacks involved:

| Stack | Size | Used for |
| --- | --- | --- |
| IRQ mode stack | 4 words | The first few instructions |
| Kernel stack of the interrupted thread | 8 KB | The saved registers |
| Interrupt stack | 8 KB | All handlers, including yours |

On an MCU without an RTOS you may be used to large buffers on the stack. In a
kernel handler, keep local variables small.

## 4. From the entry code to the driver

This is the whole path for our example. Sections 4, 6 and 7 go through it.

![The path of one UART interrupt](images/uart-interrupt-path.svg)

### Step 6: `generic_handle_arch_irq()`

```c
	irq_enter();                      /* "we are inside an interrupt now" */
	old_regs = set_irq_regs(regs);
	handle_arch_irq(regs);            /* a function pointer: the interrupt controller's function */
	set_irq_regs(old_regs);
	irq_exit();                       /* leaving; runs pending softirqs (section 7) */
```

[`kernel/irq/handle.c`](https://github.com/gregkh/linux/blob/v6.18.35/kernel/irq/handle.c#L279).
`handle_arch_irq` was set once at boot, to `omap_intc_handle_irq`.

### Step 7: `omap_intc_handle_irq()`: which input is it?

Shortened:

```c
	irqnr = intc_readl(INTC_SIR);                     /* the one register read that matters */
	if (/* the "spurious" bits are set */) {          /* the interrupt went away again */
		omap_ack_irq(NULL);
		return;
	}
	irqnr &= ACTIVEIRQ_MASK;                          /* bits 6:0 -> 72 */
	generic_handle_domain_irq(domain, irqnr);
```

[`irq-omap-intc.c`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/irqchip/irq-omap-intc.c#L328). This is
the software version of what the NVIC does in hardware.

It handles **one** interrupt per entry. If another one is waiting, the CPU
takes the exception again right after returning.

### Step 8: from number to table entry

Linux has a `struct irq_desc` for each interrupt. It's the table entry that
replaces the vector table slot:

| Field | For UART0 | Meaning |
| --- | --- | --- |
| `handle_irq` | `handle_level_irq` | How to treat this *kind* of interrupt |
| `irq_data.chip` | functions that write the INTC's mask registers | How to mask, unmask and acknowledge it |
| `action` | `omap8250_irq` and its `dev_id` | The registered handler, or a list of them |

[`generic_handle_domain_irq()`](https://github.com/gregkh/linux/blob/v6.18.35/kernel/irq/irqdesc.c#L723) looks up input 72 in the
INTC's **irq domain** (its number table), and calls that entry's
`handle_irq`.

### Step 9: `handle_level_irq()`

```c
	mask_ack_irq(desc);               /* mask input 72, then write 1 to INTC_CONTROL */
	if (!irq_can_handle(desc))        /* no handler, or disabled: leave it masked */
		return;
	kstat_incr_irqs_this_cpu(desc);   /* the count you see in /proc/interrupts */
	handle_irq_event(desc);           /* call the handler(s) */
	cond_unmask_irq(desc);            /* unmask input 72 again */
```

[`kernel/irq/chip.c`](https://github.com/gregkh/linux/blob/v6.18.35/kernel/irq/chip.c#L685). Why mask it?
The UART's line is still active here, because nobody has read the FIFO yet.

**You don't write to the interrupt controller in your handler.** This code
does it for you. Your handler only has to remove the cause *in the device*.

### Step 10: call the handler

```c
	for_each_action_of_desc(desc, action) {
		res = action->handler(irq, action->dev_id);
		...
```

[`kernel/irq/handle.c`](https://github.com/gregkh/linux/blob/v6.18.35/kernel/irq/handle.c#L177).
For UART0, `action->handler` is `omap8250_irq`, and `dev_id` points to that
UART's data. That's how one function serves all six UARTs.

If the handler returns with interrupts enabled, the kernel prints a warning
and turns them off again.

## 5. How the handler gets connected at boot

On your MCU the connection between UART0 and its handler is made by the
linker. Here it's made while the kernel starts.

![How the UART driver's handler gets into the table](images/connected-at-boot.svg)

### The device tree has the number

```dts
intc: interrupt-controller@48200000 {
	compatible = "ti,am33xx-intc";        /* which driver */
	interrupt-controller;
	#interrupt-cells = <1>;               /* one number describes an interrupt */
	reg = <0x48200000 0x1000>;
};

uart0: serial@0 {
	compatible = "ti,am3352-uart";        /* which driver */
	interrupts = <72>;                    /* INTC input 72 */
	...
};
```

From [`am33xx.dtsi`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/boot/dts/ti/omap/am33xx.dtsi#L216) and
[`am33xx-l4.dtsi`](https://github.com/gregkh/linux/blob/v6.18.35/arch/arm/boot/dts/ti/omap/am33xx-l4.dtsi#L202). The first one also
says `interrupt-parent = <&intc>`: numbers belong to the INTC unless a node
says otherwise.

### Two kinds of number

| Number | Example | Where it's used |
| --- | --- | --- |
| **Hardware number** (`hwirq`) | 72 | Device tree, reference manual, INTC registers |
| **Linux number** (`irq`) | 27 | Every kernel function, first column of `/proc/interrupts` |

Linux gives out its own numbers because there are several controllers, and
each of them counts from 0 (section 9). The Linux number can change between
kernel versions. **Never write it in code.** Ask for it with
`platform_get_irq()`.

### The steps

| Step | When | What | Where |
| --- | --- | --- | --- |
| 1 | Early in boot | The INTC driver resets the controller, creates its irq domain, and installs `omap_intc_handle_irq` | [`intc_of_init`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/irqchip/irq-omap-intc.c#L384) |
| 2 | UART driver starts (`probe`) | 72 is turned into a Linux number | [`platform_get_irq`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/serial_port.c#L267) |
| 3 | Same function, later | The handler is registered, but not enabled yet (`IRQ_NOAUTOEN`) | [`devm_request_irq`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_omap.c#L1597) |
| 4 | A program opens `/dev/ttyS0` | The UART's own interrupt enable register is set, and the INTC input is unmasked | [`enable_irq`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_omap.c#L779) |

Step 4 has a practical effect: **a UART that no program has open gives no
interrupts.** Its count in `/proc/interrupts` stays where it is.

### The registration call

```c
	ret = devm_request_irq(&pdev->dev, up.port.irq, omap8250_irq, 0,
			       dev_name(&pdev->dev), priv);
```

| Argument | Here | Meaning |
| --- | --- | --- |
| 1 | `&pdev->dev` | The device. The `devm_` version removes the handler by itself when the driver leaves. |
| 2 | `up.port.irq` | The Linux number |
| 3 | `omap8250_irq` | The handler |
| 4 | `0` | Flags. `IRQF_TRIGGER_RISING` and others choose the edge; `IRQF_SHARED` allows several handlers on one line. |
| 5 | `44e09000.serial` | The name shown in `/proc/interrupts` |
| 6 | `priv` | `dev_id`: handed to the handler every time |

## 6. The UART driver's handler

UART0 is the serial console, so the driver doesn't use DMA for it. That makes
it the simpler example.

### Step 11: `omap8250_irq()`

Shortened, from [`8250_omap.c`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_omap.c#L644):

```c
static irqreturn_t omap8250_irq(int irq, void *dev_id)
{
	struct omap8250_priv *priv = dev_id;                    /* which UART is it? */
	struct uart_8250_port *up = serial8250_get_port(priv->line);
	struct uart_port *port = &up->port;

	if (up->dma) { ... }                                    /* section 8 */

	lsr = serial_port_in(port, UART_LSR);                   /* line status: data? errors? */
	iir = serial_port_in(port, UART_IIR);                   /* interrupt cause */
	ret = serial8250_handle_irq(port, iir);                 /* the shared 8250 code */
	...
	return IRQ_RETVAL(ret);                                 /* IRQ_HANDLED or IRQ_NONE */
}
```

The return value matters:

| Return value | Meaning |
| --- | --- |
| `IRQ_HANDLED` | "It was my device, and I dealt with it" |
| `IRQ_NONE` | "It wasn't my device". If nearly all of 100,000 interrupts end like this, the kernel turns the line off. |
| `IRQ_WAKE_THREAD` | "Now run my threaded handler" (section 7) |

### Step 12: read the FIFO

[`serial8250_handle_irq_locked()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_port.c#L1792) checks what there is to
do. For received data it calls
[`serial8250_rx_chars()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_port.c#L1654):

```c
	int max_count = 256;
	do {
		serial8250_read_char(up, lsr);            /* one byte: ch = serial_in(up, UART_RX) */
		if (--max_count == 0)                     /* don't stay here forever */
			break;
		lsr = serial_in(up, UART_LSR);            /* another one? */
	} while (lsr & (UART_LSR_DR | UART_LSR_BI));

	tty_flip_buffer_push(&port->state->port);         /* hand over to a worker thread */
```

It's the loop you'd write on an MCU. Reading the last byte makes the UART's
interrupt line inactive, so there's no flag to clear.

[`serial8250_read_char()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_port.c#L1586) also counts errors. You can see the
counts on the board with `cat /proc/tty/driver/serial`:

| Count | Meaning |
| --- | --- |
| `rx`, `tx` | Bytes received and sent |
| `oe` | Overrun: the hardware FIFO was full and bytes were lost |
| `fe`, `pe`, `brk` | Framing errors, parity errors, breaks |
| `bo` | The kernel's own buffer was full and bytes were lost |

### Sending

When a program writes to `/dev/ttyS0`, the bytes go into a buffer in memory.
The driver then enables the "room in the transmit FIFO" interrupt. Each time
it fires, the handler calls
[`serial8250_tx_chars()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_port.c#L1671), which refills the FIFO.
When the buffer is empty, it disables that interrupt again. Otherwise it
would fire all the time, because an empty FIFO always has room.

### How much time does the handler have?

The interrupt comes at 48 bytes and the FIFO holds 64. So the handler must
start reading before 16 more bytes arrive:

| Speed | Time for 16 bytes | Interrupts per second, line always busy |
| --- | --- | --- |
| 115,200 | 1.39 ms | 240 |
| 921,600 | 173 µs | 1,900 |
| 3,000,000 | 53 µs | 6,250 |

If it starts later, bytes are lost and `oe` goes up. Section 11 is about what
can delay it.

### Steps 14 and 15: from the buffer to `read()`

`tty_flip_buffer_push()` doesn't process the bytes. It
[queues a work item](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/tty_buffer.c#L528). Then:

1. A kernel worker thread runs
   [`flush_to_ldisc()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/tty_buffer.c#L462). It gives the bytes to the terminal
   layer (`n_tty`), which handles things like echo, backspace and Ctrl-C.
2. The terminal layer wakes the program that waits in `read()`, and
   [`n_tty_read()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/n_tty.c#L2195) copies the bytes to it.

This is a real trace from the image's kernel, in QEMU. One character was typed
on the serial console. QEMU's UART driver is called `pl011`, and its interrupt
controller uses `handle_fasteoi_irq` where ours uses `handle_level_irq`:

```
          <idle>-0       [000] d.h1.    15.774858: generic_handle_domain_irq <-gic_handle_irq
          <idle>-0       [000] d.h1.    15.775016: handle_fasteoi_irq <-handle_irq_desc
          <idle>-0       [000] d.h1.    15.775109: __handle_irq_event_percpu <-handle_irq_event_percpu
          <idle>-0       [000] d.h1.    15.775182: pl011_int <-__handle_irq_event_percpu
          <idle>-0       [000] d.h2.    15.775681: pl011_fifo_to_tty <-pl011_int
          <idle>-0       [000] d.h1.    15.776362: tty_flip_buffer_push <-pl011_int
    kworker/u4:1-13      [000] .....    15.776979: flush_to_ldisc <-process_scheduled_works
    kworker/u4:1-13      [000] .....    15.777019: n_tty_receive_buf2 <-tty_port_default_receive_buf
```

How to read it:

| Part | Meaning |
| --- | --- |
| `<idle>-0` | What the CPU was doing when the interrupt came: nothing |
| `d` | Interrupts are **d**isabled |
| `h` | Inside a **h**ard interrupt handler |
| `15.774858` | Time in seconds |
| `A <-B` | Function A was called by function B |

In the last two lines the thread is `kworker` and both letters are gone. That
is the hand-over from the interrupt to a thread.

## 7. After the handler: where the rest of the work runs

On an MCU you keep the handler short by setting a flag, and `main()` does the
rest. Linux has several places for "the rest":

![Where the work can run](images/where-work-runs.svg)

### Which one should I use?

| Your situation | Use |
| --- | --- |
| A few register reads and writes, some bytes to copy | The hard handler alone |
| The device is on I2C or SPI, so reading it means waiting for a transfer | A **threaded handler** |
| The rest isn't urgent | A **work item** |
| A program should react | Let it wait in `read()` or `poll()`, and wake it |
| Networking, DMA callbacks | Softirqs and tasklets. The kernel uses them; for a new driver, take a threaded handler. |

### Threaded handler

```c
	ret = devm_request_threaded_irq(dev, irq,
					my_hard,          /* interrupts off: check, stamp, return IRQ_WAKE_THREAD */
					my_thread,        /* a thread: may sleep, may use I2C */
					IRQF_ONESHOT, "my-device", me);
```

* Linux makes a thread just for this handler, called `irq/<number>-<name>`.
  It has a **real-time priority**
  ([`sched_set_fifo`](https://github.com/gregkh/linux/blob/v6.18.35/kernel/irq/manage.c#L1252)), so it runs before all normal
  programs.
* `IRQF_ONESHOT` keeps the interrupt masked until the thread has finished.
  You need it for level interrupts: the line stays active until the thread
  has talked to the device. It's also required if you pass `NULL` as the hard
  handler.

### Softirqs and tasklets

When the hard handler is done, `irq_exit()` checks whether any **softirqs**
are pending, and runs them right there
([`__irq_exit_rcu`](https://github.com/gregkh/linux/blob/v6.18.35/kernel/softirq.c#L713)). They run with interrupts
**on**, so a new interrupt can come in between. But they still can't sleep.
If they take longer than about 2 ms, or 10 rounds, the rest is left to a
thread called `ksoftirqd/0`.

A **tasklet** is a function that a driver asks to have run as a softirq.

### Going back

Finally the entry code restores the registers. Before it does, it checks
whether a more important thread was woken. If so, it switches to that thread
and not back to the interrupted one. Our kernel is built with
`CONFIG_PREEMPT=y`, so this also works when the *kernel* was interrupted.
FreeRTOS's `portYIELD_FROM_ISR()` does the same job.

### What a handler may do

| | Hard handler | Softirq, tasklet | Threaded handler, work item |
| --- | --- | --- | --- |
| Read and write registers | Yes | Yes | Yes |
| `spin_lock()` | Yes | Yes | Yes |
| `mutex_lock()` | **No** | **No** | Yes |
| `msleep()`, `wait_for_completion()` | **No** | **No** | Yes |
| I2C or SPI transfer that waits | **No** | **No** | Yes |
| `kmalloc(..., GFP_KERNEL)` | **No** | **No** | Yes |
| `kmalloc(..., GFP_ATOMIC)` | Yes | Yes | Yes |
| `complete()`, `wake_up()`, `schedule_work()` | Yes | Yes | Yes |
| Floating point | **No** | **No** | **No** |

The rule behind the table: anything that might *wait* needs a thread that can
be put to sleep.

## 8. The UART with DMA

UART1 and UART2 have DMA channels in the device tree, so the driver uses DMA
for them. It asks for blocks of exactly **48 bytes**. What happens depends on
how much data arrives:

| Data | Who moves it | Which interrupt |
| --- | --- | --- |
| 48 bytes | The DMA controller (EDMA), all in one go | INTC input **12**, "DMA finished". The driver's callback runs as a tasklet and starts the next block. |
| Fewer than 48, then silence | The **CPU** | The UART's own interrupt (73 for UART1) after about 4 character times |

So a message of 100 bytes gives two DMA interrupts (96 bytes) and one UART
interrupt (4 bytes). That's how a message of any length gets through: the DMA
never has to know how long it is.

> **A bug in our kernel version.** In 6.18.35, a DMA callback that finds no
> data leaves the driver thinking that DMA is still running
> ([`__dma_rx_do_complete`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/tty/serial/8250/8250_omap.c#L918)). In a
> simulation with the real driver functions, the second short message was
> followed by 48 wrong bytes, and after that the driver did without DMA.
> Kernel 6.18.40 and later have the fix. We haven't seen it on the board.
> The console (UART0) isn't affected, because it doesn't use DMA.

## 9. GPIO pins: a second interrupt controller

Each GPIO controller has 32 pins but only **one** INTC input for all of them.
So a pin's interrupt is dispatched twice:

![A GPIO pin has two interrupt controllers in a row](images/gpio-second-level.svg)

* First dispatch: INTC input 98 → the GPIO driver's handler.
* Second dispatch:
  [`omap_gpio_irq_handler()`](https://github.com/gregkh/linux/blob/v6.18.35/drivers/gpio/gpio-omap.c#L559) reads the GPIO
  controller's status register, clears the bits of edge interrupts, and calls
  the handler of each pin that is set.

You'd write the same `if (status & PIN_28)` code on an MCU whose GPIO port
shares one interrupt. Here it's done for you: every pin gets a Linux
interrupt number of its own, and `gpiod_to_irq()` tells you which.

The status bit is cleared **before** your handler runs. So an edge that comes
while your handler is running isn't lost. Several edges in that time count as
one.

You don't need a driver to react to a pin. From the shell:

```sh
gpiofind P9_12                      # prints for example: gpiochip0 28
gpiomon --rising-edge gpiochip0 28  # prints a line for each rising edge
```

| Part | Meaning |
| --- | --- |
| `gpiofind P9_12` | Finds the controller and the pin number for a header pin. Use what it prints in the next command. |
| `gpiomon` | Registers an interrupt on the pin, then waits in `read()` for events |
| `--rising-edge` | Only 0 → 1. Without it: both edges. |

Stop it with Ctrl-C.

## 10. Sharing data with a handler

The problem is the same as on an MCU: the handler can change data while other
code is using it. On an MCU you'd write `__disable_irq()`. In a driver:

```c
	unsigned long flags;

	spin_lock_irqsave(&me->lock, flags);         /* interrupts off, previous state in flags */
	count = me->count;                           /* the shared data */
	me->count = 0;
	spin_unlock_irqrestore(&me->lock, flags);    /* back to the previous state */
```

| Shared between | In the thread | In the handler |
| --- | --- | --- |
| Hard handler and a thread | `spin_lock_irqsave()` | `spin_lock()` |
| Tasklet and a thread | `spin_lock_bh()` | `spin_lock()` |
| Two threads (also a threaded handler) | `mutex_lock()` | – |

* **Why a lock, if turning interrupts off is enough?** On our single-core
  board it is enough, and the lock itself costs nothing: this kernel is built
  without multi-core support. But the same driver should also work on a chip
  with four cores, such as the AM62.
* **Keep it short.** All interrupts wait while you hold such a lock.
* **Never sleep** between lock and unlock.
* `volatile` isn't the tool for this in the kernel. The lock also tells the
  compiler that the data may have changed.

To wake a thread from a handler, use a `completion`:
`wait_for_completion()` in the thread, `complete()` in the handler. It's like
giving a binary semaphore from an ISR in an RTOS. The example in section 13
does this.

## 11. Priorities and latency

### Priorities

* The INTC can sort interrupts by priority, but the Linux driver leaves all
  of them equal.
* A handler is never interrupted by another handler.
* What you *can* give a priority to is **threads**. That's a good reason to
  move work into threaded handlers.

### What delays a handler

| Cause | How long |
| --- | --- |
| Code that has interrupts off, such as `spin_lock_irqsave()` sections | Usually microseconds |
| Another handler that is running | As long as it takes |
| The entry code, and memory that isn't in the cache | It varies. We haven't measured it on the board. |
| **A kernel message printed on the serial console** | About **7 ms** for an 80-character line at 115,200 baud. The kernel sends it with interrupts off. |

The last one is by far the longest, and easy to avoid:

```sh
dmesg -n 1      # only emergencies go to the serial console; dmesg still shows everything
```

It lasts until the next reboot.

Threaded handlers and work items wait longer, because the scheduler has to
run them. A work item has normal priority, so a busy system can delay it by
many milliseconds.

### If you need better guarantees

| Need | Choice |
| --- | --- |
| Tens to hundreds of microseconds, most of the time | A hard handler, short, as in this guide |
| A bound that also holds under load | The kernel's real-time option (`PREEMPT_RT`). It isn't in our image. |
| A microsecond or less, every time | Not Linux. Use hardware (timers, DMA, FIFOs), the AM335x's PRU cores, or a separate MCU. |

These are rules of thumb, not measurements on our board. The example in
section 13 lets you measure it.

## 12. Watch it on your board

Log in with SSH for this, so that the serial console is free for
experiments.

### Who has which interrupt?

```sh
cat /proc/interrupts
```

Expect lines of this form (the numbers will differ):

```
           CPU0
 27:       1234      INTC  72 Level     44e09000.serial
```

| Column | Meaning |
| --- | --- |
| `27:` | Linux number |
| `1234` | How many so far |
| `INTC` | Which controller. For GPIO pins it's the GPIO controller's name, such as `4804c000.gpio`. |
| `72` | Hardware number, as in the device tree |
| `Level` | Trigger type |
| `44e09000.serial` | The name the driver gave |

Now watch the count, and type something on the **serial console**:

```sh
watch -n 1 'grep 44e09000.serial /proc/interrupts'
```

Every key gives at least one interrupt for the key. The echo that is sent
back can add one more.

### Where do the functions live?

```sh
grep -E ' (vector_irq|omap_intc_handle_irq|handle_level_irq|omap8250_irq)$' /proc/kallsyms
```

`/proc/kallsyms` lists the address of every function in the running kernel.
From our image's kernel:

```
c0101208 t omap_intc_handle_irq
c0198cb0 T handle_level_irq
c07dc884 t omap8250_irq
ffff1024 t vector_irq
```

`vector_irq` is at the top of memory, next to the vector table. The others are
normal kernel code.

### See the whole call chain

The kernel can record each call of a function, together with how it got
there. Over SSH:

```sh
cd /sys/kernel/tracing
echo 0 > tracing_on
echo omap8250_irq > set_ftrace_filter
echo function > current_tracer
echo 1 > options/func_stack_trace
echo > trace
echo 1 > tracing_on
```

Press **one key on the serial console**. Then:

```sh
echo 0 > tracing_on
head -n 40 trace
```

| Command | Meaning |
| --- | --- |
| `echo 0 > tracing_on` | Stop recording |
| `echo omap8250_irq > set_ftrace_filter` | Only record this function |
| `echo function > current_tracer` | Record function calls |
| `echo 1 > options/func_stack_trace` | Also record who called it |
| `echo > trace` | Delete old records |
| `echo 1 > tracing_on` | Start recording |

If `/sys/kernel/tracing` is empty, run
`mount -t tracefs tracefs /sys/kernel/tracing` first.

Expect, read from bottom to top, the path of section 4:

```
 => omap8250_irq
 => __handle_irq_event_percpu
 => handle_irq_event_percpu
 => handle_irq_event
 => handle_level_irq
 => handle_irq_desc
 => omap_intc_handle_irq
 => generic_handle_arch_irq
 => __irq_svc
 => ... what the CPU was doing before
```

To see the hand-over to the worker thread as well, as in the trace in
section 6:

```sh
echo 0 > options/func_stack_trace
echo omap8250_irq serial8250_rx_chars tty_flip_buffer_push flush_to_ldisc n_tty_receive_buf2 > set_ftrace_filter
echo > trace
echo 1 > tracing_on       # press a key on the serial console, then:
echo 0 > tracing_on
head -n 40 trace
```

Turn everything off again:

```sh
echo nop > current_tracer
echo > set_ftrace_filter
cd
```

## 13. Write your own interrupt handler

[`irqdemo/irqdemo.c`](irqdemo/irqdemo.c) is a small kernel module. It drives one GPIO
pin, which is wired to a second pin, and handles the second pin's interrupt.
It measures how long each stage from section 7 takes to start:

| Stage | Function | What it shows |
| --- | --- | --- |
| Hard handler | `demo_hard()` | Interrupt latency |
| Threaded handler | `demo_thread()` | Plus waking a real-time thread |
| Work item | `demo_work()` | Plus waking a normal kernel thread |

Every line of the file has a comment. The interrupt part is this:

```c
static irqreturn_t demo_hard(int irq, void *data)          /* interrupts are off here */
{
	hard.t = ktime_get_ns();                            /* note the time first */
	schedule_work(&demo_work_item);                     /* ask for the work item */
	return IRQ_WAKE_THREAD;                             /* ask for the threaded handler */
}

static irqreturn_t demo_thread(int irq, void *data)        /* runs in the thread "irq/NN-irqdemo" */
{
	thread.t = ktime_get_ns();
	complete(&thread_done);                             /* wake the measuring thread */
	return IRQ_HANDLED;
}

	/* in demo_init(): */
	irq = gpiod_to_irq(pin_in);                         /* the pin's interrupt -> Linux's number */
	ret = request_threaded_irq(irq, demo_hard, demo_thread,
				   IRQF_TRIGGER_RISING, "irqdemo", NULL);
```

### 13.1 Wire it

With the board **off**, connect one jumper wire:

| From | To |
| --- | --- |
| **P9_23** (GPIO1_17, output) | **P9_12** (GPIO1_28, input) |

Both are 3.3 V pins, and nothing in our image uses them. Check the position
twice: 5 V on a GPIO pin damages the board.

Then start the board and check that both pins are in GPIO mode:

```sh
grep -E '44e10844|44e10878' /sys/kernel/debug/pinctrl/44e10800*/pins
```

The value after the address must end in **7** (`27`, `37`): the last three
bits are the pin's function, and 7 is GPIO. The first line is P9_23, the
second P9_12.

### 13.2 Build it on Ubuntu

A module must be built from the board's exact kernel source. If you did the
AVSBus guide, you have it in `~/bbb-avsbus/linux-yocto`. If not, do steps
[5b and 5c](../hook-up-the-am13e230-avsbus-rail.md#5b-get-the-kernels-exact-source)
there first (without the wiring, and you can leave out the `SPI_SPIDEV`
line). Then, in this repository:

```sh
cd beaglebone/interrupts-on-linux/irqdemo
make KDIR=~/bbb-avsbus/linux-yocto
scp irqdemo.ko root@evb-beaglebone.local:
```

Warnings that say `undefined!` or that `Module.symvers is missing` are
expected. The AVSBus guide explains why in
[step 5d](../hook-up-the-am13e230-avsbus-rail.md#5d-build-the-module).

### 13.3 Run it on the board

```sh
insmod irqdemo.ko
sleep 25
dmesg | grep irqdemo
grep irqdemo /proc/interrupts
```

`sleep 25`: the module makes 1000 interrupts, with a pause of 10 to 20 ms
between them.

This is what it printed in QEMU. **The times say nothing about the board**,
because QEMU translates each instruction, and shares a PC with other programs:

```
irqdemo: 100 interrupts, block_us=0
irqdemo: hard handler      min    77.7  avg   162.1  max   331.6 us
irqdemo: threaded handler  min   232.7  avg   368.3  max   690.0 us
irqdemo: work item         min   297.3  avg  1031.1  max 56591.6 us
```

The order is what to look at: each stage starts later than the one before,
and the work item has by far the worst maximum.

### 13.4 Try these

| Experiment | Command | What to look for |
| --- | --- | --- |
| Keep interrupts off for 2 ms | `insmod irqdemo.ko count=100 block_us=2000` | All three stages start at least 2 ms late. In QEMU the hard handler's minimum was 2072.3 µs. It's what a long `spin_lock_irqsave()` section does to **every** interrupt on the board. |
| Load the CPU | `yes > /dev/null &` before `insmod`, and `kill %1` afterwards | Which of the maximum times grow? |
| See the threads | `ps \| grep irqdemo` | `irq/<number>-irqdemo` is the threaded handler |
| Use other pins | `insmod irqdemo.ko chip=4804c000.gpio out=17 in=28` | `chip` is the GPIO controller's name, as in `/proc/interrupts` |

Run `rmmod irqdemo` before each new `insmod`.

### 13.5 Remove it

```sh
rmmod irqdemo
```

`demo_exit()` calls `free_irq()`, which waits until a running handler has
finished. Only then may the module's code leave memory. Nothing is installed
permanently: after a reboot the module is gone.

## 14. When it goes wrong

| What you see | Likely cause |
| --- | --- |
| The count in `/proc/interrupts` doesn't move | The device's own interrupt enable bit isn't set, no program has the device open, or (GPIO) the pin isn't in GPIO mode |
| The count rises extremely fast and the board is slow | The handler doesn't remove the cause in the device, so the level interrupt fires again at once |
| `irq NN: nobody cared`, then `Disabling IRQ #NN` | Handlers returned `IRQ_NONE` for nearly 100,000 interrupts. The kernel turned the line off. |
| `BUG: scheduling while atomic` | Something in a hard handler, a tasklet or a spinlock section tried to sleep |
| `request_irq` returns `-EBUSY` | Another handler has the line, and not both of them set `IRQF_SHARED` |
| `Threaded irq requested with handler=NULL and !ONESHOT` | Add `IRQF_ONESHOT` |
| `insmod: … No such device` (irqdemo) | No GPIO controller has the name given in `chip=` |
| `insmod: … Device or resource busy` (irqdemo) | Another program or driver uses the pin, for example `gpiomon` |
| `irqdemo: no interrupt arrived` | The wire is missing or on the wrong pins, or a pin isn't in GPIO mode |
| `insmod: … File exists` | The module is already loaded. `rmmod irqdemo` first. |
| `insmod: … Invalid module format` | The module was built for another kernel. Compare `uname -r` with `modinfo irqdemo.ko`. |

## 15. What was tested

| What | How | Result |
| --- | --- | --- |
| Kernel code and line numbers | Read in the image's exact source. Each link's line was looked up by a script. | – |
| `irqdemo.ko` | Built for the image's kernel, loaded in QEMU: normal run, `block_us`, missing wire, wrong controller, wrong pin, removal | Worked; no kernel warnings |
| `gpiomon`, `gpioset` | In QEMU | Worked |
| Trace commands | In QEMU, with QEMU's UART function. On the board's function names, only that the kernel accepts them as a filter. | Worked |
| Anything on the BeagleBone | – | **Not done yet** |

In QEMU, a test-only module, [`qemu-test/gpio-wire.c`](qemu-test/gpio-wire.c),
plays the part of the GPIO controller and the jumper wire. The log is
[`qemu-test/logs/image-kernel-6.18.35.txt`](qemu-test/logs/image-kernel-6.18.35.txt). To run
it yourself you need the image's kernel (`zImage`) and its root file system as
a file:

```sh
python3 qemu-test/run-qemu-test.py zImage rootfs.ext4 irqdemo/irqdemo.ko qemu-test/gpio-wire.ko
```

**Related:** [how to create fuart](../how-to-create-fuart/README.md) builds a complete
driver around such a handler, and its
[section 10.3](../how-to-create-fuart/README.md#103-interrupts-interrupts--platform_get_irq--your-handler)
shows where the interrupt goes in a driver for real hardware.
