# Draws the five diagrams in images/.
# Run from the interrupts-on-linux folder: python3 diagrams/irq_diagrams.py images
import sys, html
OUT = sys.argv[1]

C = {  # fill, stroke
 'hw':     ('#fdeaea', '#c94a4a'),
 'asm':    ('#fff4e0', '#d48a00'),
 'core':   ('#eef2f7', '#5b6b80'),
 'driver': ('#e6f6ea', '#2e9a4b'),
 'thread': ('#e8f1fd', '#3a73c9'),
 'data':   ('#f3e8fd', '#8a4ad1'),
}
esc = lambda s: html.escape(s, quote=True)

class Svg:
    def __init__(s, w, h, title):
        s.w, s.h, s.title, s.parts = w, h, title, []
    def add(s, x): s.parts.append(x)
    def text(s, x, y, t, size=14, weight='normal', fill='#222', anchor='start', mono=False):
        fam = ' font-family="Menlo, Consolas, monospace"' if mono else ''
        s.add(f'<text x="{x}" y="{y}" font-size="{size}" font-weight="{weight}" fill="{fill}" text-anchor="{anchor}"{fam} xml:space="preserve">{esc(t)}</text>')
    def box(s, x, y, w, h, kind, title, lines=(), mono=False, left=False):
        f, st = C[kind]
        s.add(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="8" fill="{f}" stroke="{st}" stroke-width="2"/>')
        n = len(lines)
        cy = y + (h - (18 + n * 18)) / 2 + 14
        ax, an = (x + 14, 'start') if left else (x + w / 2, 'middle')
        s.text(ax, cy, title, 14.5, 'bold', anchor=an, mono=mono)
        for t in lines:
            cy += 18
            s.text(ax, cy, t, 12.5, fill='#444', anchor=an)
    def arrow(s, *pts, dash=False):
        d = 'M' + ' L'.join(f'{a},{b}' for a, b in pts)
        s.add(f'<path d="{d}" fill="none" stroke="#555" stroke-width="2"{" stroke-dasharray=%s6 5%s" % (chr(34), chr(34)) if dash else ""} marker-end="url(#arr)"/>')
    def head(s, title, sub):
        s.text(30, 40, title, 23, 'bold'); s.text(30, 64, sub, 13.5, fill='#555')
    def legend(s, y, items):
        x = 30
        for k, t in items:
            f, st = C[k]
            s.add(f'<rect x="{x}" y="{y}" width="18" height="14" rx="3" fill="{f}" stroke="{st}" stroke-width="2"/>')
            s.text(x + 25, y + 12, t, 13, fill='#333'); x += 48 + len(t) * 7
    def save(s, name):
        open(f'{OUT}/{name}', 'w').write(
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {s.w} {s.h}" font-family="Helvetica, Arial, sans-serif">\n<title>{esc(s.title)}</title>\n'
            '<defs><marker id="arr" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" markerHeight="8" orient="auto"><path d="M0,0 L10,5 L0,10 z" fill="#555"/></marker></defs>\n'
            f'<rect width="{s.w}" height="{s.h}" fill="#fff"/>\n' + '\n'.join(s.parts) + '\n</svg>\n')

# ------------------------------------------------ 1. Cortex-M and Cortex-A8
s = Svg(1100, 640, 'Interrupt dispatch on a Cortex-M and on the BeagleBone')
s.head('Who finds the handler?', 'Left: the hardware does. Right: the hardware gets as far as one address, and software does the rest.')
s.legend(80, [('hw', 'hardware'), ('asm', 'kernel assembly'), ('core', 'kernel C code'), ('driver', 'the handler')])
s.text(255, 132, 'Cortex-M (your MCUs)', 17, 'bold', anchor='middle')
s.text(800, 132, 'Cortex-A8 on the BeagleBone (Linux)', 17, 'bold', anchor='middle')
s.add('<line x1="510" y1="112" x2="510" y2="615" stroke="#ccc" stroke-width="2" stroke-dasharray="5 5"/>')
for i, t in enumerate(('UART0', 'UART1', 'TIMER', 'GPIO')):
    s.box(40 + i * 110, 150, 98, 38, 'hw', t); s.arrow((89 + i * 110, 188), (89 + i * 110, 222))
    s.box(560 + i * 125, 150, 110, 38, 'hw', t); s.arrow((615 + i * 125, 188), (615 + i * 125, 222))
s.box(40, 224, 428, 62, 'hw', 'NVIC', ['picks the highest priority, saves 8 registers,', 'reads that interrupt\'s own slot in the vector table'])
for i, t in enumerate(('UART0_IRQ', 'UART1_IRQ', 'TIMER_IRQ', 'GPIO_IRQ')):
    s.arrow((89 + i * 110, 286), (89 + i * 110, 360)); s.box(37 + i * 110, 362, 104, 44, 'driver', t)
s.text(255, 436, 'One wire and one table slot per interrupt.', 13, fill='#444', anchor='middle')
s.text(255, 458, 'An interrupt with a higher priority can interrupt a running handler.', 13, fill='#444', anchor='middle')
s.box(560, 224, 485, 62, 'hw', 'INTC (interrupt controller, 128 inputs)', ['picks one and puts its number in the register INTC_SIR,', 'then raises the CPU\'s one IRQ input'])
s.arrow((802, 286), (802, 318)); s.text(815, 306, 'one wire: IRQ', 12.5, fill='#444')
s.box(560, 320, 485, 44, 'asm', 'one entry point for all: vector_irq', ['software saves the registers'])
s.arrow((802, 364), (802, 392))
s.box(560, 394, 485, 44, 'core', 'omap_intc_handle_irq()', ['reads INTC_SIR: "72"'])
s.arrow((802, 438), (802, 466))
s.box(560, 468, 485, 44, 'core', 'the kernel\'s table of interrupts', ['entry for 72 -> the function that the driver registered'])
s.arrow((802, 512), (802, 540))
s.box(560, 542, 485, 44, 'driver', 'omap8250_irq()', ['the UART driver\'s handler'])
s.text(802, 612, 'No other interrupt can run until this one has finished.', 13, fill='#444', anchor='middle')
s.save('cortex-m-and-a8.svg')

# ------------------------------------------------ 2. the whole path
rows = [
 ('hw', 'UART0 FIFO reaches 48 bytes', 'or bytes have waited about 4 character times', '', '0x44e09000'),
 ('hw', 'INTC input 72', 'not masked: number goes to INTC_SIR, CPU IRQ line goes active', '', '0x48200000'),
 ('hw', 'Cortex-A8 takes the exception', 'IRQ mode, interrupts off, jump to 0xffff0018', '', ''),
 ('asm', 'vector slot -> vector_irq', 'saves 3 words, switches to SVC mode', 'arch/arm/kernel/entry-armv.S', ''),
 ('asm', '__irq_svc or __irq_usr', 'saves all registers, switches to the interrupt stack', 'arch/arm/kernel/entry-armv.S', ''),
 ('core', 'generic_handle_arch_irq()', '"we are in an interrupt now", then calls the controller\'s function', 'kernel/irq/handle.c', ''),
 ('core', 'omap_intc_handle_irq()', 'reads INTC_SIR: 72', 'drivers/irqchip/irq-omap-intc.c', ''),
 ('core', 'generic_handle_domain_irq()', 'hardware number 72 -> its struct irq_desc', 'kernel/irq/irqdesc.c', ''),
 ('core', 'handle_level_irq()', 'masks input 72 and acknowledges the INTC', 'kernel/irq/chip.c', ''),
 ('core', '__handle_irq_event_percpu()', 'calls every handler registered on this interrupt', 'kernel/irq/handle.c', ''),
 ('driver', 'omap8250_irq()', 'the handler: which event was it?', 'drivers/tty/serial/8250/8250_omap.c', ''),
 ('driver', 'serial8250_rx_chars()', 'reads bytes until the FIFO is empty, queues the next stage', 'drivers/tty/serial/8250/8250_port.c', ''),
 ('core', 'back up: unmask 72, run softirqs, return', 'interrupts are on during softirqs and after the return', 'chip.c, softirq.c, entry-armv.S', ''),
 ('thread', 'kworker thread: flush_to_ldisc()', 'moves the bytes into the terminal layer (n_tty)', 'drivers/tty/tty_buffer.c', ''),
 ('thread', 'your program: read() returns', '', 'drivers/tty/n_tty.c', ''),
]
H = 52; G = 18; Y0 = 112
s = Svg(1150, Y0 + len(rows) * (H + G) + 20, 'The path of one UART interrupt, with the file each step lives in')
s.head('One UART interrupt, from the pin to your program', 'Each box is one step. The file it lives in is on the right.')
s.legend(80, [('hw', 'hardware'), ('asm', 'kernel assembly'), ('core', 'kernel, shared by all interrupts'), ('driver', 'UART driver'), ('thread', 'threads (interrupts on)')])
for i, (k, a, b, f, addr) in enumerate(rows):
    y = Y0 + i * (H + G)
    s.box(190, y, 540, H, k, f'{i+1}. {a}', [b] if b else [])
    s.text(755, y + H / 2 + 5, f or addr, 13, mono=True, fill='#333')
    if i < len(rows) - 1:
        s.arrow((460, y + H), (460, y + H + G - 1), dash=(i == 12))
y1 = Y0 + 2 * (H + G); y2 = Y0 + 12 * (H + G) + H
s.add(f'<path d="M172,{y1} H160 V{y2} H172" fill="none" stroke="#c94a4a" stroke-width="2.5"/>')
s.text(148, (y1 + y2) / 2 - 16, 'interrupts off', 14, 'bold', '#c94a4a', 'end')
s.text(148, (y1 + y2) / 2 + 4, 'on this CPU', 13, fill='#c94a4a', anchor='end')
s.save('uart-interrupt-path.svg')

# ------------------------------------------------ 3. how it is connected at boot
s = Svg(1150, 640, 'How the handler gets connected at boot')
s.head('How the UART driver\'s handler gets into the table', 'All of this happens once, before the first interrupt.')
s.legend(80, [('hw', 'device tree (describes the hardware)'), ('core', 'kernel'), ('driver', 'UART driver'), ('data', 'data in memory')])
s.box(30, 120, 330, 78, 'hw', 'intc: interrupt-controller@48200000', ['compatible = "ti,am33xx-intc"', 'reg = <0x48200000 0x1000>'])
s.box(30, 360, 330, 78, 'hw', 'uart0: serial@0', ['compatible = "ti,am3352-uart"', 'interrupts = <72>'])
s.box(410, 120, 330, 78, 'core', '1. intc_of_init()', ['resets the INTC, creates its irq domain,', 'set_handle_irq(omap_intc_handle_irq)'])
s.arrow((360, 159), (408, 159))
s.box(410, 260, 330, 60, 'driver', '2. omap8250_probe() gets the number', ['platform_get_irq(): 72 -> Linux number'])
s.box(410, 380, 330, 78, 'driver', '3. omap8250_probe() registers', ['devm_request_irq(irq, omap8250_irq, 0,', '"44e09000.serial", priv)'])
s.arrow((360, 390), (385, 390), (385, 290), (408, 290)); s.arrow((360, 415), (408, 415))
s.arrow((575, 320), (575, 378))
s.box(410, 518, 330, 78, 'driver', '4. omap_8250_startup()', ['when a program opens /dev/ttyS0:', 'UART_IER = receive + line errors, enable_irq()'])
s.arrow((575, 458), (575, 516))
s.box(800, 120, 320, 78, 'data', 'handle_arch_irq', ['= omap_intc_handle_irq', 'the one function the entry code calls']); s.arrow((740, 159), (798, 159))
s.box(800, 240, 320, 96, 'data', 'irq domain of the INTC', ['hardware number -> Linux number', '72 -> for example 27', '41 -> for example 52'])
s.arrow((740, 290), (798, 290))
s.box(800, 380, 320, 130, 'data', 'struct irq_desc (one per interrupt)', ['handle_irq = handle_level_irq', 'irq_data.chip = mask, unmask, ack', 'action -> handler = omap8250_irq', 'action -> dev_id = priv (this UART)'])
s.arrow((960, 336), (960, 378)); s.arrow((740, 419), (798, 419))
s.box(800, 540, 320, 56, 'data', 'INTC mask bit 72 cleared', ['interrupts can arrive from now on']); s.arrow((740, 568), (798, 568))
s.save('connected-at-boot.svg')

# ------------------------------------------------ 4. contexts
s = Svg(1150, 560, 'The places your code can run after an interrupt')
s.head('Where the work can run', 'From most urgent (left) to least urgent (right). Move work as far right as its deadline allows.')
cols = [
 ('driver', 'Hard handler', ['request_irq()'], ['interrupts off', 'may not sleep', 'nothing can', 'interrupt it'], 'omap8250_irq:', 'empty the FIFO'),
 ('core', 'Softirq / tasklet', ['tasklet_schedule()'], ['interrupts on', 'may not sleep', 'runs right after', 'the hard handler'], 'DMA-complete', 'callback'),
 ('thread', 'Threaded handler', ['request_threaded_irq()'], ['interrupts on', 'may sleep', 'real-time thread,', 'priority 50'], 'I2C/SPI chips with', 'an interrupt pin'),
 ('thread', 'Work item', ['schedule_work()'], ['interrupts on', 'may sleep', 'normal-priority', 'kworker thread'], 'UART: bytes to', 'the terminal layer'),
 ('thread', 'Your program', ['read(), poll()'], ['interrupts on', 'may sleep', 'any priority', 'you give it'], 'a daemon waiting', 'in read()'),
]
for i, (k, t, how, rules, e1, e2) in enumerate(cols):
    x = 30 + i * 222
    s.box(x, 100, 200, 60, k, t, how)
    if i: s.arrow((x - 22, 130), (x - 2, 130))
    s.box(x, 180, 200, 124, 'core', 'Rules', rules)
    s.box(x, 324, 200, 80, k, 'Example', [e1, e2])
s.text(30, 448, 'MCU:', 14, 'bold')
for i, (a, b) in enumerate((('ISR', ''), ('PendSV-style', 'deferred handler'), ('high-priority', 'RTOS task'), ('low-priority', 'RTOS task'), ('the code after', 'the flag check'))):
    s.text(130 + i * 222, 448, a, 13, anchor='middle', fill='#333'); s.text(130 + i * 222, 465, b, 13, anchor='middle', fill='#333')
s.add('<rect x="30" y="495" width="422" height="26" rx="4" fill="#fdeaea" stroke="#c94a4a" stroke-width="1.5"/>'); s.text(241, 513, 'no waiting: no mutex, no msleep, no I2C transfer', 13, anchor='middle')
s.add('<rect x="474" y="495" width="644" height="26" rx="4" fill="#e6f6ea" stroke="#2e9a4b" stroke-width="1.5"/>'); s.text(796, 513, 'waiting is fine', 13, anchor='middle')
s.save('where-work-runs.svg')

# ------------------------------------------------ 5. GPIO second level
s = Svg(1100, 520, 'A GPIO interrupt goes through two controllers')
s.head('A GPIO pin has two interrupt controllers in a row', 'Example: pin P9_12, which is GPIO1_28.')
s.legend(80, [('hw', 'hardware'), ('core', 'first dispatch (INTC)'), ('data', 'second dispatch (GPIO controller)'), ('driver', 'your handler')])
for i, t in enumerate(('GPIO1_0', '...', 'GPIO1_28 = P9_12', '...', 'GPIO1_31')):
    s.box(30, 120 + i * 56, 190, 42, 'hw', t); s.arrow((220, 141 + i * 56), (268, 141 + i * 56))
s.box(270, 120, 180, 266, 'hw', 'GPIO1 controller', ['4804c000.gpio', '', '32 pins in,', 'one interrupt out', '', 'status register says', 'which pin'])
s.arrow((450, 253), (508, 253)); s.text(479, 240, '98', 14, 'bold', anchor='middle')
s.box(510, 120, 130, 266, 'hw', 'INTC', ['128 inputs in,', 'one IRQ out', '', 'INTC_SIR says', 'which input']); s.arrow((640, 160), (698, 160)); s.text(669, 147, 'IRQ', 14, 'bold', anchor='middle')
s.box(700, 128, 370, 64, 'core', 'omap_intc_handle_irq()', ['INTC domain: 98 -> the GPIO driver\'s handler']); s.arrow((885, 192), (885, 224))
s.box(700, 226, 370, 82, 'data', 'omap_gpio_irq_handler()', ['reads GPIO1\'s status register: bit 28', 'GPIO1\'s own domain: 28 -> your handler']); s.arrow((885, 308), (885, 340))
s.box(700, 342, 370, 62, 'driver', 'your handler', ['gets its own Linux interrupt number,', 'as if the pin had its own wire'])
s.text(30, 452, 'In /proc/interrupts both levels show up: a line for INTC input 98, and a line for pin 28 of 4804c000.gpio.', 13.5, fill='#333')
s.text(30, 474, 'Both handlers run with interrupts off, one inside the other.', 13.5, fill='#333')
s.save('gpio-second-level.svg')
