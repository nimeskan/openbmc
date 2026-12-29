// SPDX-License-Identifier: GPL-2.0
/*
 * irqdemo - measure how long an interrupt takes to reach each kind of handler.
 *
 * One GPIO pin (out) is wired to another (in). The module drives "out" high,
 * which raises an interrupt on "in", and notes the time at which each stage runs:
 *
 *   1. the hard handler       the real interrupt handler, interrupts off
 *   2. the threaded handler   a kernel thread, high priority, may sleep
 *   3. the work item          a kernel worker thread, normal priority, may sleep
 *
 * It does this "count" times, prints a table to the kernel log, and stops.
 */
#include <linux/completion.h>      /* completion: "wait here until someone says done" */
#include <linux/delay.h>           /* msleep(), udelay() */
#include <linux/device.h>          /* dev_name() */
#include <linux/gpio/consumer.h>   /* gpiod_set_value(), gpiod_to_irq() */
#include <linux/gpio/driver.h>     /* finding a GPIO controller by name */
#include <linux/gpio/machine.h>    /* GPIO_ACTIVE_HIGH */
#include <linux/interrupt.h>       /* request_threaded_irq(), irqreturn_t */
#include <linux/kthread.h>         /* kthread_run(): our own kernel thread */
#include <linux/ktime.h>           /* ktime_get_ns(): time in nanoseconds */
#include <linux/module.h>          /* everything a module needs */
#include <linux/workqueue.h>       /* work items */

static char *chip = "4804c000.gpio";        /* which GPIO controller: GPIO1 on the AM335x */
module_param(chip, charp, 0444);            /* insmod irqdemo.ko chip=... */
static unsigned int in = 28;                /* input pin number on it: GPIO1_28 = P9_12 */
module_param(in, uint, 0444);               /* insmod irqdemo.ko in=... */
static unsigned int out = 17;               /* output pin number on it: GPIO1_17 = P9_23 */
module_param(out, uint, 0444);              /* insmod irqdemo.ko out=... */
static unsigned int count = 1000;           /* how many interrupts to measure */
module_param(count, uint, 0444);            /* insmod irqdemo.ko count=... */
static unsigned int period_ms = 5;          /* pause between two of them */
module_param(period_ms, uint, 0444);        /* insmod irqdemo.ko period_ms=... */
static unsigned int block_us;               /* keep interrupts off this long after raising the pin */
module_param(block_us, uint, 0444);         /* insmod irqdemo.ko block_us=... */

struct stage {                              /* the results for one kind of handler */
	const char *name;                   /* what to call it in the table */
	u64 t;                              /* when it ran this time, in ns */
	u64 min, max, sum;                  /* its delays so far, in ns */
};

static struct stage hard = { .name = "hard handler" };          /* stage 1 */
static struct stage thread = { .name = "threaded handler" };    /* stage 2 */
static struct stage work = { .name = "work item" };             /* stage 3 */

static struct gpio_device *gdev;            /* the GPIO controller */
static struct gpio_desc *pin_in, *pin_out;  /* our two pins */
static struct task_struct *task;            /* the thread that runs the measurement */
static int irq;                             /* Linux's number for the input pin's interrupt */
static DECLARE_COMPLETION(thread_done);     /* set when stage 2 has run */
static DECLARE_COMPLETION(work_done);       /* set when stage 3 has run */

static void demo_work(struct work_struct *w)               /* stage 3: runs in a worker thread */
{
	work.t = ktime_get_ns();                            /* note the time first */
	complete(&work_done);                               /* wake the measuring thread */
}
static DECLARE_WORK(demo_work_item, demo_work);             /* the work item that runs it */

static irqreturn_t demo_hard(int irq, void *data)          /* stage 1: interrupts are off here */
{
	hard.t = ktime_get_ns();                            /* note the time first */
	schedule_work(&demo_work_item);                     /* ask for stage 3 */
	return IRQ_WAKE_THREAD;                             /* ask for stage 2 */
}

static irqreturn_t demo_thread(int irq, void *data)        /* stage 2: runs in the thread "irq/NN-irqdemo" */
{
	thread.t = ktime_get_ns();                          /* note the time first */
	complete(&thread_done);                             /* wake the measuring thread */
	return IRQ_HANDLED;                                 /* the interrupt has been dealt with */
}

static void add(struct stage *s, u64 start)                /* add this round's delay to the results */
{
	u64 d = s->t - start;                               /* from raising the pin to this handler */

	if (!s->sum || d < s->min)                          /* the first one, or the fastest so far */
		s->min = d;
	if (d > s->max)                                     /* the slowest so far */
		s->max = d;
	s->sum += d;                                        /* for the average */
}

static void show(struct stage *s, unsigned int n)          /* print one line of the table */
{
	u32 min = div_u64(s->min, 100);                     /* in tenths of a microsecond */
	u32 avg = div_u64(div_u64(s->sum, n), 100);
	u32 max = div_u64(s->max, 100);

	pr_info("irqdemo: %-17s min %5u.%u  avg %5u.%u  max %5u.%u us\n", s->name,
		min / 10, min % 10, avg / 10, avg % 10, max / 10, max % 10);
}

