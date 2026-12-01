# SPDX-License-Identifier: GPL-2.0
#
# r8712u - out-of-tree driver for Realtek RTL8188SU / RTL8191SU / RTL8192SU
# USB Wi-Fi adapters (e.g. 0bda:8192), with a cfg80211/nl80211 interface.
#
#   make                 build for the running kernel
#   make KVER=7.3.0-1    build for another installed kernel
#   sudo make install    install into /lib/modules/$(KVER)/updates
#
# For automatic rebuilds on kernel updates use DKMS (see ./install.sh).

ifneq ($(KERNELRELEASE),)

r8712u-y := rtl871x_cmd.o rtl8712_cmd.o rtl871x_security.o rtl871x_eeprom.o \
	rtl8712_efuse.o hal_init.o usb_halinit.o usb_ops.o usb_ops_linux.o \
	rtl871x_io.o rtl8712_io.o rtl871x_ioctl_set.o rtl8712_led.o \
	rtl871x_mlme.o ieee80211.o rtl871x_mp.o mlme_linux.o recv_linux.o \
	xmit_linux.o usb_intf.o os_intfs.o rtl871x_pwrctrl.o rtl8712_recv.o \
	rtl871x_recv.o rtl871x_sta_mgt.o rtl871x_xmit.o rtl8712_xmit.o \
	rtl8712_cfg80211.o

obj-m := r8712u.o

else

KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build

all: modules

modules:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

install: modules
	$(MAKE) -C $(KDIR) M=$(CURDIR) INSTALL_MOD_DIR=updates modules_install
	depmod -a $(KVER)

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean

.PHONY: all modules install clean

endif
