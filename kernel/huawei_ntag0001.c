// SPDX-License-Identifier: GPL-2.0
/*
 * Huawei MateBook Touchpad-Embedded NFC Tag Driver (ACPI "NTAG0001")
 *
 * Hardware (from FLMH-XX DSDT \_SB.PC00.NFC):
 *   - NXP NTAG I2C Plus connected to \_SB.PC00.I2C0 at 7-bit address 0x57 (400 kHz)
 *   - Edge-ActiveHigh GpioInt RF field-detection interrupt
 *
 * Exposes (compatible across Linux 6.6 .. 7.x+):
 *   /sys/bus/i2c/devices/i2c-NTAG0001:00/uid                  (7-byte NFC UID)
 *   /sys/bus/i2c/devices/i2c-NTAG0001:00/capability_container (4-byte CC)
 *   /sys/bus/i2c/devices/i2c-NTAG0001:00/field_events         (RF tap counter + sysfs_notify)
 *   /sys/bus/i2c/devices/i2c-NTAG0001:00/ndef_hex             (128-byte user EEPROM blocks 0x01..0x08 as hex R/W)
 */

#include <linux/acpi.h>
#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/hex.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sysfs.h>
#include <linux/version.h>

#define NTAG_BLOCK_SIZE		16
#define NTAG_USER_START_BLOCK	0x01
#define NTAG_USER_BLOCKS	8
#define NTAG_USER_BYTES		(NTAG_USER_BLOCKS * NTAG_BLOCK_SIZE)

struct huawei_ntag_data {
	struct i2c_client *client;
	struct mutex lock;
	u8 uid[7];
	u8 cc[4];
	atomic_t field_events;
};

static int ntag_read_block(struct i2c_client *client, u8 block, u8 buf[NTAG_BLOCK_SIZE])
{
	struct i2c_msg msgs[2] = {
		{
			.addr = client->addr,
			.flags = 0,
			.len = 1,
			.buf = &block,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = NTAG_BLOCK_SIZE,
			.buf = buf,
		},
	};
	int ret = i2c_transfer(client->adapter, msgs, 2);

	return (ret == 2) ? 0 : (ret < 0 ? ret : -EIO);
}

static int ntag_write_block(struct i2c_client *client, u8 block, const u8 buf[NTAG_BLOCK_SIZE])
{
	u8 tx[1 + NTAG_BLOCK_SIZE];
	int ret;

	tx[0] = block;
	memcpy(&tx[1], buf, NTAG_BLOCK_SIZE);

	ret = i2c_master_send(client, tx, sizeof(tx));
	if (ret != sizeof(tx))
		return (ret < 0) ? ret : -EIO;

	usleep_range(6000, 9000);
	return 0;
}

static irqreturn_t huawei_ntag_irq_thread(int irq, void *data)
{
	struct huawei_ntag_data *ntag = data;

	atomic_inc(&ntag->field_events);
	sysfs_notify(&ntag->client->dev.kobj, NULL, "field_events");
	return IRQ_HANDLED;
}

static ssize_t uid_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct huawei_ntag_data *ntag = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%02X:%02X:%02X:%02X:%02X:%02X:%02X\n",
			  ntag->uid[0], ntag->uid[1], ntag->uid[2], ntag->uid[3],
			  ntag->uid[4], ntag->uid[5], ntag->uid[6]);
}
static DEVICE_ATTR_RO(uid);

static ssize_t capability_container_show(struct device *dev,
					 struct device_attribute *attr, char *buf)
{
	struct huawei_ntag_data *ntag = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%02X %02X %02X %02X\n",
			  ntag->cc[0], ntag->cc[1], ntag->cc[2], ntag->cc[3]);
}
static DEVICE_ATTR_RO(capability_container);

static ssize_t field_events_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct huawei_ntag_data *ntag = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", atomic_read(&ntag->field_events));
}
static DEVICE_ATTR_RO(field_events);

static ssize_t ndef_hex_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct huawei_ntag_data *ntag = dev_get_drvdata(dev);
	u8 raw[NTAG_USER_BYTES];
	int i, ret, len = 0;

	mutex_lock(&ntag->lock);
	for (i = 0; i < NTAG_USER_BLOCKS; i++) {
		ret = ntag_read_block(ntag->client, NTAG_USER_START_BLOCK + i,
				      &raw[i * NTAG_BLOCK_SIZE]);
		if (ret) {
			mutex_unlock(&ntag->lock);
			return ret;
		}
	}
	mutex_unlock(&ntag->lock);

	for (i = 0; i < NTAG_USER_BYTES; i++)
		len += sysfs_emit_at(buf, len, "%02x", raw[i]);
	len += sysfs_emit_at(buf, len, "\n");
	return len;
}

