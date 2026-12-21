// SPDX-License-Identifier: GPL-2.0
/*
 * Huawei MateBook 14 2024 (FLMH-XX) Touchscreen & Touchpad Hardware Bridge Driver
 *
 * Locates ACPI device "spi-HUAWEI_THP_DRIVER:00" (\_SB.PC00.SPI0.STHP) on DMI-matched
 * Huawei MateBook 14 2024 (FLMH-XX) systems to control the FocalTech FTSC1000 (2808:5662)
 * touchscreen's physical reset (TPRS, GpioIo[0]) and bus-select (BSEN, GpioIo[1]) GPIOs.
 *
 * Note:
 *   1. Huawei's ACPI _HID "HUAWEI_THP_DRIVER" is 17 characters, exceeding the kernel's
 *      15-char struct acpi_device_id limit (ACPI_ID_LEN = 16), so standard acpi_match_table
 *      truncates and cannot match it. Matching via DMI + bus_find_device_by_name(&spi_bus_type)
 *      avoids the ACPI_ID_LEN truncation bug completely.
 *   2. In FLMH-XX DSDT, \_SB.PC00.SPI0.STHP._CRS orders its 4 GPIO resources as:
 *        index 0: GpioInt INTL (0x00141006)
 *        index 1: GpioIo  TPRS (0x0014088b) - hardware reset
 *        index 2: GpioIo  BSEN (0x00141011) - bus select (SPI-THP vs I2C-HID)
 *        index 3: GpioInt INTH (0x00141092)
 *      We discover the exact GpioIo indices dynamically from ACPI _CRS so we never
 *      accidentally request a GpioInt or swap TPRS and BSEN.
 *
 * Exposes:
 *   /sys/kernel/huawei_flmh/reset_touch  (write 1 to trigger hardware GPIO reset + I2C rebind)
 *   /sys/kernel/huawei_flmh/bsen_level   (read/write 0 or 1 to set BSEN bus-select GPIO level)
 *   /sys/kernel/huawei_flmh/status       (read GPIO & FTSC1000 binding state)
 */

#include <linux/acpi.h>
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
MODULE_PARM_DESC(bsen_level, "BSEN GPIO level for I2C-HID mode (0 or 1, default: 1)");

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
	int tprs_crs_idx;
	int bsen_crs_idx;
	int bsen_init_val;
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

struct thp_crs_state {
	int gpio_seen;
	int io_seen;
	int io_idx[2];
};

static int thp_crs_cb(struct acpi_resource *ares, void *context)
{
	struct thp_crs_state *st = context;

	if (!ares || ares->type != ACPI_RESOURCE_TYPE_GPIO)
		return 0;

	if (ares->data.gpio.connection_type == ACPI_RESOURCE_GPIO_TYPE_IO) {
		if (st->io_seen < 2)
			st->io_idx[st->io_seen++] = st->gpio_seen;
	}
	st->gpio_seen++;
	return 0;
}

