// SPDX-License-Identifier: GPL-2.0
/*
 * Huawei MateBook 14 2024 (FLMH-XX) Fn-Lock Polarity Inverter
 *
 * Huawei's EC firmware ties the Fn key LED inversely to hotkey mode:
 *   - fn_lock_state = 0 (Fn LED OFF): F1..F12 send KEY_F1..KEY_F12
 *   - fn_lock_state = 1 (Fn LED ON):  F1..F12 send Brightness/Volume/MicMute hotkeys
 *
 * This lightweight DMI-matched input filter swaps F1/F2/F4/F5/F6/F7 <->
 * Brightness/Volume/MicMute bidirectionally (while preserving Alt/Ctrl/Super
 * combinations such as Alt+F4 and Ctrl+F5), so that with fn_lock_state = 0:
 *   - Fn LED OFF -> single-press F1..F7 triggers Brightness/Volume/MicMute
 *   - Fn LED ON  -> single-press F1..F7 triggers F1..F7
 *   - Alt+F4 / Ctrl+F5 -> always passed through as Alt+F4 / Ctrl+F5
 */

#include <linux/dmi.h>
#include <linux/input.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

#define DRV_NAME	"huawei_fn_invert"
#define EV_QUEUE_SIZE	64

static bool enabled = true;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "Invert Fn-Lock key behavior (default: true)");

static bool force_load;
module_param(force_load, bool, 0444);
MODULE_PARM_DESC(force_load, "Load even if DMI product name does not match FLMH");

struct fn_pair {
	unsigned int fkey;
	unsigned int hotkey;
};

static const struct fn_pair fn_pairs[] = {
	{ KEY_F1, KEY_BRIGHTNESSDOWN },
	{ KEY_F2, KEY_BRIGHTNESSUP },
	{ KEY_F4, KEY_MUTE },
	{ KEY_F5, KEY_VOLUMEDOWN },
	{ KEY_F6, KEY_VOLUMEUP },
	{ KEY_F7, KEY_MICMUTE },
};

#define NUM_PAIRS ARRAY_SIZE(fn_pairs)

struct queued_key {
	unsigned int code;
	int value;
};

struct fn_invert_ctx {
	struct input_dev *vdev;
	spinlock_t lock;
	unsigned int mod_mask;
	/* Track emitted keycode per physical code so key-release never sticks */
	unsigned int active_fkey[NUM_PAIRS];
	unsigned int active_hotkey[NUM_PAIRS];
	struct queued_key queue[EV_QUEUE_SIZE];
	unsigned int q_head;
	unsigned int q_tail;
	struct work_struct emit_work;
};

static struct fn_invert_ctx *g_fn;

enum {
	MOD_LALT  = BIT(0),
	MOD_RALT  = BIT(1),
	MOD_LCTRL = BIT(2),
	MOD_RCTRL = BIT(3),
	MOD_LMETA = BIT(4),
	MOD_RMETA = BIT(5),
};

static const struct dmi_system_id huawei_fn_dmi_table[] = {
	{
		.ident = "Huawei MateBook 14 (2024)",
		.matches = {
			DMI_MATCH(DMI_SYS_VENDOR, "HUAWEI"),
			DMI_MATCH(DMI_PRODUCT_NAME, "FLMH"),
		},
	},
	{ }
};
MODULE_DEVICE_TABLE(dmi, huawei_fn_dmi_table);

static unsigned int code_to_mod_bit(unsigned int code)
{
	switch (code) {
	case KEY_LEFTALT:   return MOD_LALT;
	case KEY_RIGHTALT:  return MOD_RALT;
	case KEY_LEFTCTRL:  return MOD_LCTRL;
	case KEY_RIGHTCTRL: return MOD_RCTRL;
	case KEY_LEFTMETA:  return MOD_LMETA;
	case KEY_RIGHTMETA: return MOD_RMETA;
	default:            return 0;
	}
}

static void fn_emit_work_fn(struct work_struct *work)
{
	struct fn_invert_ctx *ctx = container_of(work, struct fn_invert_ctx, emit_work);
	struct queued_key ev;
	unsigned long flags;

	for (;;) {
		spin_lock_irqsave(&ctx->lock, flags);
		if (ctx->q_head == ctx->q_tail) {
			spin_unlock_irqrestore(&ctx->lock, flags);
			break;
		}
		ev = ctx->queue[ctx->q_tail];
		ctx->q_tail = (ctx->q_tail + 1) % EV_QUEUE_SIZE;
		spin_unlock_irqrestore(&ctx->lock, flags);

		input_report_key(ctx->vdev, ev.code, ev.value);
		input_sync(ctx->vdev);
	}
}

static void fn_enqueue_locked(struct fn_invert_ctx *ctx, unsigned int code, int value)
{
	unsigned int next = (ctx->q_head + 1) % EV_QUEUE_SIZE;

	if (next == ctx->q_tail)
		return;
	ctx->queue[ctx->q_head].code = code;
	ctx->queue[ctx->q_head].value = value;
	ctx->q_head = next;
	schedule_work(&ctx->emit_work);
}

