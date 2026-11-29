// SPDX-License-Identifier: GPL-2.0                     // license tag that the kernel build checks
/*
 * fuart: a fake UART, as a Linux character device with its own ioctls.
 *
 * The "hardware" (two FIFOs and a timer) is simulated in this file; the rest
 * is an ordinary character-device driver. Each instance appears as
 * /dev/fuartN. See README.md in this folder for the full explanation.
 *
 * Builds on Linux 6.4 or newer. Tested on 6.18 (32-bit ARM, as on the
 * BeagleBone) and on Ubuntu 24.04's 6.8 (x86-64).
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt             /* prefix every pr_info/pr_warn message with "fuart: " */

#include <linux/cdev.h>                                 /* struct cdev, cdev_init(), cdev_add(), cdev_del() */
#include <linux/device.h>                               /* device_create(), class_register() */
#include <linux/fs.h>                                   /* struct file_operations, alloc_chrdev_region() */
#include <linux/idr.h>                                  /* DEFINE_IDA, ida_alloc_max(): hands out small numbers */
#include <linux/kfifo.h>                                /* the kernel's ready-made FIFO */
#include <linux/mod_devicetable.h>                      /* struct of_device_id for device-tree matching */
#include <linux/module.h>                               /* module_init(), MODULE_LICENSE(), module_param() */
#include <linux/mutex.h>                                /* mutexes: locks you may sleep while holding */
#include <linux/platform_device.h>                      /* platform drivers and devices */
#include <linux/poll.h>                                 /* poll_wait(), EPOLLIN, EPOLLOUT */
#include <linux/property.h>                             /* device_property_read_u32(): reads device-tree properties */
#include <linux/timer.h>                                /* kernel timers */
#include <linux/uaccess.h>                              /* copy_to_user(), copy_from_user() */
#include <linux/version.h>                              /* LINUX_VERSION_CODE, to support older kernels */
#include <linux/wait.h>                                 /* wait queues: where sleeping readers and writers wait */

#include "fuart.h"                                      /* our shared structs and ioctl numbers */

/* ---- small differences between kernel versions ---- */
#ifndef timer_container_of                              /* kernels before 6.16 don't have this name ... */
#define timer_container_of(var, t, field) from_timer(var, t, field)  /* ... they call it from_timer() */
#endif                                                  /* end of the compatibility block */

#define FUART_MAX   8                                   /* how many minor numbers (devices) we reserve */
#define FUART_FIFO  256                                 /* bytes per FIFO; kfifo needs a power of 2 */

struct fuart {                                          /* everything about ONE fuart device (one per /dev/fuartN) */
	struct cdev cdev;                               /* links our device number to fuart_fops */
	struct device *dev;                             /* our entry under /sys/class/fuart/fuartN */
	int id;                                         /* the N in fuartN; also the minor number */

	/* ---- the simulated hardware ---- */
	spinlock_t hw_lock;                             /* protects cfg, stats and FIFO resets from the timer */
	DECLARE_KFIFO(tx, u8, FUART_FIFO);              /* transmit FIFO: write() fills it, the timer empties it */
	DECLARE_KFIFO(rx, u8, FUART_FIFO);              /* receive FIFO: the timer fills it, read() empties it */
	struct timer_list tick;                         /* timer that plays the role of the chip's interrupt */
	unsigned long last_tick;                        /* jiffies value when the timer last ran */
	u64 credit;                                     /* line time earned but not yet used (units: see fuart_hw_tick) */
	struct fuart_config cfg;                        /* current line settings */
	struct fuart_stats stats;                       /* current counters */

	/* ---- driver side ---- */
	struct mutex read_lock;                         /* allows one reader at a time */
	struct mutex write_lock;                        /* allows one writer at a time */
	wait_queue_head_t rx_wait;                      /* readers sleep here until RX has data */
	wait_queue_head_t tx_wait;                      /* writers sleep here until TX has room */
};

static dev_t fuart_base;                                /* SHARED: first device number we reserved (major:0) */
static const struct class fuart_class = { .name = "fuart" };  /* SHARED: our class, which creates /sys/class/fuart */
static DEFINE_IDA(fuart_ida);                           /* SHARED: hands out the lowest free id: 0, 1, 2 ... */

