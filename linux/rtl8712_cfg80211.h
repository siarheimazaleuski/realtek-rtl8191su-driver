/* SPDX-License-Identifier: GPL-2.0 */
/*
 * cfg80211 (nl80211) interface for the r8712u driver.
 *
 * The RTL8712/RTL8188SU/RTL8191SU/RTL8192SU firmware does scanning,
 * authentication and association itself ("full MAC"), so the driver
 * implements cfg80211's connect/disconnect/scan/key operations and
 * reports the firmware's events back to cfg80211.
 */
#ifndef __RTL8712_CFG80211_H
#define __RTL8712_CFG80211_H

#include <linux/workqueue.h>
#include <net/cfg80211.h>

struct _adapter;

enum r8712_cfg_state {
	R8712_CFG_IDLE,
	R8712_CFG_CONNECTING,
	R8712_CFG_CONNECTED,
};

#define R8712_NUM_CHANNELS	14
#define R8712_NUM_RATES		12

struct r8712_cfg80211 {
	struct wiphy *wiphy;
	struct wireless_dev wdev;
	struct _adapter *adapter;
	bool registered;

	/* protects scan_req, state, bssid */
	spinlock_t lock;
	struct cfg80211_scan_request *scan_req;
	enum r8712_cfg_state state;
	u8 bssid[ETH_ALEN];

	/* reports a failure if the firmware never answers a connect */
	struct delayed_work connect_timeout;
	/* leaves a BSS the firmware joined after cfg80211 gave up on it */
	struct work_struct disassoc_work;

	struct ieee80211_channel channels[R8712_NUM_CHANNELS];
	struct ieee80211_rate rates[R8712_NUM_RATES];
	struct ieee80211_supported_band band;
};

int r8712_cfg80211_init(struct _adapter *adapter, struct device *dev);
void r8712_cfg80211_deinit(struct _adapter *adapter);
void r8712_cfg80211_free(struct r8712_cfg80211 *cfg);

/* hooks called from the driver core (may run in atomic context) */
void r8712_cfg80211_indicate_connect(struct _adapter *adapter);
void r8712_cfg80211_indicate_disconnect(struct _adapter *adapter);
void r8712_cfg80211_join_failed(struct _adapter *adapter);
void r8712_cfg80211_scan_done(struct _adapter *adapter, bool aborted);
void r8712_cfg80211_mic_failure(struct _adapter *adapter, bool group);

#endif /* __RTL8712_CFG80211_H */
