# SPDX-License-Identifier: GPL-2.0
# Huawei MateBook 14 2024 (FLMH-XX) out-of-tree kernel modules

obj-m += sil6250.o
obj-m += huawei_ftsc1000.o
obj-m += huawei_ntag0001.o
obj-m += huawei_fn_invert.o

ifeq ($(KERNELRELEASE),)
KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
endif