/* ================= simulated hardware ================= */

static unsigned int fuart_bits_per_char(const struct fuart_config *c)  /* how many bits one character takes on the wire */
{
	return 1 + c->data_bits + (c->parity != FUART_PARITY_NONE) + c->stop_bits;  /* start + data + parity (0 or 1) + stop */
}

/*
 * Runs every one or two kernel ticks (a tick is 1/HZ s). On a real chip this
 * would be the interrupt handler, and kfifo_get/put would be readl/writel of
 * the chip's data and status registers. See "Real hardware" in README.md.
 *
 * Line-time bookkeeping, done in whole numbers so no fraction is lost:
 * in one tick the line carries baud/HZ bits. We add baud for every tick that
 * passed (so credit is "bits x HZ"), and one character costs
 * bits_per_char x HZ of those units.
 */
static void fuart_hw_tick(struct timer_list *t)         /* the kernel calls this when the timer expires */
{
	struct fuart *fu = timer_container_of(fu, t, tick);  /* from the timer pointer back to the struct fuart around it */
	unsigned long now = jiffies;                    /* the kernel's tick counter right now */
	u64 per_char;                                   /* line time one character needs, in credit units */
	u8 c;                                           /* one character */

	spin_lock(&fu->hw_lock);                        /* keep ioctl() from changing cfg or stats meanwhile */
	fu->credit += (u64)(now - fu->last_tick) * fu->cfg.baud;  /* line time earned since the last run (usually 2 ticks, see README) */
	fu->last_tick = now;                            /* remember when this run happened */
	per_char = (u64)fuart_bits_per_char(&fu->cfg) * HZ;  /* cost of one character: start + data + parity + stop bits */
	while (fu->credit >= per_char && kfifo_get(&fu->tx, &c)) {  /* while there is time for a character, and one to send */
		fu->credit -= per_char;                 /* spend its line time */
		fu->stats.tx_bytes++;                   /* count it as sent */
		if (!(fu->cfg.flags & FUART_F_LOOPBACK))  /* loopback off? */
			continue;                       /* then it went out on a wire nobody listens on */
		if (kfifo_put(&fu->rx, c))              /* loopback on: put it in RX; returns 0 if RX is full */
			fu->stats.rx_bytes++;           /* stored: count it as received */
		else                                    /* RX was full */
			fu->stats.overruns++;           /* lost: nobody read fast enough */
	}
	if (kfifo_is_empty(&fu->tx))                    /* nothing left to send? */
		fu->credit = 0;                         /* an idle line doesn't save up time for later */
	spin_unlock(&fu->hw_lock);                      /* done with shared state */

	wake_up_interruptible(&fu->rx_wait);            /* wake readers: there may be data now */
	wake_up_interruptible(&fu->tx_wait);            /* wake writers: there may be room now */
	mod_timer(&fu->tick, jiffies + 1);              /* run again after the next tick (the timer wheel makes that 1-2 ticks) */
}

/* ================= file operations ================= */

static int fuart_open(struct inode *inode, struct file *file)  /* called for open("/dev/fuartN") */
{
	file->private_data = container_of(inode->i_cdev, struct fuart, cdev);  /* find our struct from its cdev; keep it on the open file */
	return stream_open(inode, file);                /* mark the file as a stream (no seeking); returns 0 */
}

