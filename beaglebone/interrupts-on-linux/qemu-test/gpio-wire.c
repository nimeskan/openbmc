// SPDX-License-Identifier: GPL-2.0
/*
 * gpio-wire - TEST ONLY. A pretend GPIO controller with a "wire" from pin 17 to
 * pin 28, because QEMU has no AM335x GPIO. A rising edge on 17 raises pin 28's
 * interrupt 2 us later, from a timer interrupt.
 */
#include <linux/gpio/driver.h>
#include <linux/hrtimer.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#define OUT 17
#define IN  28

static struct platform_device *pdev;
static struct hrtimer timer;
static unsigned long level;
static bool enabled;

static int wire_get(struct gpio_chip *gc, unsigned int o) { return test_bit(o == IN ? OUT : o, &level); }
static int wire_dir(struct gpio_chip *gc, unsigned int o) { return o == OUT ? GPIO_LINE_DIRECTION_OUT : GPIO_LINE_DIRECTION_IN; }
static int wire_in(struct gpio_chip *gc, unsigned int o) { return 0; }

static int wire_set(struct gpio_chip *gc, unsigned int o, int v)
{
	bool was = test_and_change_bit(o, &level);

	if (was == !!v)
		change_bit(o, &level);
	if (o == OUT && v && !was && enabled)
		hrtimer_start(&timer, ns_to_ktime(2000), HRTIMER_MODE_REL_HARD);
	return 0;
}
static int wire_out(struct gpio_chip *gc, unsigned int o, int v) { return wire_set(gc, o, v); }

static struct gpio_chip gc = {
	.label = "gpio-wire", .owner = THIS_MODULE, .base = -1, .ngpio = 32,
	.get = wire_get, .set = wire_set, .get_direction = wire_dir,
	.direction_input = wire_in, .direction_output = wire_out,
};

static enum hrtimer_restart wire_fire(struct hrtimer *t)
{
	generic_handle_domain_irq(gc.irq.domain, IN);
	return HRTIMER_NORESTART;
}

static void wire_mask(struct irq_data *d) { enabled = false; gpiochip_disable_irq(&gc, irqd_to_hwirq(d)); }
static void wire_unmask(struct irq_data *d) { gpiochip_enable_irq(&gc, irqd_to_hwirq(d)); enabled = true; }
static void wire_ack(struct irq_data *d) { }
static int wire_type(struct irq_data *d, unsigned int type) { irq_set_handler_locked(d, handle_edge_irq); return 0; }

static const struct irq_chip wire_irq = {
	.name = "gpio-wire", .irq_ack = wire_ack, .irq_mask = wire_mask, .irq_unmask = wire_unmask,
	.irq_set_type = wire_type, .flags = IRQCHIP_IMMUTABLE, GPIOCHIP_IRQ_RESOURCE_HELPERS,
};

static int __init wire_init(void)
{
	int ret;

	pdev = platform_device_register_simple("gpio-wire", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	hrtimer_setup(&timer, wire_fire, CLOCK_MONOTONIC, HRTIMER_MODE_REL_HARD);
	gc.parent = &pdev->dev;
	gpio_irq_chip_set_chip(&gc.irq, &wire_irq);
	gc.irq.default_type = IRQ_TYPE_NONE;
	gc.irq.handler = handle_edge_irq;
	ret = gpiochip_add_data(&gc, NULL);
	if (ret)
		platform_device_unregister(pdev);
	return ret;
}
static void __exit wire_exit(void)
{
	hrtimer_cancel(&timer);
	gpiochip_remove(&gc);
	platform_device_unregister(pdev);
}
module_init(wire_init);
module_exit(wire_exit);
MODULE_DESCRIPTION("Test-only GPIO controller with a wire between two pins");
MODULE_LICENSE("GPL");
