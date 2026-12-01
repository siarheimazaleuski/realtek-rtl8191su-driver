#!/bin/sh
# Collect diagnostics for the r8712u driver into one file.
#   sudo ./r8712u-diag.sh          -> writes /tmp/r8712u-diag.txt
# No passwords are collected.
OUT=/tmp/r8712u-diag.txt

# find the network interface that belongs to r8712u
IF=""
for d in /sys/class/net/*; do
	drv=$(basename "$(readlink -f "$d/device/driver" 2>/dev/null)" 2>/dev/null)
	[ "$drv" = r8712u ] && IF=$(basename "$d")
done

run() {
	echo
	echo "\$ $*"
	sh -c "$*" 2>&1
}

{
	echo "r8712u diagnostics, $(date)"
	echo "interface: ${IF:-NOT FOUND}"
	run "uname -a"
	run "grep r8712u /proc/modules"
	run "lsusb -t | grep -B2 -A1 r8712u"
	run "lsusb -v -d 0bda:8192 2>/dev/null | grep -E 'bcdUSB|MaxPower|bNumEndpoints|bEndpointAddress|wMaxPacketSize'"

	command -v iw >/dev/null 2>&1 || echo "(iw is not installed: sudo apt install iw)"
	if [ -n "$IF" ]; then
		run "iw dev $IF info"
		run "iw dev $IF link"
		run "iw dev $IF station dump"
		run "ip -s link show $IF"
		run "ip addr show $IF"
		run "ip neigh show dev $IF"
		run "nmcli -f GENERAL.STATE,GENERAL.CONNECTION,IP4,IP6 device show $IF"
		run "nmcli -f SSID,BSSID,SECURITY,CHAN,RATE,SIGNAL,IN-USE device wifi list ifname $IF"
	fi
	run "nmcli device status"
	run "ip route"
	run "ip -6 route | head -20"
	run "resolvectl status 2>/dev/null | head -40"

	if [ -n "$IF" ]; then
		GW=$(ip -4 route show dev "$IF" | awk '/^default/ {print $3; exit}')
		echo
		echo "gateway via $IF: ${GW:-none}"
		[ -n "$GW" ] && run "ping -I $IF -c 4 -W 2 $GW"
		run "ping -I $IF -c 4 -W 2 1.1.1.1"
		run "ip -s link show $IF"
	fi
	run "getent hosts example.com"
	run "curl -sS -m 10 -o /dev/null -w 'http %{http_code} via %{local_ip}\n' https://example.com"

	run "dmesg | grep -iE 'r8712|cfg80211|usb 3-' | tail -n 80"
	run "journalctl -b -u NetworkManager --no-pager --since '-30 min' | grep -iE '${IF:-wlx}|dhcp|supplicant|wpa' | tail -n 80"
} > "$OUT"

echo "Saved to $OUT ($(wc -l < "$OUT") lines). Please send that file."
