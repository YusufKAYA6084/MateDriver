// SPDX-License-Identifier: GPL-2.0
/*
 * Huawei MateBook 14 2024 (FLMH-XX) Touchscreen & Touchpad Hardware Bridge Driver
 *
 * Locates ACPI device "spi-HUAWEI_THP_DRIVER:00" (\_SB.PC00.SPI0.STHP) on DMI-matched
 * Huawei MateBook 14 2024 (FLMH-XX) systems to control the FocalTech FTSC1000 (2808:5662)
 * touchscreen's physical reset (TPRS, GpioIo[0]) and bus-select (BSEN, GpioIo[1]) GPIOs.
 *
 * Note: Huawei's ACPI _HID "HUAWEI_THP_DRIVER" is 17 characters, exceeding the kernel's
 * 15-char struct acpi_device_id limit (ACPI_ID_LEN = 16), so standard acpi_match_table
 * truncates and cannot match it. Matching via DMI + bus_find_device_by_name(&spi_bus_type)
 * avoids the ACPI_ID_LEN truncation bug completely.
 *
 * Exposes:
 *   /sys/kernel/huawei_flmh/reset_touch  (write 1 to trigger hardware GPIO reset + I2C rebind)
 *   /sys/kernel/huawei_flmh/status       (read GPIO & FTSC1000 binding state)
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dmi.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/pm_runtime.h>
#include <linux/spi/spi.h>
#include <linux/suspend.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

#define DRV_NAME		"huawei_ftsc1000"
#define THP_SPI_DEV_NAME	"spi-HUAWEI_THP_DRIVER:00"
#define FTSC_I2C_DEV_NAME	"i2c-FTSC1000:00"
#define GXTP_I2C_DEV_NAME	"i2c-GXTP7863:00"

static int bsen_level = 1;
module_param(bsen_level, int, 0644);
MODULE_PARM_DESC(bsen_level, "BSEN GPIO level for I2C-HID mode (default: 1, per DSDT _INI)");

static bool pulse_hw_reset = true;
module_param(pulse_hw_reset, bool, 0644);
MODULE_PARM_DESC(pulse_hw_reset, "Pulse TPRS hardware reset GPIO before rebinding FTSC1000");

static bool force_load;
module_param(force_load, bool, 0444);
MODULE_PARM_DESC(force_load, "Load even if DMI product name does not match FLMH");

struct huawei_flmh_ctx {
	struct device *thp_dev;
	struct gpio_desc *gpio_tprs;
	struct gpio_desc *gpio_bsen;
	struct delayed_work recover_work;
	struct notifier_block pm_nb;
	struct kobject *kobj;
	struct mutex lock;
	unsigned int reset_count;
};

static struct huawei_flmh_ctx *g_ctx;

static const struct dmi_system_id huawei_flmh_dmi_table[] = {
	{
		.ident = "Huawei MateBook 14 (2024)",
		.matches = {
			DMI_MATCH(DMI_SYS_VENDOR, "HUAWEI"),
			DMI_MATCH(DMI_PRODUCT_NAME, "FLMH"),
		},
	},
	{ }
};
MODULE_DEVICE_TABLE(dmi, huawei_flmh_dmi_table);

static void huawei_lock_pci_i2c_pm(unsigned short dev_id)
{
	struct pci_dev *pdev = NULL;

	while ((pdev = pci_get_device(PCI_VENDOR_ID_INTEL, dev_id, pdev)) != NULL)
		pm_runtime_forbid(&pdev->dev);
}

static void huawei_lock_i2c_client_pm(const char *name)
{
	struct device *dev = bus_find_device_by_name(&i2c_bus_type, NULL, name);

	if (dev) {
		pm_runtime_forbid(dev);
		put_device(dev);
	}
}

static void huawei_acquire_thp_gpios(struct huawei_flmh_ctx *ctx)
{
	struct gpio_desc *d;

	if (!ctx->thp_dev)
		ctx->thp_dev = bus_find_device_by_name(&spi_bus_type, NULL, THP_SPI_DEV_NAME);
	if (!ctx->thp_dev)
		return;

	if (!ctx->gpio_tprs) {
		d = gpiod_get_index_optional(ctx->thp_dev, NULL, 0, GPIOD_OUT_HIGH);
		if (!IS_ERR(d))
			ctx->gpio_tprs = d;
	}
	if (!ctx->gpio_bsen) {
		d = gpiod_get_index_optional(ctx->thp_dev, NULL, 1,
					     bsen_level ? GPIOD_OUT_HIGH : GPIOD_OUT_LOW);
		if (!IS_ERR(d))
			ctx->gpio_bsen = d;
	}
}

static int huawei_ftsc1000_hw_recover(struct huawei_flmh_ctx *ctx, bool force_pulse)
{
	struct device *ftsc_dev;
	int ret = 0;

	mutex_lock(&ctx->lock);

	huawei_acquire_thp_gpios(ctx);

	/* Keep Meteor Lake LPSS I2C-0 (GXTP7863) & I2C-1 (FTSC1000) awake */
	huawei_lock_pci_i2c_pm(0x7e78);
	huawei_lock_pci_i2c_pm(0x7e79);
	huawei_lock_i2c_client_pm(GXTP_I2C_DEV_NAME);

	ftsc_dev = bus_find_device_by_name(&i2c_bus_type, NULL, FTSC_I2C_DEV_NAME);
	if (ftsc_dev) {
		pm_runtime_forbid(ftsc_dev);
		device_release_driver(ftsc_dev);
	}

	if (ctx->gpio_bsen)
		gpiod_set_value_cansleep(ctx->gpio_bsen, bsen_level ? 1 : 0);

	if ((pulse_hw_reset || force_pulse) && ctx->gpio_tprs) {
		gpiod_set_value_cansleep(ctx->gpio_tprs, 0);
		msleep(25);
		gpiod_set_value_cansleep(ctx->gpio_tprs, 1);
		msleep(180);
	} else {
		msleep(120);
	}

	if (!ftsc_dev)
		ftsc_dev = bus_find_device_by_name(&i2c_bus_type, NULL, FTSC_I2C_DEV_NAME);

	if (ftsc_dev) {
		ret = device_attach(ftsc_dev);
		pr_info(DRV_NAME ": FTSC1000 touchscreen recovered & attached (ret=%d, resets=%u)\n",
			ret, ++ctx->reset_count);
		put_device(ftsc_dev);
	} else {
		pr_warn(DRV_NAME ": %s not found on i2c bus\n", FTSC_I2C_DEV_NAME);
		ret = -ENODEV;
	}

	mutex_unlock(&ctx->lock);
	return ret;
}

