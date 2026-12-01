#!/bin/sh
# Install the r8712u driver (RTL8188SU/RTL8191SU/RTL8192SU) with DKMS,
# so it is rebuilt automatically for the kernels 6.1.x-7.3.x.
#
#   sudo ./install.sh            install / update
#   sudo ./install.sh --remove   uninstall
set -eu

NAME=r8712u
VERSION=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"/\1/p' "$(dirname "$0")/dkms.conf")
SRC=$(cd "$(dirname "$0")" && pwd)
DEST=/usr/src/$NAME-$VERSION
KVER=$(uname -r)

die() { echo "error: $*" >&2; exit 1; }

[ "$(id -u)" -eq 0 ] || die "run as root (sudo $0)"

if [ "${1:-}" = "--remove" ]; then
	modprobe -r "$NAME" 2>/dev/null || true
	if command -v dkms >/dev/null 2>&1; then
		dkms remove "$NAME/$VERSION" --all 2>/dev/null || true
	fi
	rm -rf "$DEST"
	rm -f "/lib/modules/$KVER/updates/$NAME.ko"*
	depmod -a "$KVER"
	echo "$NAME removed."
	exit 0
fi

# a previous r8712u build that hung while unloading cannot be replaced
if grep -qE "^$NAME .* (Unloading|Loading) " /proc/modules; then
	die "the old $NAME module is stuck while $(awk -v n=$NAME '$1==n{print tolower($5)}' /proc/modules).
  Reboot, then run this script again."
fi

# 1. prerequisites
command -v dkms >/dev/null 2>&1 || die "dkms is not installed.
  Debian/Ubuntu: apt install dkms linux-headers-\$(uname -r)
  Fedora:        dnf install dkms kernel-devel
  Arch:          pacman -S dkms linux-headers"
[ -d "/lib/modules/$KVER/build" ] || die "kernel headers for $KVER are missing (see the dkms hint above)."

fw_found=no
for f in /lib/firmware/rtlwifi/rtl8712u.bin /lib/firmware/rtlwifi/rtl8712u.bin.xz \
	 /lib/firmware/rtlwifi/rtl8712u.bin.zst; do
	[ -e "$f" ] && fw_found=yes
done
if [ "$fw_found" = no ]; then
	echo "warning: firmware rtlwifi/rtl8712u.bin not found."
	echo "         Install your distribution's linux-firmware package, or copy"
	echo "         rtlwifi/rtl8712u.bin from linux-firmware.git to /lib/firmware/rtlwifi/"
fi

# 2. build and install with DKMS
if dkms status "$NAME/$VERSION" 2>/dev/null | grep -q .; then
	dkms remove "$NAME/$VERSION" --all >/dev/null 2>&1 || true
fi
rm -rf "$DEST"
mkdir -p "$DEST"
cp "$SRC"/*.c "$SRC"/*.h "$SRC"/Makefile "$SRC"/dkms.conf "$DEST"/
dkms add "$NAME/$VERSION"
dkms build "$NAME/$VERSION" -k "$KVER"
dkms install "$NAME/$VERSION" -k "$KVER" --force

# 3. replace a running older build, then load the new one
#    (udev may already be loading it for a plugged-in adapter)
if grep -q "^$NAME .* Live " /proc/modules; then
	echo "unloading the running $NAME..."
	modprobe -r "$NAME" || die "could not unload the running $NAME; reboot and run this script again"
fi
command -v udevadm >/dev/null 2>&1 && udevadm settle --timeout=30 || true
if ! grep -q "^$NAME " /proc/modules; then
	if ! modprobe "$NAME"; then
		sleep 2
		command -v udevadm >/dev/null 2>&1 && udevadm settle --timeout=30 || true
	fi
fi
if ! grep -q "^$NAME " /proc/modules; then
	echo "---- kernel log ----"
	dmesg | grep -iE "r8712|module|key|cfg80211|taint" | tail -n 25
	echo "--------------------"
	if command -v mokutil >/dev/null 2>&1 && mokutil --sb-state 2>/dev/null | grep -qi enabled; then
		echo "Secure Boot is enabled: the module must be signed with an enrolled key."
		echo "DKMS signed it; enroll that key once with:"
		echo "  sudo mokutil --import /var/lib/shim-signed/mok/MOK.der   (Ubuntu)"
		echo "  sudo mokutil --import /var/lib/dkms/mok.pub              (other distros)"
		echo "then reboot and choose 'Enroll MOK' in the blue screen."
	fi
	die "could not load $NAME (see the kernel log above)"
fi
echo "$NAME $VERSION installed and loaded. Plug in the adapter, then: iw dev"
