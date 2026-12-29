#!/usr/bin/env python3
"""Boots the image's own kernel in QEMU, runs irqdemo and the trace commands, prints the session.

Usage: run-qemu-test.py zImage rootfs.ext4 irqdemo.ko gpio-wire.ko
Needs: qemu-system-arm, debugfs (package e2fsprogs). Takes under a minute.
The root file system is copied first, so the original is never changed.
"""
import os, re, select, shutil, subprocess, sys, tempfile, time

kernel, rootfs, *modules = sys.argv[1:]
TRACED = ("pl011_int pl011_fifo_to_tty tty_flip_buffer_push flush_to_ldisc n_tty_receive_buf2 "
          "generic_handle_domain_irq handle_fasteoi_irq __handle_irq_event_percpu")
STEPS = [  # (command, text to type while it runs)
    ("dmesg -n 1; insmod /gpio-wire.ko; insmod /irqdemo.ko chip=gpio-wire count=100; sleep 3; "
     "grep -E 'CPU0|irqdemo' /proc/interrupts; ps | grep 'irqdem[o]'; dmesg | grep irqdemo: ; rmmod irqdemo", ""),
    ("dmesg -c > /dev/null; insmod /irqdemo.ko chip=gpio-wire count=50 block_us=2000; sleep 2; dmesg | grep irqdemo: ; rmmod irqdemo", ""),
    ("dmesg -c > /dev/null; insmod /irqdemo.ko chip=gpio-wire in=27; sleep 2; dmesg | grep irqdemo: ; rmmod irqdemo; "
     "insmod /irqdemo.ko chip=nosuch; insmod /irqdemo.ko chip=gpio-wire in=99", ""),
    ("gpiomon --num-events=2 --rising-edge gpiochip0 28 & sleep 1; for i in 1 2; do gpioset gpiochip0 17=1; gpioset gpiochip0 17=0; done; sleep 1", ""),
    ("cd /sys/kernel/tracing; echo 0 > tracing_on; echo " + TRACED + " > set_ftrace_filter; echo function > current_tracer; echo > trace; "
     "{ echo 1 > tracing_on; read x; echo 0 > tracing_on; }; grep -v '^#' trace | grep -B3 -A6 pl011_int", "A"),
    ("echo pl011_int > set_ftrace_filter; echo 1 > options/func_stack_trace; echo > trace; "
     "{ echo 1 > tracing_on; read x; echo 0 > tracing_on; }; grep -v '^#' trace", "B"),
    ("echo 0 > options/func_stack_trace; echo nop > current_tracer; echo > set_ftrace_filter; dmesg | grep -icE 'warning|oops|bug:'", ""),
]

tmp = tempfile.mkdtemp()
image = os.path.join(tmp, "root.ext4")
subprocess.run(["cp", "--sparse=always", rootfs, image], check=True)
for m in modules:
    subprocess.run(["debugfs", "-w", "-R", f"write {m} /{os.path.basename(m)}", image], check=True, capture_output=True)
vm = subprocess.Popen(["qemu-system-arm", "-M", "virt", "-m", "512", "-kernel", kernel, "-nographic", "-no-reboot",
                       "-drive", f"file={image},format=raw,if=none,id=d", "-device", "virtio-blk-device,drive=d",
                       "-append", "console=ttyAMA0 root=/dev/vda rw quiet init=/bin/sh"],
                      stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
log, deadline = "", time.time() + 58


def wait(pattern, start):
    global log
    while time.time() < deadline:
        if re.search(pattern, log[start:]):
            return True
        if select.select([vm.stdout], [], [], 0.3)[0]:
            log += os.read(vm.stdout.fileno(), 65536).decode(errors="replace").replace("\r", "")
    return False


def run(number, command, typed):
    start = len(log)
    vm.stdin.write(f"{command.rstrip()}; echo DO''NE{number}\n".encode()); vm.stdin.flush()
    if typed:
        time.sleep(1.5)
        vm.stdin.write((typed + "\n").encode()); vm.stdin.flush()
    ok = wait(f"DONE{number}\n", start)
    return ok, log[start:].replace(f"DONE{number}\n", "").rstrip()


wait(r"sh-[\d.]+# ", 0)
run(0, "stty -echo; export PS1=; mount -t proc p /proc; mount -t sysfs s /sys; mount -t devtmpfs d /dev; "
       "mount -t tracefs t /sys/kernel/tracing; mount -t tmpfs r /run", "")
failed = False
for i, (command, typed) in enumerate(STEPS, 1):
    ok, out = run(i, command, typed)
    print(f"$ {command}\n{out}\n", flush=True)
    if not ok:
        print("TIMED OUT"); failed = True; break
vm.kill(); vm.wait(); shutil.rmtree(tmp)
sys.exit(failed)