static ssize_t fuart_read(struct file *file, char __user *buf, size_t len,  /* called for read(); buf is a user-space address */
			  loff_t *ppos)                 /* file position: unused, because a stream has none */
{
	struct fuart *fu = file->private_data;          /* our device, saved by fuart_open() */
	unsigned int copied;                            /* bytes actually copied */
	int ret;                                        /* result of the copy */

	if (mutex_lock_interruptible(&fu->read_lock))   /* become the only reader; a signal aborts the wait */
		return -ERESTARTSYS;                    /* interrupted: the kernel restarts or fails the call */
	while (kfifo_is_empty(&fu->rx)) {               /* nothing to read yet */
		mutex_unlock(&fu->read_lock);           /* don't hold the lock while sleeping */
		if (file->f_flags & O_NONBLOCK)         /* opened with O_NONBLOCK? */
			return -EAGAIN;                 /* then say "nothing yet, try later" instead of sleeping */
		if (wait_event_interruptible(fu->rx_wait, !kfifo_is_empty(&fu->rx)))  /* sleep until RX has data */
			return -ERESTARTSYS;            /* woken by a signal (e.g. Ctrl-C) instead */
		if (mutex_lock_interruptible(&fu->read_lock))  /* take the reader lock again */
			return -ERESTARTSYS;            /* interrupted while waiting for the lock */
	}
	ret = kfifo_to_user(&fu->rx, buf, len, &copied);  /* copy up to len bytes from RX into the user's buffer */
	mutex_unlock(&fu->read_lock);                   /* let the next reader in */
	return ret ? ret : copied;                      /* -EFAULT if buf was bad, otherwise the byte count */
}

static ssize_t fuart_write(struct file *file, const char __user *buf,  /* called for write(); buf is in user space */
			   size_t len, loff_t *ppos)    /* len = bytes offered; ppos unused (stream) */
{
	struct fuart *fu = file->private_data;          /* our device */
	unsigned int copied;                            /* bytes actually taken */
	int ret;                                        /* result of the copy */

	if (mutex_lock_interruptible(&fu->write_lock))  /* become the only writer */
		return -ERESTARTSYS;                    /* interrupted by a signal */
	while (kfifo_is_full(&fu->tx)) {                /* no room in TX */
		mutex_unlock(&fu->write_lock);          /* don't hold the lock while sleeping */
		if (file->f_flags & O_NONBLOCK)         /* non-blocking file? */
			return -EAGAIN;                 /* "no room yet, try later" */
		if (wait_event_interruptible(fu->tx_wait, !kfifo_is_full(&fu->tx)))  /* sleep until TX has room */
			return -ERESTARTSYS;            /* woken by a signal instead */
		if (mutex_lock_interruptible(&fu->write_lock))  /* take the writer lock again */
			return -ERESTARTSYS;            /* interrupted while waiting */
	}
	ret = kfifo_from_user(&fu->tx, buf, len, &copied);  /* copy as many bytes as fit from the user's buffer into TX */
	mutex_unlock(&fu->write_lock);                  /* let the next writer in */
	return ret ? ret : copied;                      /* error, or bytes accepted (may be less than len) */
}

/* lets programs use poll()/select()/epoll to wait for data or room */
static __poll_t fuart_poll(struct file *file, poll_table *wait)  /* called for poll(); returns which operations won't block */
{
	struct fuart *fu = file->private_data;          /* our device */
	__poll_t mask = 0;                              /* start with "nothing is ready" */

	poll_wait(file, &fu->rx_wait, wait);            /* re-check when rx_wait is woken (does not sleep itself) */
	poll_wait(file, &fu->tx_wait, wait);            /* re-check when tx_wait is woken */
	if (!kfifo_is_empty(&fu->rx))                   /* data waiting? */
		mask |= EPOLLIN | EPOLLRDNORM;          /* then read() won't block */
	if (!kfifo_is_full(&fu->tx))                    /* room in TX? */
		mask |= EPOLLOUT | EPOLLWRNORM;         /* then write() won't block */
	return mask;                                    /* tell poll() what is ready */
}

static bool fuart_config_ok(const struct fuart_config *c)  /* checks every field of a config from user space */
{
	return c->baud >= 50 && c->baud <= 4000000 &&   /* baud rate in range */
	       c->data_bits >= 5 && c->data_bits <= 8 &&  /* data bits in range */
	       c->parity <= FUART_PARITY_EVEN &&        /* a known parity value */
	       (c->stop_bits == 1 || c->stop_bits == 2) &&  /* 1 or 2 stop bits */
	       !(c->flags & ~FUART_F_ALL);              /* no flag bits we don't know */
}

