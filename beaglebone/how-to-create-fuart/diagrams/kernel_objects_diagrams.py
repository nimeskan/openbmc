# Draws images/kernel-objects.svg and images/sysfs-layout.svg.
# Run from the how-to-create-fuart folder: python3 diagrams/kernel_objects_diagrams.py images
import sys, html
OUT = sys.argv[1]

C = {  # fill, stroke
 'code':   ('#e6f6ea', '#2e9a4b'),
 'kobj':   ('#f3e8fd', '#8a4ad1'),
 'index':  ('#eef2f7', '#5b6b80'),
 'file':   ('#fff4e0', '#d48a00'),
 'user':   ('#e8f1fd', '#3a73c9'),
}
def esc(s): return html.escape(s, quote=True)

class Svg:
    def __init__(s, w, h, title):
        s.w, s.h, s.title, s.parts = w, h, title, []
    def add(s, x): s.parts.append(x)
    def text(s, x, y, t, size=14, weight='normal', fill='#222', anchor='start', mono=False, halo=False, italic=False):
        fam = ' font-family="Menlo, Consolas, monospace"' if mono else ''
        h = ' stroke="#ffffff" stroke-width="4" paint-order="stroke"' if halo else ''
        it = ' font-style="italic"' if italic else ''
        s.add(f'<text x="{x}" y="{y}" font-size="{size}" font-weight="{weight}" fill="{fill}" text-anchor="{anchor}"{fam}{h}{it} xml:space="preserve">{esc(t)}</text>')
    def box(s, x, y, w, h, kind, lines, rx=8):
        f, st = C[kind]
        s.add(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{f}" stroke="{st}" stroke-width="2"/>')
        cy = y + 24
        for i, (t, opt) in enumerate(lines):
            s.text(x + w/2, cy, t, anchor='middle', **opt)
            cy += opt.get('size', 14) + 7
    def arrow(s, pts, label=None, lx=None, ly=None, dash=False, color='#555', anchor='middle'):
        d = 'M' + ' L'.join(f'{a},{b}' for a, b in pts)
        da = ' stroke-dasharray="6 5"' if dash else ''
        s.add(f'<path d="{d}" fill="none" stroke="{color}" stroke-width="2"{da} marker-end="url(#arr)"/>')
        if label:
            s.text(lx, ly, label, size=12.5, fill='#333', anchor=anchor, halo=True)
    def legend(s, x, y, items):
        for kind, t in items:
            f, st = C[kind]
            s.add(f'<rect x="{x}" y="{y}" width="18" height="14" rx="3" fill="{f}" stroke="{st}" stroke-width="2"/>')
            s.text(x + 26, y + 12, t, size=13, fill='#333')
            x += 36 + len(t) * 7.0
    def save(s, path):
        head = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {s.w} {s.h}" font-family="Helvetica, Arial, sans-serif" font-size="14">\n'
                f'  <title>{esc(s.title)}</title>\n'
                '  <defs><marker id="arr" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" markerHeight="8" orient="auto"><path d="M0,0 L10,5 L0,10 z" fill="#555"/></marker></defs>\n'
                f'  <rect width="{s.w}" height="{s.h}" fill="#ffffff"/>\n')
        open(path, 'w').write(head + '\n'.join('  ' + p for p in s.parts) + '\n</svg>\n')

B = {'weight': 'bold'}
N = {}
SM = {'size': 12.5, 'fill': '#444'}
MONO = {'size': 12.5, 'fill': '#444', 'mono': True}

# ---------------------------------------------------------------- diagram 1
s = Svg(1400, 1010, 'Kernel objects: device, driver, bus, class, character device')
s.text(40, 44, 'Kernel objects: how they fit together', size=26, weight='bold')
s.text(40, 70, 'Top: the generic types and the bus-specific types built around them. Bottom: the real objects for one instance, fuart3 (insmod fuart.ko).', fill='#555')
s.legend(40, 88, [('code', 'driver code (fuart.c)'), ('kobj', 'kernel objects (one per device)'),
                  ('index', 'kernel indexes (bus, class)'), ('file', 'file interface (/dev)'), ('user', 'user program')])