static bool fn_invert_filter(struct input_handle *handle,
			     unsigned int type, unsigned int code, int value)
{
	struct fn_invert_ctx *ctx = g_fn;
	unsigned long flags;
	unsigned int mod_bit;
	size_t i;

	if (!ctx || type != EV_KEY)
		return false;

	spin_lock_irqsave(&ctx->lock, flags);

	mod_bit = code_to_mod_bit(code);
	if (mod_bit) {
		if (value)
			ctx->mod_mask |= mod_bit;
		else
			ctx->mod_mask &= ~mod_bit;
		spin_unlock_irqrestore(&ctx->lock, flags);
		return false;
	}

	/* Check F-keys (F1/F2/F4/F5/F6/F7) */
	for (i = 0; i < NUM_PAIRS; i++) {
		if (code == fn_pairs[i].fkey) {
			unsigned int mapped = ctx->active_fkey[i];

			if (value == 1) {
				if (enabled && ctx->mod_mask == 0)
					mapped = fn_pairs[i].hotkey;
				else
					mapped = 0;
				ctx->active_fkey[i] = mapped;
			}
			if (mapped) {
				fn_enqueue_locked(ctx, mapped, value);
				if (value == 0)
					ctx->active_fkey[i] = 0;
				spin_unlock_irqrestore(&ctx->lock, flags);
				return true;
			}
			spin_unlock_irqrestore(&ctx->lock, flags);
			return false;
		}
	}

	/* Check hotkeys (Brightness/Volume/MicMute) -> invert back to F-keys */
	for (i = 0; i < NUM_PAIRS; i++) {
		if (code == fn_pairs[i].hotkey) {
			unsigned int mapped = ctx->active_hotkey[i];

			if (value == 1) {
				mapped = enabled ? fn_pairs[i].fkey : 0;
				ctx->active_hotkey[i] = mapped;
			}
			if (mapped) {
				fn_enqueue_locked(ctx, mapped, value);
				if (value == 0)
					ctx->active_hotkey[i] = 0;
				spin_unlock_irqrestore(&ctx->lock, flags);
				return true;
			}
			spin_unlock_irqrestore(&ctx->lock, flags);
			return false;
		}
	}

	spin_unlock_irqrestore(&ctx->lock, flags);
	return false;
}

static bool fn_invert_match(struct input_handler *handler, struct input_dev *dev)
{
	if (!g_fn || dev == g_fn->vdev)
		return false;

	if (dev->id.bustype == BUS_I8042 && dev->name &&
	    strstr(dev->name, "AT Translated Set 2 keyboard"))
		return true;

	if (dev->name && strstr(dev->name, "Huawei WMI hotkeys"))
		return true;

	return false;
}

static int fn_invert_connect(struct input_handler *handler,
			     struct input_dev *dev,
			     const struct input_device_id *id)
{
	struct input_handle *handle;
	int err;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = DRV_NAME;

	err = input_register_handle(handle);
	if (err)
		goto err_free;

	err = input_open_device(handle);
	if (err)
		goto err_unreg;

	pr_info(DRV_NAME ": attached to '%s'\n", dev->name);
	return 0;

err_unreg:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return err;
}

static void fn_invert_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id fn_invert_ids[] = {
	{ .driver_info = 1 },
	{ }
};

static struct input_handler fn_invert_handler = {
	.filter		= fn_invert_filter,
	.match		= fn_invert_match,
	.connect	= fn_invert_connect,
	.disconnect	= fn_invert_disconnect,
	.name		= DRV_NAME,
	.id_table	= fn_invert_ids,
};

static int __init huawei_fn_invert_init(void)
{
	struct fn_invert_ctx *ctx;
	size_t i;
	int err;

	if (!force_load && !dmi_check_system(huawei_fn_dmi_table))
		return -ENODEV;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	spin_lock_init(&ctx->lock);
	INIT_WORK(&ctx->emit_work, fn_emit_work_fn);

	ctx->vdev = input_allocate_device();
	if (!ctx->vdev) {
		kfree(ctx);
		return -ENOMEM;
	}

	ctx->vdev->name = "Huawei MateBook 14 Fn-Invert Virtual Keyboard";
	ctx->vdev->phys = "huawei_fn_invert/input0";
	ctx->vdev->id.bustype = BUS_VIRTUAL;
	ctx->vdev->id.vendor = 0x19e5;
	ctx->vdev->id.product = 0x0001;
	ctx->vdev->id.version = 0x0100;

	__set_bit(EV_KEY, ctx->vdev->evbit);
	for (i = 0; i < NUM_PAIRS; i++) {
		__set_bit(fn_pairs[i].fkey, ctx->vdev->keybit);
		__set_bit(fn_pairs[i].hotkey, ctx->vdev->keybit);
	}

	err = input_register_device(ctx->vdev);
	if (err) {
		input_free_device(ctx->vdev);
		kfree(ctx);
		return err;
	}

	g_fn = ctx;
	err = input_register_handler(&fn_invert_handler);
	if (err) {
		g_fn = NULL;
		input_unregister_device(ctx->vdev);
		kfree(ctx);
		return err;
	}

	pr_info(DRV_NAME ": initialized (enabled=%d)\n", enabled ? 1 : 0);
	return 0;
}

static void __exit huawei_fn_invert_exit(void)
{
	if (!g_fn)
		return;

	input_unregister_handler(&fn_invert_handler);
	cancel_work_sync(&g_fn->emit_work);
	input_unregister_device(g_fn->vdev);
	kfree(g_fn);
	g_fn = NULL;
}

module_init(huawei_fn_invert_init);
module_exit(huawei_fn_invert_exit);

MODULE_AUTHOR("Yusuf Kaya");
MODULE_DESCRIPTION("Huawei MateBook 14 2024 (FLMH-XX) Fn-Lock polarity inverter");
MODULE_LICENSE("GPL");