static ssize_t ndef_hex_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct huawei_ntag_data *ntag = dev_get_drvdata(dev);
	u8 raw[NTAG_USER_BYTES];
	size_t hex_len = count;
	int i, ret;

	while (hex_len > 0 && (buf[hex_len - 1] == '\n' || buf[hex_len - 1] == '\r' || buf[hex_len - 1] == ' '))
		hex_len--;

	if (hex_len == 0 || (hex_len % 2) != 0 || (hex_len / 2) > NTAG_USER_BYTES)
		return -EINVAL;

	memset(raw, 0, sizeof(raw));
	ret = hex2bin(raw, buf, hex_len / 2);
	if (ret)
		return -EINVAL;

	mutex_lock(&ntag->lock);
	for (i = 0; i < NTAG_USER_BLOCKS; i++) {
		ret = ntag_write_block(ntag->client, NTAG_USER_START_BLOCK + i,
				       &raw[i * NTAG_BLOCK_SIZE]);
		if (ret) {
			mutex_unlock(&ntag->lock);
			return ret;
		}
	}
	mutex_unlock(&ntag->lock);

	return count;
}
static DEVICE_ATTR_RW(ndef_hex);

static struct attribute *huawei_ntag_attrs[] = {
	&dev_attr_uid.attr,
	&dev_attr_capability_container.attr,
	&dev_attr_field_events.attr,
	&dev_attr_ndef_hex.attr,
	NULL,
};
ATTRIBUTE_GROUPS(huawei_ntag);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
static int huawei_ntag_probe(struct i2c_client *client)
#else
static int huawei_ntag_probe(struct i2c_client *client, const struct i2c_device_id *id)
#endif
{
	struct huawei_ntag_data *ntag;
	u8 blk0[NTAG_BLOCK_SIZE];
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -EOPNOTSUPP;

	ntag = devm_kzalloc(&client->dev, sizeof(*ntag), GFP_KERNEL);
	if (!ntag)
		return -ENOMEM;

	ntag->client = client;
	mutex_init(&ntag->lock);
	atomic_set(&ntag->field_events, 0);
	i2c_set_clientdata(client, ntag);

	ret = ntag_read_block(client, 0x00, blk0);
	if (ret)
		return dev_err_probe(&client->dev, ret, "failed to read NTAG0001 block 0\n");

	memcpy(ntag->uid, &blk0[0], 7);
	memcpy(ntag->cc, &blk0[12], 4);

	if (client->irq > 0) {
		ret = devm_request_threaded_irq(&client->dev, client->irq, NULL,
						huawei_ntag_irq_thread,
						IRQF_TRIGGER_RISING | IRQF_ONESHOT,
						"huawei_ntag0001", ntag);
		if (ret)
			dev_warn(&client->dev, "RF field IRQ unavailable (%d), sysfs access active\n",
				 ret);
	}

	dev_info(&client->dev,
		 "Huawei Touchpad NFC (NTAG0001) ready, UID %02X:%02X:%02X:%02X:%02X:%02X:%02X\n",
		 ntag->uid[0], ntag->uid[1], ntag->uid[2], ntag->uid[3],
		 ntag->uid[4], ntag->uid[5], ntag->uid[6]);
	return 0;
}

static const struct acpi_device_id huawei_ntag_acpi_ids[] = {
	{ "NTAG0001", 0 },
	{ }
};
MODULE_DEVICE_TABLE(acpi, huawei_ntag_acpi_ids);

static struct i2c_driver huawei_ntag_driver = {
	.driver = {
		.name = "huawei_ntag0001",
		.acpi_match_table = huawei_ntag_acpi_ids,
		.dev_groups = huawei_ntag_groups,
	},
	.probe = huawei_ntag_probe,
};
module_i2c_driver(huawei_ntag_driver);

MODULE_AUTHOR("Yusuf Kaya");
MODULE_DESCRIPTION("Huawei MateBook Touchpad-Embedded NXP NTAG0001 NFC I2C Driver");
MODULE_LICENSE("GPL");