static void fuart_discard(struct fuart *fu)             /* empties both FIFOs (the FLUSH ioctl) */
{
	mutex_lock(&fu->read_lock);                     /* keep readers out */
	mutex_lock(&fu->write_lock);                    /* keep writers out */
	spin_lock_bh(&fu->hw_lock);                     /* keep the timer out (_bh: also blocks it on this CPU) */
	kfifo_reset(&fu->tx);                           /* drop everything waiting to be sent */
	kfifo_reset(&fu->rx);                           /* drop everything waiting to be read */
	spin_unlock_bh(&fu->hw_lock);                   /* let the timer run again */
	mutex_unlock(&fu->write_lock);                  /* let writers in */
	mutex_unlock(&fu->read_lock);                   /* let readers in */
}

static long fuart_ioctl(struct file *file, unsigned int cmd, unsigned long arg)  /* called for ioctl(fd, cmd, arg) */
{
	struct fuart *fu = file->private_data;          /* our device */
	void __user *uarg = (void __user *)arg;         /* arg is an address in the calling program's memory */
	struct fuart_config cfg;                        /* kernel-side copy of a config */
	struct fuart_stats st;                          /* kernel-side copy of the stats */

	switch (cmd) {                                  /* which ioctl number was sent */
	case FUART_IOC_GET_CONFIG:                      /* "give me the settings" */
		spin_lock_bh(&fu->hw_lock);             /* keep the timer out while copying */
		cfg = fu->cfg;                          /* take a consistent snapshot */
		spin_unlock_bh(&fu->hw_lock);           /* release the lock before touching user memory */
		return copy_to_user(uarg, &cfg, sizeof(cfg)) ? -EFAULT : 0;  /* copy into the program's struct; -EFAULT if the address is bad */

	case FUART_IOC_SET_CONFIG:                      /* "use these settings" */
		if (copy_from_user(&cfg, uarg, sizeof(cfg)))  /* copy the program's struct into the kernel */
			return -EFAULT;                 /* bad address from user space */
		if (!fuart_config_ok(&cfg))             /* check every field */
			return -EINVAL;                 /* invalid value: reject it, change nothing */
		spin_lock_bh(&fu->hw_lock);             /* keep the timer out */
		fu->cfg = cfg;                          /* apply the new settings */
		spin_unlock_bh(&fu->hw_lock);           /* timer sees the new settings on its next tick */
		return 0;                               /* success */

	case FUART_IOC_GET_STATS:                       /* "give me the counters" */
		spin_lock_bh(&fu->hw_lock);             /* keep the timer out */
		st = fu->stats;                         /* snapshot */
		spin_unlock_bh(&fu->hw_lock);           /* release before touching user memory */
		return copy_to_user(uarg, &st, sizeof(st)) ? -EFAULT : 0;  /* copy to the program */

	case FUART_IOC_FLUSH:                           /* "throw away anything buffered" */
		fuart_discard(fu);                      /* empty both FIFOs */
		return 0;                               /* success */

	default:                                        /* any other number */
		return -ENOTTY;                         /* the convention for "not an ioctl this device knows" */
	}
}

static const struct file_operations fuart_fops = {      /* SHARED: the table chrdev_open() installs on every open file */
	.owner          = THIS_MODULE,                  /* module can't be unloaded while a file is open */
	.open           = fuart_open,                   /* open() goes here */
	.read           = fuart_read,                   /* read() goes here */
	.write          = fuart_write,                  /* write() goes here */
	.poll           = fuart_poll,                   /* poll()/select()/epoll go here */
	.unlocked_ioctl = fuart_ioctl,                  /* ioctl() goes here */
	.compat_ioctl   = compat_ptr_ioctl,             /* 32-bit programs on a 64-bit kernel: convert the pointer, then fuart_ioctl */
};

/* ================= driver: probe / remove ================= */