# --- part A
s.text(40, 145, '1. Generic types, and the bus-specific types that contain them', size=17, weight='bold')
s.add('<rect x="40" y="158" width="1320" height="250" rx="10" fill="none" stroke="#ccc" stroke-dasharray="4 4"/>')
# devices
s.box(250, 180, 220, 62, 'kobj', [('struct device', B), ('what every device has', SM)])
xs = [60, 230, 400, 570]
names = [('platform_device', 'SoC blocks, from DT'), ('i2c_client', 'chip on an I2C bus'),
         ('spi_device', 'chip on an SPI bus'), ('usb_device', 'found on USB')]
for x, (n, d) in zip(xs, names):
    s.box(x, 316, 160, 62, 'kobj', [(n, B), (d, SM)])
    s.arrow([(x + 80, 316), (x + 80, 285), (360, 285), (360, 245)])
s.text(372, 278, 'each one contains a struct device', size=12.5, fill='#333', halo=True)
# drivers
s.box(940, 180, 240, 62, 'code', [('struct device_driver', B), ('what every driver has', SM)])
dx = [800, 975, 1150]
dn = [('platform_driver', 'probe(platform_device)'), ('i2c_driver', 'probe(i2c_client)'), ('spi_driver', 'probe(spi_device)')]
for x, (n, d) in zip(dx, dn):
    s.box(x, 316, 170, 62, 'code', [(n, B), (d, SM)])
    s.arrow([(x + 85, 316), (x + 85, 285), (1060, 285), (1060, 245)])
s.text(1072, 278, 'each one contains a struct device_driver', size=12.5, fill='#333', halo=True)
s.text(700, 396, 'A bus (platform, i2c, spi, usb) only pairs its own device type with its own driver type.', size=13, fill='#555', anchor='middle', italic=True)

# --- part B
s.text(40, 450, '2. The objects for one instance: fuart3', size=17, weight='bold')
s.add('<rect x="40" y="463" width="820" height="420" rx="10" fill="none" stroke="#ccc" stroke-dasharray="4 4"/>')
s.add('<rect x="880" y="463" width="480" height="420" rx="10" fill="none" stroke="#ccc" stroke-dasharray="4 4"/>')
s.text(56, 486, 'Driver model: what exists and who handles it  (/sys)', size=13, weight='bold', fill='#555')
s.text(896, 486, 'File interface: how a program reaches it  (/dev)', size=13, weight='bold', fill='#555')

s.box(320, 500, 220, 62, 'index', [('bus "platform"', B), ('/sys/bus/platform', MONO)])
s.box(70, 640, 270, 80, 'code', [('platform_driver "fuart"', B), ('fuart_probe(), fuart_remove(),', SM), ('fuart_fops', SM)])
s.box(520, 640, 300, 80, 'kobj', [('platform_device "fuart.3"', B), ('contains a struct device', SM), ('resources: none (real HW: reg, irq)', SM)])
s.arrow([(205, 640), (205, 531), (318, 531)], 'platform_driver_register()', 210, 600, anchor='start')
s.arrow([(670, 640), (670, 531), (542, 531)], 'platform_device_register_simple()', 664, 600, anchor='end')
s.arrow([(342, 680), (518, 680)], None, dash=True)
s.text(430, 668, 'names match:', size=12.5, anchor='middle', halo=True)
s.text(430, 700, 'probe(fuart.3)', size=12.5, anchor='middle', halo=True, mono=True)

s.box(70, 790, 270, 70, 'index', [('class "fuart"', B), ('/sys/class/fuart', MONO)])
s.box(520, 780, 300, 90, 'kobj', [('class device "fuart3"', B), ('a struct device made by', SM), ('device_create() in probe', SM), ('dev_t = 254:3', MONO)])
s.arrow([(670, 780), (670, 722)], 'parent', 680, 754, anchor='start')
s.arrow([(518, 825), (342, 825)], 'member of', 430, 815)