static void huawei_recover_work_fn(struct work_struct *work)
{
	struct huawei_flmh_ctx *ctx =
		container_of(to_delayed_work(work), struct huawei_flmh_ctx, recover_work);

	huawei_ftsc1000_hw_recover(ctx, false);
}

static int huawei_pm_notifier(struct notifier_block *nb, unsigned long mode, void *_unused)
{
	struct huawei_flmh_ctx *ctx = container_of(nb, struct huawei_flmh_ctx, pm_nb);

	switch (mode) {
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
		schedule_delayed_work(&ctx->recover_work, msecs_to_jiffies(600));
		break;
	default:
		break;
	}
	return NOTIFY_OK;
}

static ssize_t reset_touch_store(struct kobject *kobj, struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	bool val;
	int ret = kstrtobool(buf, &val);

	if (ret)
		return ret;
	if (val && g_ctx)
		huawei_ftsc1000_hw_recover(g_ctx, true);
	return count;
}

static ssize_t status_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct device *ftsc_dev;
	bool bound = false;

	if (!g_ctx)
		return -ENODEV;

	ftsc_dev = bus_find_device_by_name(&i2c_bus_type, NULL, FTSC_I2C_DEV_NAME);
	if (ftsc_dev) {
		bound = (ftsc_dev->driver != NULL);
		put_device(ftsc_dev);
	}

	return sysfs_emit(buf,
			  "ftsc1000_bound=%d\nthp_spi_found=%d\ntprs_gpio=%d\nbsen_gpio=%d\nbsen_level=%d\nreset_count=%u\n",
			  bound ? 1 : 0,
			  g_ctx->thp_dev ? 1 : 0,
			  g_ctx->gpio_tprs ? gpiod_get_value_cansleep(g_ctx->gpio_tprs) : -1,
			  g_ctx->gpio_bsen ? gpiod_get_value_cansleep(g_ctx->gpio_bsen) : -1,
			  bsen_level,
			  g_ctx->reset_count);
}

