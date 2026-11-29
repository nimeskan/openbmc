"""Draws the two diagrams of the fuart guide.

Usage (from anywhere):
    python3 beaglebone/how-to-create-fuart/diagrams/fuart_diagrams.py

Writes images/fuart-instances.svg and images/fuart-real-hardware.svg next to
this folder. Uses the cheat sheets' drawing helpers (lib.py) and glossary
(glossary.py), so colours and the "Words on this sheet" strip match them.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'cheatsheets', 'src'))
from lib import Svg, C  # noqa: E402

OUT = os.path.join(HERE, '..', 'images')

# colour meanings, as on the cheat sheets
GREEN, RAM, KERNEL, FILES, HW = 'green', 'orange', 'purple', 'grey', 'grey'


def legend(s, y, items):
    x = 40
    for colour, label in items:
        f, st, _ = C[colour]
        s.raw(f'<rect x="{x}" y="{y - 12}" width="18" height="14" rx="3" fill="{f}" stroke="{st}" stroke-width="2"/>')
        s.text(x + 26, y, label, size=13)
        x += 26 + len(label) * 6.6 + 30


def instances():
    s = Svg(1500, 1100, 'fuart: one driver, many instances')
    s.text(40, 44, 'fuart: one driver, many instances', size=26, weight='bold', fill='#222')
    s.text(40, 70, 'How a call on /dev/fuart3 finds fuart3\'s own data, and what exists once vs. once per instance. '
                   'Loaded with: insmod fuart.ko fake_count=4', size=14, fill='#555')
    legend(s, 100, [(GREEN, 'our code (fuart.c, fuartctl.c)'), (RAM, 'per-instance data in RAM (one struct fuart each)'),
                    (KERNEL, 'Linux kernel (not ours)'), (FILES, 'files you can see (/dev, /sys, /proc)')])

    # --- user space ---
    s.text(40, 140, 'USER SPACE', size=12, weight='bold', fill='#777')
    s.box(40, 150, 640, 120, GREEN, 'fuartctl /dev/fuart3 info', [
        'fd = open("/dev/fuart3", O_RDWR);',
        'ioctl(fd, FUART_IOC_GET_CONFIG, &cfg);',
        'close(fd);',
    ], mono_lines=True, title_mono=True)
    s.text(52, 262, 'The path is the only thing that picks the instance.', size=12.5, italic=True, fill='#555')
    s.box(720, 150, 740, 120, FILES, '/dev, made by devtmpfs when probe() calls device_create()', [
        'crw-------  254, 0  /dev/fuart0          crw-------  254, 2  /dev/fuart2',
        'crw-------  254, 1  /dev/fuart1          crw-------  254, 3  /dev/fuart3',
        'A device file holds only a number: major 254 (ours) : minor 3 (the instance).',
    ], mono_lines=True)
    s.arrow(680, 190, 718, 190)

    # --- kernel lookup ---
    s.text(40, 300, 'KERNEL', size=12, weight='bold', fill='#777')
    s.box(40, 310, 1420, 110, KERNEL, 'open() on a character device: the VFS calls chrdev_open()', [
        '1. reads 254:3 from the /dev file     2. looks 254:3 up in the table that cdev_add() filled  ->  finds &fu3->cdev',
        '3. installs fuart_fops on the open file     4. calls fuart_open(), which does container_of(&fu3->cdev)  ->  fu3,'
        '  and saves it in file->private_data',
        'From now on, every read / write / poll / ioctl on this fd goes straight to fuart_*() with fu3.',
    ])
    s.arrow(1090, 270, 1090, 308)

    # --- shared vs per instance ---
    s.box(40, 450, 440, 300, GREEN, 'SHARED: exists once (made by fuart_init)', [
        (('the code: ', False, True), ('fuart_fops, fuart_open/read/write/', False, False)),
        '   poll/ioctl, fuart_hw_tick, fuart_probe/remove',
        (('fuart_base = 254:0', True, False), ('  minors 0-7 reserved', False, False)),
        '   /proc/devices shows "254 fuart"',
        (('fuart_class', True, False), ('  -> /sys/class/fuart/', False, False)),
        (('fuart_driver', True, False), ('  -> /sys/bus/platform/drivers/fuart/', False, False)),
        (('fuart_ida', True, False), ('  which ids 0-7 are taken', False, False)),
        (('fake_pdev[0..3]', True, False), ('  platform devices fuart.0 ... fuart.3', False, False)),
        '',
        'One copy of the code serves every instance:',
        'only the struct fuart pointer it is given differs.',
    ], line_gap=19)
    xs = [510, 750, 990, 1230]
    for i, x in enumerate(xs):
        hot = (i == 3)
        y = s.box(x, 450, 230, 300, RAM, f'struct fuart  (fu{i})', [
            f'id = {i}',
            f'cdev  -> 254:{i}',
            f'dev   -> its sysfs entry',
            'tick  (its own timer)',
            'tx, rx  (its own FIFOs)',
            'cfg    (baud, format, flags)',
            'stats  (tx, rx, overruns)',
            'read_lock, write_lock,',
            'rx_wait, tx_wait',
            'last_tick, credit',
        ], mono_lines=True, line_size=12)
        if hot:
            s.raw(f'<rect x="{x - 4}" y="446" width="238" height="308" rx="12" fill="none" stroke="#d14a4a" stroke-width="4"/>')
    s.text(510, 440, 'One box per device, made by devm_kzalloc() in fuart_probe(); none can see another\'s.',
           size=12.5, italic=True, fill='#555')
    s.arrow(1345, 420, 1345, 444, label='file->private_data = fu3', lx=1180, ly=437)

    # --- how fu3 is reached afterwards ---
    s.box(40, 800, 690, 120, GREEN, 'Every file operation starts with the same line', [
        ('struct fuart *fu = file->private_data;   /* fu3 */', True, False),
        'read() empties fu3->rx,  write() fills fu3->tx,',
        'ioctl() reads or changes fu3->cfg and fu3->stats,  poll() waits on fu3\'s queues.',
    ])
    s.box(770, 800, 690, 120, KERNEL, 'The kernel\'s timer wheel runs each instance\'s timer on its own', [
        'every 1-2 ticks it calls fuart_hw_tick(&fu3->tick);',
        ('timer_container_of(fu, t, tick)', True, False),
        '  ->  fu3: moves characters between fu3\'s FIFOs only.',
    ])
    s.arrow(1345, 800, 1345, 756)
    s.arrow(600, 798, 1262, 758, dash=True)

    # --- creation and removal ---
    s.box(40, 950, 1420, 120, 'yellow', 'Where fu3 comes from, and where it goes', [
        (('insmod:  ', False, True), ('platform_device_register_simple("fuart", 3) -> device fuart.3 -> its name matches the driver -> fuart_probe(fuart.3)', False, False)),
        '              -> devm_kzalloc: fu3 -> ida_alloc_max: 3 (lowest free) -> cdev_add(254:3) -> device_create("fuart%d", 3) = /dev/fuart3 -> drvdata = fu3',
        (('rmmod:  ', False, True), ('platform_device_unregister(fuart.3) -> fuart_remove() -> drvdata: fu3 -> device_destroy, cdev_del, timer_shutdown_sync, ida_free(3)', False, False)),
        (('Watch out:  ', False, True), ('the 3 in fuart3 comes from fuart_ida, not from fuart.3. A device-tree node that probes first takes 0, and fuart.3 becomes /dev/fuart4.', False, False)),
    ], line_gap=20)
    s.save(os.path.join(OUT, 'fuart-instances.svg'))


def real_hardware():
    s = Svg(1500, 850, 'fuart: from simulated to real hardware')
    s.text(40, 44, 'From simulated to real hardware', size=26, weight='bold', fill='#222')
    s.text(40, 70, 'Where the register address, the interrupt and the device tree come in. '
                   'Left: fuart as built in this guide. Right: a real UART, the AM335x UART0 on the BeagleBone.',
           size=14, fill='#555')
    legend(s, 100, [(GREEN, 'our driver code'), (KERNEL, 'Linux kernel'), ('yellow', 'device tree'),
                    (HW, 'hardware'), (RAM, 'RAM')])

    s.text(300, 140, 'fuart (this guide)', size=17, weight='bold', fill='#1c5e2e', anchor='middle')
    s.text(1040, 140, 'a real UART: AM335x UART0 (Linux 6.18, 8250_omap.c)', size=17, weight='bold',
           fill='#4b1d7a', anchor='middle')

    rows = [
        ('What describes it', 'yellow',
         ['fake_count=4 (module parameter), or a device-tree node:',
          ('fuart-demo { compatible = "example,fuart";', True, False),
          ('             current-speed = <9600>; };', True, False)],
         ['am33xx-l4.dtsi: target-module@9000 (ranges -> 0x44e09000)',
          ('uart0: serial@0 { compatible = "ti,am3352-uart";', True, False),
          ('  reg = <0x0 0x1000>;  interrupts = <72>;', True, False),
          ('  clock-frequency = <48000000>; dmas = ...; };', True, False)]),
        ('Its registers', RAM,
         ['None: two 256-byte kfifos in RAM stand in',
          'for the chip\'s transmit and receive FIFOs.'],
         ['reg -> a memory resource -> devm_ioremap()  (8250_omap.c:1429)',
          'gives a kernel virtual address: base',
          ('readl(base + UART_LSR) / writel(c, base + UART_TX)', True, False)]),
        ('What wakes the driver', KERNEL,
         ['A kernel timer, every 1-2 ticks:',
          ('fuart_hw_tick()', True, False),
          'moves bytes TX -> RX at the baud rate.'],
         ['interrupts = <72> -> platform_get_irq()  (serial_port.c:267) -> IRQ no.',
          ('devm_request_irq(dev, irq, omap8250_irq, ...)  (:1578)', True, False),
          'the handler runs when the chip raises its interrupt line'],),
        ('Locking', GREEN,
         ['timer = softirq: spin_lock() in the timer,',
          'spin_lock_bh() in ioctl/discard.'],
         ['handler = hard IRQ: spin_lock() in the handler,',
          'spin_lock_irqsave() everywhere else.']),
        ('Which number it gets', GREEN,
         ['lowest free id from fuart_ida:',
          'fuart0, fuart1, ... in probe order.'],
         ['aliases { serial0 = &uart0; } in am33xx.dtsi ->',
          ('of_alias_get_id(np, "serial")  (serial_port.c:262)', True, False),
          '-> always ttyS0, whatever the probe order'],),
        ('Clocks, pins, power', HW,
         ['None needed.'],
         ['ti,sysc target-module turns the module\'s clock on;',
          'pinctrl sets the pads to UART mode (pad mux, as in the LED guide);',
          'pm_runtime turns it off when unused.']),
    ]
    y = 160
    for name, colour, left, right in rows:
        h = 18 * max(len(left), len(right)) + 18
        s.text(40, y + h / 2 + 5, name, size=14, weight='bold', fill='#333')
        s.box(210, y, 520, h, colour, None, left, line_gap=18, line_size=12.5)
        s.box(770, y, 690, h, colour, None, right, line_gap=18, line_size=12.5)
        y += h + 12

    # interrupt path
    y += 16
    s.text(40, y, 'One received byte on the real UART, start to finish', size=17, weight='bold', fill='#222')
    y += 16
    steps = [(HW, 'UART0 chip', ['a byte arrives on RX;', 'it sets "data ready"', 'and raises its IRQ line']),
             (HW, 'interrupt controller', ['(INTC on the AM335x)', 'line 72 -> tells the', 'CPU to stop']),
             (KERNEL, 'kernel IRQ code', ['saves the CPU state,', 'finds the handler', 'for that IRQ']),
             (GREEN, 'your handler', ['readl status + data,', 'put bytes in a kfifo,', 'clear the interrupt']),
             (GREEN, 'wake_up()', ['wakes the reader', 'sleeping on', 'rx_wait']),
             (GREEN, 'read() returns', ['kfifo_to_user():', 'the byte reaches', 'the program'])]
    w, gap = 212, 26
    for i, (colour, title, lines) in enumerate(steps):
        x = 40 + i * (w + gap)
        s.box(x, y, w, 100, colour, title, lines, line_gap=17, line_size=12.5)
        if i:
            s.arrow(x - gap, y + 50, x - 2, y + 50)
    s.text(40, y + 128, 'fuart replaces the first three boxes with a timer, and the readl() with kfifo_get(). '
                        'Everything from "your handler" onwards stays the same.', size=13, italic=True, fill='#555')
    s.save(os.path.join(OUT, 'fuart-real-hardware.svg'))


if __name__ == '__main__':
    os.makedirs(OUT, exist_ok=True)
    instances()
    real_hardware()
    print('wrote', os.path.normpath(OUT))
