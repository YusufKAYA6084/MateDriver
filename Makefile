# Top-level Makefile for Huawei MateBook 14 2024 (FLMH-XX) Linux Drivers

.PHONY: all kernel daemon clean

all: kernel daemon

kernel:
	$(MAKE) -C kernel all

daemon:
	cd fingerprint/sil6250-daemon && cargo build --release -p sil6250d

clean:
	$(MAKE) -C kernel clean
	cd fingerprint/sil6250-daemon && cargo clean
