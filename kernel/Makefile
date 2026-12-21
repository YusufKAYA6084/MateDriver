# SPDX-License-Identifier: GPL-2.0
# Huawei MateBook 14 2024 (FLMH-XX) Linux Kernel Modules
#   1. sil6250.ko         — Silead/Petaic ACPI\SIL6250 Fingerprint EC Mailbox & IRQ Broker
#   2. huawei_ftsc1000.ko — FocalTech FTSC1000 / HUAWEI_THP_DRIVER Touchscreen GPIO Bridge & LPSS I2C PM Fix
#   3. huawei_ntag0001.ko — Touchpad-Embedded NXP NTAG0001 (0x57) NFC I2C Driver

obj-m += sil6250.o
obj-m += huawei_ftsc1000.o
obj-m += huawei_ntag0001.o

KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