static struct kobj_attribute reset_touch_attr = __ATTR_WO(reset_touch);
static struct kobj_attribute status_attr = __ATTR_RO(status);

static struct attribute *huawei_flmh_attrs[] = {
	&reset_touch_attr.attr,
	&status_attr.attr,
	NULL,
};

static const struct attribute_group huawei_flmh_attr_group = {
	.attrs = huawei_flmh_attrs,
};

static int __init huawei_ftsc1000_init(void)
{
	int ret;

	if (!force_load && !dmi_check_system(huawei_flmh_dmi_table))
		return -ENODEV;

	g_ctx = kzalloc(sizeof(*g_ctx), GFP_KERNEL);
	if (!g_ctx)
		return -ENOMEM;

	mutex_init(&g_ctx->lock);
	INIT_DELAYED_WORK(&g_ctx->recover_work, huawei_recover_work_fn);

	g_ctx->kobj = kobject_create_and_add("huawei_flmh", kernel_kobj);
	if (!g_ctx->kobj) {
		kfree(g_ctx);
		g_ctx = NULL;
		return -ENOMEM;
	}

	ret = sysfs_create_group(g_ctx->kobj, &huawei_flmh_attr_group);
	if (ret) {
		kobject_put(g_ctx->kobj);
		kfree(g_ctx);
		g_ctx = NULL;
		return ret;
	}

	huawei_lock_pci_i2c_pm(0x7e78);
	huawei_lock_pci_i2c_pm(0x7e79);
	huawei_lock_i2c_client_pm(GXTP_I2C_DEV_NAME);

	g_ctx->pm_nb.notifier_call = huawei_pm_notifier;
	register_pm_notifier(&g_ctx->pm_nb);

	schedule_delayed_work(&g_ctx->recover_work, msecs_to_jiffies(1500));
	pr_info(DRV_NAME ": Huawei MateBook 14 2024 (FLMH-XX) FTSC1000/THP & LPSS I2C PM driver initialized\n");
	return 0;
}

static void __exit huawei_ftsc1000_exit(void)
{
	if (!g_ctx)
		return;

	unregister_pm_notifier(&g_ctx->pm_nb);
	cancel_delayed_work_sync(&g_ctx->recover_work);

	if (g_ctx->gpio_tprs)
		gpiod_put(g_ctx->gpio_tprs);
	if (g_ctx->gpio_bsen)
		gpiod_put(g_ctx->gpio_bsen);
	if (g_ctx->thp_dev)
		put_device(g_ctx->thp_dev);

	sysfs_remove_group(g_ctx->kobj, &huawei_flmh_attr_group);
	kobject_put(g_ctx->kobj);
	kfree(g_ctx);
	g_ctx = NULL;
}

module_init(huawei_ftsc1000_init);
module_exit(huawei_ftsc1000_exit);

MODULE_AUTHOR("Yusuf Kaya");
MODULE_DESCRIPTION("Huawei MateBook 14 2024 (FLMH-XX) FTSC1000/THP touchscreen & GXTP7863 PM driver");
MODULE_LICENSE("GPL");