# file side
s.box(910, 640, 170, 62, 'file', [('dev_t 254:3', B), ('major:minor number', SM)])
s.box(1150, 630, 190, 82, 'file', [('struct cdev', B), ('cdev_add() in probe', SM), ('→ fuart_fops', SM)])
s.box(910, 790, 170, 70, 'file', [('/dev/fuart3', {'weight': 'bold', 'mono': True}), ('c 254,3', MONO)])
s.box(1150, 790, 190, 70, 'user', [('program', B), ('open("/dev/fuart3")', MONO)])
s.arrow([(1082, 671), (1148, 671)], None)
s.arrow([(822, 800), (870, 800), (870, 671), (908, 671)], 'holds', 874, 740, anchor='start')
s.arrow([(822, 845), (908, 845)], 'devtmpfs', 865, 838)
s.arrow([(1148, 825), (1082, 825)], 'open', 1115, 816)
s.arrow([(995, 790), (995, 704)], 'number', 1003, 752, anchor='start')
s.text(1245, 745, 'kernel looks up 254:3', size=12.5, anchor='middle', halo=True)
s.text(1245, 762, '→ cdev → fuart_fops.open()', size=12.5, anchor='middle', halo=True)

# bottom note
s.add('<rect x="40" y="905" width="1320" height="80" rx="10" fill="#fafafa" stroke="#ccc"/>')
s.text(60, 932, 'Once, at insmod:', weight='bold')
s.text(200, 932, 'the platform_driver, the class, and the major number (254). The platform bus itself is part of the kernel.')
s.text(60, 962, 'Per instance:', weight='bold')
s.text(200, 962, 'a platform_device, a class device, a minor number, a cdev and a /dev file. fuart.0 to fuart.3 → four of each.')
s.save(OUT + '/kernel-objects.svg')

# ---------------------------------------------------------------- diagram 2
s = Svg(1300, 900, 'What /sys/devices, /sys/bus and /sys/class contain')
s.text(40, 44, '/sys: one real tree, two indexes', size=26, weight='bold')
s.text(40, 70, 'For fuart3. Only /sys/devices holds the real directories. /sys/bus and /sys/class are lists of shortcuts (symlinks) into it.', fill='#555')
s.legend(40, 88, [('kobj', 'real directory'), ('index', 'symlink (shortcut)'), ('file', 'file you can read')])

rows = [  # (indent, text, kind, comment, id, target)
 (0, '/sys/', None, '', None, None),
 (1, 'devices/platform/', None, 'every device, by where it is connected', None, None),
 (2, 'fuart.3/', 'kobj', 'the platform device', 'pdev', None),
 (3, 'driver', 'index', '→ /sys/bus/platform/drivers/fuart', 'l_drv', 'drv'),
 (3, 'subsystem', 'index', '→ /sys/bus/platform  (its bus)', None, None),
 (3, 'fuart/fuart3/', 'kobj', 'the class device (child of fuart.3)', 'cdev', None),
 (4, 'dev', 'file', 'contains "254:3"', 'devfile', None),
 (4, 'device', 'index', '→ ../../../fuart.3  (its parent)', 'l_par', 'pdev'),
 (4, 'subsystem', 'index', '→ /sys/class/fuart  (its class)', None, None),
 (1, 'bus/platform/', None, 'index by bus type', None, None),
 (2, 'devices/', None, 'every device on this bus', None, None),
 (3, 'fuart.3', 'index', '→ /sys/devices/platform/fuart.3', 'l_bd', 'pdev'),
 (2, 'drivers/', None, 'every driver on this bus', None, None),
 (3, 'fuart/', 'kobj', 'the driver: bind, unbind, module', 'drv', None),
 (4, 'fuart.3', 'index', '→ /sys/devices/platform/fuart.3  (bound to it)', 'l_dd', 'pdev'),
 (1, 'class/', None, 'index by what the device does', None, None),
 (2, 'fuart/', None, 'every fuart, however connected', None, None),
 (3, 'fuart3', 'index', '→ /sys/devices/platform/fuart.3/fuart/fuart3', 'l_cl', 'cdev'),
]
y0, dy, x0, ind = 150, 34, 60, 34
pos = {}
for i, (lv, t, kind, com, rid, tgt) in enumerate(rows):
    y = y0 + i * dy
    x = x0 + lv * ind
    # tree lines
    if lv > 0:
        s.add(f'<path d="M{x - ind + 10},{y - 4} L{x - 6},{y - 4}" stroke="#bbb" stroke-width="1.5" fill="none"/>')
    w = len(t) * 8.6 + 16
    if kind:
        f, st = C[kind]
        s.add(f'<rect x="{x - 6}" y="{y - 20}" width="{w}" height="26" rx="5" fill="{f}" stroke="{st}" stroke-width="1.5"/>')
    s.text(x + 2, y - 2, t, size=14.5, mono=True, weight='bold' if kind in ('kobj',) or kind is None else 'normal')
    s.text(470, y - 2, com, size=13, fill='#555', mono=com.startswith('→'))
    if rid: pos[rid] = (x - 6, y - 7, x - 6 + w)