static int fuart_probe(struct platform_device *pdev)   /* called once per matching device (device-tree node or fake device) */
{
	struct fuart *fu;                               /* the new device's state */
	u32 baud = 115200;                              /* default baud rate */
	dev_t devt;                                     /* this device's major:minor number */
	int ret;                                        /* error codes */

	fu = devm_kzalloc(&pdev->dev, sizeof(*fu), GFP_KERNEL);  /* zeroed memory, freed automatically when the device goes away */
	if (!fu)                                        /* out of memory? */
		return -ENOMEM;                         /* report it; the device stays unbound */

	device_property_read_u32(&pdev->dev, "current-speed", &baud);  /* use the device tree's "current-speed" if present; else keep 115200 */
	fu->cfg = (struct fuart_config){ .baud = baud, .data_bits = 8,  /* start-up settings: chosen baud, 8 data bits */
		.parity = FUART_PARITY_NONE, .stop_bits = 1,  /* no parity, 1 stop bit (8N1) */
		.flags = FUART_F_LOOPBACK };            /* loopback on, so a test sees its own data */
	if (!fuart_config_ok(&fu->cfg))                 /* e.g. a silly baud rate in the device tree */
		return dev_err_probe(&pdev->dev, -EINVAL, "bad current-speed %u\n", baud);  /* log the reason and fail */

	spin_lock_init(&fu->hw_lock);                   /* prepare the spinlock */
	INIT_KFIFO(fu->tx);                             /* prepare the TX FIFO (empty) */
	INIT_KFIFO(fu->rx);                             /* prepare the RX FIFO (empty) */
	mutex_init(&fu->read_lock);                     /* prepare the reader lock */
	mutex_init(&fu->write_lock);                    /* prepare the writer lock */
	init_waitqueue_head(&fu->rx_wait);              /* prepare the readers' wait queue */
	init_waitqueue_head(&fu->tx_wait);              /* prepare the writers' wait queue */
	timer_setup(&fu->tick, fuart_hw_tick, 0);       /* the timer will call fuart_hw_tick (not started yet) */

	fu->id = ida_alloc_max(&fuart_ida, FUART_MAX - 1, GFP_KERNEL);  /* lowest free id from 0..7 */
	if (fu->id < 0)                                 /* all 8 in use? */
		return fu->id;                          /* return the error */
	devt = MKDEV(MAJOR(fuart_base), fu->id);        /* our major number, with the id as minor */

	cdev_init(&fu->cdev, &fuart_fops);              /* tie the cdev to our file operations */
	fu->cdev.owner = THIS_MODULE;                   /* hold the module while it's in use */
	ret = cdev_add(&fu->cdev, devt, 1);             /* register major:minor -> cdev; open() can reach us from now on */
	if (ret)                                        /* failed? */
		goto err_ida;                           /* undo the id allocation */

	fu->dev = device_create(&fuart_class, &pdev->dev, devt, fu, "fuart%d", fu->id);  /* make /sys/class/fuart/fuartN; devtmpfs makes /dev/fuartN */
	if (IS_ERR(fu->dev)) {                          /* failed? */
		ret = PTR_ERR(fu->dev);                 /* take the error code out of the pointer */
		goto err_cdev;                          /* undo cdev_add, then the id */
	}

	platform_set_drvdata(pdev, fu);                 /* remember our struct so remove() can find it */
	fu->last_tick = jiffies;                        /* line-time bookkeeping starts now */
	mod_timer(&fu->tick, jiffies + 1);              /* start the simulated hardware */
	dev_info(&pdev->dev, "fuart%d ready, %u baud\n", fu->id, baud);  /* log message, visible in dmesg */
	return 0;                                       /* success: the device is bound to this driver */

err_cdev:                                               /* cleanup point: cdev was added */
	cdev_del(&fu->cdev);                            /* unregister the device number */
err_ida:                                                /* cleanup point: id was allocated */
	ida_free(&fuart_ida, fu->id);                   /* give the id back */
	return ret;                                     /* report the failure */
}

static void fuart_remove(struct platform_device *pdev) /* called when the device goes away (module unload) */
{
	struct fuart *fu = platform_get_drvdata(pdev);  /* the struct saved in probe() */

	device_destroy(&fuart_class, fu->cdev.dev);     /* remove /sys/class/fuart/fuartN; /dev/fuartN disappears */
	cdev_del(&fu->cdev);                            /* new open() calls can no longer reach us */
	timer_shutdown_sync(&fu->tick);                 /* stop the self-re-arming timer and wait if it's running */
	ida_free(&fuart_ida, fu->id);                   /* give the id back */
}                                                       /* fu itself is freed automatically (devm_kzalloc) */