static void huawei_discover_thp_gpio_indices(struct huawei_flmh_ctx *ctx)
{
	struct acpi_device *adev = ACPI_COMPANION(ctx->thp_dev);
	struct thp_crs_state st = {
		.io_idx = { -1, -1 },
	};
	LIST_HEAD(res_list);
	int rc;

	/* Fallback to FLMH-XX DSDT layout: 0=INTL, 1=TPRS, 2=BSEN, 3=INTH */
	ctx->tprs_crs_idx = 1;
	ctx->bsen_crs_idx = 2;

	if (!adev)
		return;

	rc = acpi_dev_get_resources(adev, &res_list, thp_crs_cb, &st);
	acpi_dev_free_resource_list(&res_list);
	if (rc >= 0 && st.io_seen >= 2) {
		ctx->tprs_crs_idx = st.io_idx[0];
		ctx->bsen_crs_idx = st.io_idx[1];
		pr_info(DRV_NAME ": STHP _CRS resolved GpioIo indices: TPRS=%d, BSEN=%d (total gpios=%d)\n",
			ctx->tprs_crs_idx, ctx->bsen_crs_idx, st.gpio_seen);
	} else {
		pr_warn(DRV_NAME ": STHP _CRS scan rc=%d io_seen=%d, using fallback indices TPRS=%d BSEN=%d\n",
			rc, st.io_seen, ctx->tprs_crs_idx, ctx->bsen_crs_idx);
	}
}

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

	if (!ctx->thp_dev) {
		ctx->thp_dev = bus_find_device_by_name(&spi_bus_type, NULL, THP_SPI_DEV_NAME);
		if (ctx->thp_dev)
			huawei_discover_thp_gpio_indices(ctx);
	}
	if (!ctx->thp_dev) {
		pr_warn(DRV_NAME ": %s not found on spi bus\n", THP_SPI_DEV_NAME);
		return;
	}

	if (!ctx->gpio_tprs) {
		d = gpiod_get_index(ctx->thp_dev, NULL, ctx->tprs_crs_idx, GPIOD_OUT_HIGH);
		if (IS_ERR(d)) {
			pr_warn(DRV_NAME ": failed to acquire TPRS GPIO (idx %d): %ld\n",
				ctx->tprs_crs_idx, PTR_ERR(d));
		} else {
			ctx->gpio_tprs = d;
			gpiod_set_consumer_name(d, "flmh-tprs");
		}
	}

	if (!ctx->gpio_bsen) {
		d = gpiod_get_index(ctx->thp_dev, NULL, ctx->bsen_crs_idx, GPIOD_ASIS);
		if (IS_ERR(d)) {
			pr_warn(DRV_NAME ": failed to acquire BSEN GPIO (idx %d): %ld\n",
				ctx->bsen_crs_idx, PTR_ERR(d));
		} else {
			ctx->bsen_init_val = gpiod_get_value_cansleep(d);
			gpiod_direction_output(d, bsen_level ? 1 : 0);
			gpiod_set_consumer_name(d, "flmh-bsen");
			ctx->gpio_bsen = d;
			pr_info(DRV_NAME ": acquired BSEN GPIO (idx %d, initial=%d -> set=%d)\n",
				ctx->bsen_crs_idx, ctx->bsen_init_val, bsen_level ? 1 : 0);
		}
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

	if ((pulse_hw_reset || force_pulse) && ctx->gpio_tprs) {
		/* Hold TPRS low while latching BSEN so FocalTech boots cleanly into I2C-HID */
		gpiod_set_value_cansleep(ctx->gpio_tprs, 0);
		msleep(30);
		if (ctx->gpio_bsen)
			gpiod_set_value_cansleep(ctx->gpio_bsen, bsen_level ? 1 : 0);
		msleep(15);
		gpiod_set_value_cansleep(ctx->gpio_tprs, 1);
		msleep(500);
	} else {
		if (ctx->gpio_bsen)
			gpiod_set_value_cansleep(ctx->gpio_bsen, bsen_level ? 1 : 0);
		msleep(200);
	}

	if (!ftsc_dev)
		ftsc_dev = bus_find_device_by_name(&i2c_bus_type, NULL, FTSC_I2C_DEV_NAME);

	if (ftsc_dev) {
		/*
		 * FocalTech FTSC1000 (2808:5662) on FLMH-XX requires a two-stage
		 * i2c_hid bind cycle after hardware reset: the first bind wakes the
		 * panel's I2C-HID controller, then a clean unbind -> 1.8s settle ->
		 * rebind (without pulsing TPRS again) enables continuous touch IRQs.
		 */
		ret = device_attach(ftsc_dev);
		if (ret >= 0) {
			msleep(400);
			device_release_driver(ftsc_dev);
			msleep(1800);
			ret = device_attach(ftsc_dev);
		}
		pr_info(DRV_NAME ": FTSC1000 recovered & attached (ret=%d, tprs=%d, bsen=%d, resets=%u)\n",
			ret,
			ctx->gpio_tprs ? gpiod_get_value_cansleep(ctx->gpio_tprs) : -1,
			ctx->gpio_bsen ? gpiod_get_value_cansleep(ctx->gpio_bsen) : -1,
			++ctx->reset_count);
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

static ssize_t bsen_level_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", bsen_level ? 1 : 0);
}

static ssize_t bsen_level_store(struct kobject *kobj, struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	bool val;
	int ret = kstrtobool(buf, &val);

	if (ret)
		return ret;
	bsen_level = val ? 1 : 0;
	if (g_ctx)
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
			  "ftsc1000_bound=%d\nthp_spi_found=%d\ntprs_idx=%d\nbsen_idx=%d\ntprs_gpio=%d\nbsen_gpio=%d\nbsen_init=%d\nbsen_level=%d\nreset_count=%u\n",
			  bound ? 1 : 0,
			  g_ctx->thp_dev ? 1 : 0,
			  g_ctx->tprs_crs_idx,
			  g_ctx->bsen_crs_idx,
			  g_ctx->gpio_tprs ? gpiod_get_value_cansleep(g_ctx->gpio_tprs) : -1,
			  g_ctx->gpio_bsen ? gpiod_get_value_cansleep(g_ctx->gpio_bsen) : -1,
			  g_ctx->bsen_init_val,
			  bsen_level ? 1 : 0,
			  g_ctx->reset_count);
}

static struct kobj_attribute reset_touch_attr = __ATTR_WO(reset_touch);
static struct kobj_attribute bsen_level_attr = __ATTR_RW(bsen_level);
static struct kobj_attribute status_attr = __ATTR_RO(status);

static struct attribute *huawei_flmh_attrs[] = {
	&reset_touch_attr.attr,
	&bsen_level_attr.attr,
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

	g_ctx->tprs_crs_idx = -1;
	g_ctx->bsen_crs_idx = -1;
	g_ctx->bsen_init_val = -1;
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