static int demo_run(void *unused)                          /* the measuring thread */
{
	unsigned long flags;                                /* the saved interrupt state */
	unsigned int n = 0;                                 /* rounds finished */
	u64 start;                                          /* when we raised the pin */

	while (n < count && !kthread_should_stop()) {       /* until finished, or rmmod */
		gpiod_set_value(pin_out, 0);                /* pin low: nothing happens, we asked for rising edges */
		msleep(period_ms);                          /* let everything settle */
		reinit_completion(&thread_done);            /* forget the previous round */
		reinit_completion(&work_done);

		local_irq_save(flags);                      /* interrupts off, like __disable_irq() */
		start = ktime_get_ns();                     /* start the clock */
		gpiod_set_value(pin_out, 1);                /* pin high: the interrupt is now pending */
		if (block_us)                               /* pretend to be code that keeps interrupts off */
			udelay(block_us);
		local_irq_restore(flags);                   /* interrupts on: the handler can run now */

		if (!wait_for_completion_timeout(&thread_done, HZ) ||
		    !wait_for_completion_timeout(&work_done, HZ)) {     /* nothing within 1 second each */
			pr_err("irqdemo: no interrupt arrived. Is the wire in place?\n");
			break;
		}
		add(&hard, start);                          /* record all three delays */
		add(&thread, start);
		add(&work, start);
		n++;
	}
	if (n) {                                            /* print the table */
		pr_info("irqdemo: %u interrupts, block_us=%u\n", n, block_us);
		show(&hard, n);
		show(&thread, n);
		show(&work, n);
	}
	while (!kthread_should_stop())                      /* stay until rmmod stops us */
		msleep_interruptible(200);
	return 0;
}

static int match_chip(struct gpio_chip *gc, const void *name)      /* is this the controller we want? */
{
	return gc->parent && !strcmp(dev_name(gc->parent), name);
}

static int __init demo_init(void)                          /* insmod */
{
	struct gpio_chip *gc;                               /* the controller's driver */
	int ret;

	if (!count || block_us > 5000)                      /* udelay() is not for long waits */
		return -EINVAL;
	gdev = gpio_device_find(chip, match_chip);          /* find the controller by its device name */
	if (!gdev)
		return -ENODEV;                             /* no such controller */
	gc = gpio_device_get_chip(gdev);

	pin_in = gpiochip_request_own_desc(gc, in, "irqdemo-in", GPIO_ACTIVE_HIGH, GPIOD_IN);
	if (IS_ERR(pin_in)) {                               /* -EBUSY: someone else has this pin */
		ret = PTR_ERR(pin_in);
		goto put_chip;
	}
	pin_out = gpiochip_request_own_desc(gc, out, "irqdemo-out", GPIO_ACTIVE_HIGH, GPIOD_OUT_LOW);
	if (IS_ERR(pin_out)) {
		ret = PTR_ERR(pin_out);
		goto free_in;
	}
	irq = gpiod_to_irq(pin_in);                         /* the pin's interrupt -> Linux's number */
	if (irq < 0) {
		ret = irq;
		goto free_out;
	}
	ret = request_threaded_irq(irq, demo_hard, demo_thread,        /* the hard and the threaded handler */
				   IRQF_TRIGGER_RISING, "irqdemo", NULL); /* on rising edges; name in /proc/interrupts */
	if (ret)
		goto free_out;
	task = kthread_run(demo_run, NULL, "irqdemo");      /* start measuring */
	if (IS_ERR(task)) {
		ret = PTR_ERR(task);
		goto free_irq;
	}
	pr_info("irqdemo: %s pin %u -> pin %u, Linux irq %d\n", chip, out, in, irq);
	return 0;

free_irq:                                                   /* undo everything, in reverse order */
	free_irq(irq, NULL);
	cancel_work_sync(&demo_work_item);
free_out:
	gpiochip_free_own_desc(pin_out);
free_in:
	gpiochip_free_own_desc(pin_in);
put_chip:
	gpio_device_put(gdev);
	return ret;
}
module_init(demo_init);

static void __exit demo_exit(void)                         /* rmmod */
{
	kthread_stop(task);                                 /* stop raising interrupts */
	free_irq(irq, NULL);                                /* remove the handler; waits if it is running */
	cancel_work_sync(&demo_work_item);                  /* make sure stage 3 isn't running either */
	gpiod_direction_input(pin_out);                     /* stop driving the wire */
	gpiochip_free_own_desc(pin_out);                    /* give the pins back */
	gpiochip_free_own_desc(pin_in);
	gpio_device_put(gdev);
}
module_exit(demo_exit);

MODULE_DESCRIPTION("Measure interrupt latency with a wire between two GPIO pins");
MODULE_LICENSE("GPL");