static const struct of_device_id fuart_of_match[] = {   /* device-tree "compatible" strings this driver handles */
	{ .compatible = "example,fuart" },              /* a node with this string makes probe() run */
	{ }                                             /* empty entry marks the end of the table */
};
MODULE_DEVICE_TABLE(of, fuart_of_match);                /* export the table so the module can be auto-loaded for such nodes */

static struct platform_driver fuart_driver = {          /* describes our driver to the kernel */
	.probe  = fuart_probe,                          /* called for each matching device */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0)      /* 6.11 and newer: */
	.remove = fuart_remove,                         /* called when a device is removed */
#else                                                   /* 6.4 to 6.10 (e.g. Ubuntu 24.04's 6.8): */
	.remove_new = fuart_remove,                     /* same thing, under the name those kernels use */
#endif                                                  /* end of the version check */
	.driver = {                                     /* generic driver settings */
		.name                = "fuart",         /* also matches platform devices with this name (our fake ones) */
		.of_match_table      = fuart_of_match,  /* matches device-tree nodes */
		.suppress_bind_attrs = true,            /* no manual unbind through sysfs while files may be open */
	},
};

/* ================= module load / unload ================= */

static unsigned int fake_count = 1;                     /* how many fake devices to create; default 1 */
module_param(fake_count, uint, 0444);                   /* settable at load time (insmod fuart.ko fake_count=2); readable in /sys/module/fuart/parameters */
MODULE_PARM_DESC(fake_count, "fuart devices to create without a device-tree node (0-8)");  /* help text shown by modinfo */

static struct platform_device *fake_pdev[FUART_MAX];    /* SHARED: the fake devices we created, so we can remove them */

static int __init fuart_init(void)                      /* runs at insmod/modprobe; __init memory is freed afterwards */
{
	unsigned int i;                                 /* loop counter */
	int ret;                                        /* error codes */

	ret = alloc_chrdev_region(&fuart_base, 0, FUART_MAX, "fuart");  /* reserve a free major number with minors 0..7; listed in /proc/devices */
	if (ret)                                        /* none free? */
		return ret;                             /* loading fails */
	ret = class_register(&fuart_class);             /* create /sys/class/fuart */
	if (ret)                                        /* failed? */
		goto err_region;                        /* give back the numbers */
	ret = platform_driver_register(&fuart_driver);  /* register the driver; probe() runs for any matching devices */
	if (ret)                                        /* failed? */
		goto err_class;                         /* undo the class, then the numbers */

	for (i = 0; i < min_t(unsigned int, fake_count, FUART_MAX); i++) {  /* for each fake device asked for, at most 8 */
		fake_pdev[i] = platform_device_register_simple("fuart", i, NULL, 0);  /* a device named "fuart" with no resources; matches our driver */
		if (IS_ERR(fake_pdev[i])) {             /* failed? */
			pr_warn("could not create fake device %u\n", i);  /* log it */
			fake_pdev[i] = NULL;            /* remember there's nothing to remove */
		}
	}
	return 0;                                       /* module loaded */

err_class:                                              /* cleanup point: class was registered */
	class_unregister(&fuart_class);                 /* remove /sys/class/fuart */
err_region:                                             /* cleanup point: numbers were reserved */
	unregister_chrdev_region(fuart_base, FUART_MAX); /* give the numbers back */
	return ret;                                     /* loading fails with this error */
}

static void __exit fuart_exit(void)                     /* runs at rmmod */
{
	unsigned int i;                                 /* loop counter */

	for (i = 0; i < FUART_MAX; i++)                 /* every slot */
		if (fake_pdev[i])                       /* one we created? */
			platform_device_unregister(fake_pdev[i]);  /* remove it; this calls fuart_remove() */
	platform_driver_unregister(&fuart_driver);      /* unregister the driver (removes any device-tree devices too) */
	class_unregister(&fuart_class);                 /* remove /sys/class/fuart */
	unregister_chrdev_region(fuart_base, FUART_MAX); /* give back the major and minor numbers */
}

module_init(fuart_init);                                /* fuart_init runs when the module loads */
module_exit(fuart_exit);                                /* fuart_exit runs when it unloads */
MODULE_LICENSE("GPL");                                  /* required to use GPL-only kernel functions such as class_register */
MODULE_DESCRIPTION("fuart: fake UART character device"); /* shown by modinfo */