# vertical tree trunks
def trunk(i_from, i_to, lv):
    x = x0 + lv * ind + 10
    s.add(f'<path d="M{x},{y0 + i_from * dy + 8} L{x},{y0 + i_to * dy - 4}" stroke="#bbb" stroke-width="1.5" fill="none"/>')
trunk(0, 15, 0); trunk(1, 2, 1); trunk(2, 5, 2); trunk(5, 8, 3)
trunk(9, 12, 1); trunk(10, 11, 2); trunk(12, 14, 2); trunk(13, 14, 3); trunk(15, 16, 1); trunk(16, 17, 2)

# symlink arrows: from the end of each shortcut's text to the end of its target's text
def tw(t):
    return len(t) * (7.8 if t.startswith('→') else 6.6)
ends = {}
for i, (lv, t, kind, com, rid, tgt) in enumerate(rows):
    if rid: ends[rid] = (470 + tw(com), y0 + i * dy - 7)
lanes = {'l_par': 900, 'l_bd': 935, 'l_dd': 970, 'l_cl': 1005, 'l_drv': 1040}
colors = {'l_drv': '#5b6b80', 'l_par': '#8a4ad1', 'l_bd': '#3a73c9', 'l_dd': '#2e9a4b', 'l_cl': '#d48a00'}
for rid, lx in lanes.items():
    tgt = [r[5] for r in rows if r[4] == rid][0]
    sx, sy = ends[rid]
    tx, ty = ends[tgt]
    ty += {'l_par': -6, 'l_bd': -2, 'l_dd': 2, 'l_cl': 0, 'l_drv': 0}[rid]
    col = colors[rid]
    s.add(f'<path d="M{sx + 10:.0f},{sy} L{lx},{sy} L{lx},{ty} L{tx + 14:.0f},{ty}" fill="none" stroke="{col}" stroke-width="2" marker-end="url(#arr)"/>')
    s.add(f'<circle cx="{sx + 10:.0f}" cy="{sy}" r="3.5" fill="{col}"/>')

# /dev and /proc
yb = y0 + len(rows) * dy + 20
s.add(f'<rect x="40" y="{yb}" width="1220" height="112" rx="10" fill="#fafafa" stroke="#ccc"/>')
s.text(60, yb + 30, 'Outside /sys:', weight='bold')
s.box(200, yb + 12, 200, 30, 'file', [])
s.text(212, yb + 32, '/dev/fuart3   c 254,3', size=14, mono=True)
s.text(415, yb + 32, 'devtmpfs makes it from the class device\'s "dev" file (254:3); open() on it reaches fuart_fops.', size=13, fill='#444')
s.box(200, yb + 54, 200, 30, 'file', [])
s.text(212, yb + 74, '/proc/devices', size=14, mono=True)
s.text(415, yb + 74, 'has the line "254 fuart": major number 254 belongs to our driver (from alloc_chrdev_region).', size=13, fill='#444')
s.text(60, yb + 100, 'On the board, the same layout for a real device: /sys/devices/platform/ocp/…/4819c000.i2c/i2c-2/i2c-dev/i2c-2 and /dev/i2c-2.', size=12.5, fill='#666', italic=True)
s.h = yb + 135
s.save(OUT + '/sysfs-layout.svg')
