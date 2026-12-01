// SPDX-License-Identifier: GPL-2.0
/*
 * rtl8712_cfg80211.c - cfg80211 (nl80211) interface for r8712u
 *
 * Replaces the Wireless Extensions interface of the old staging driver,
 * so the adapter works with NetworkManager, iwd/wpa_supplicant (nl80211
 * driver) and `iw`, and on kernels built without CONFIG_WIRELESS_EXT.
 *
 * The chip firmware performs site survey and join on its own; this file
 * translates cfg80211 requests into the driver's existing MLME calls and
 * reports firmware events back to cfg80211.
 */

#include <linux/version.h>
#include <linux/etherdevice.h>
#include <linux/usb.h>
#include <linux/ieee80211.h>
#include <net/cfg80211.h>

#include "osdep_service.h"
#include "drv_types.h"
#include "wlan_bssdef.h"
#include "rtl871x_mlme.h"
#include "rtl871x_ioctl_set.h"
#include "rtl871x_security.h"
#include "rtl8712_recv.h"
#include "sta_info.h"
#include "rtl8712_cfg80211.h"

/* ---- cfg80211 API differences between kernel versions ---------------- */

/* add_key/del_key/get_station take a wireless_dev since 7.1 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 1, 0)
#define R8712_KEY_DEV		struct wireless_dev *wdev
#define R8712_KEY_NDEV		(wdev->netdev)
#else
#define R8712_KEY_DEV		struct net_device *ndev
#define R8712_KEY_NDEV		(ndev)
#endif

/* set_wiphy_params got a radio index in 6.17 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
#define R8712_RADIO_IDX		int radio_idx,
#else
#define R8712_RADIO_IDX
#endif

/* ---- static tables ---------------------------------------------------- */

static const struct ieee80211_rate r8712_rates[R8712_NUM_RATES] = {
	{ .bitrate = 10,  .hw_value = 0x02 },
	{ .bitrate = 20,  .hw_value = 0x04,
	  .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 55,  .hw_value = 0x0b,
	  .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 110, .hw_value = 0x16,
	  .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 60,  .hw_value = 0x0c },
	{ .bitrate = 90,  .hw_value = 0x12 },
	{ .bitrate = 120, .hw_value = 0x18 },
	{ .bitrate = 180, .hw_value = 0x24 },
	{ .bitrate = 240, .hw_value = 0x30 },
	{ .bitrate = 360, .hw_value = 0x48 },
	{ .bitrate = 480, .hw_value = 0x60 },
	{ .bitrate = 540, .hw_value = 0x6c },
};

static const u32 r8712_cipher_suites[] = {
	WLAN_CIPHER_SUITE_WEP40,
	WLAN_CIPHER_SUITE_WEP104,
	WLAN_CIPHER_SUITE_TKIP,
	WLAN_CIPHER_SUITE_CCMP,
};

/* ---- helpers ---------------------------------------------------------- */

static inline struct r8712_cfg80211 *wiphy_to_cfg(struct wiphy *wiphy)
{
	return *(struct r8712_cfg80211 **)wiphy_priv(wiphy);
}

static inline struct _adapter *wiphy_to_adapter(struct wiphy *wiphy)
{
	return wiphy_to_cfg(wiphy)->adapter;
}

/* The firmware reports signal strength as 0..100 % */
static s32 r8712_percent_to_mbm(s32 percent)
{
	if (percent < 0)
		percent = 0;
	if (percent > 100)
		percent = 100;
	return (percent / 2 - 95) * 100;
}

static struct ieee80211_channel *r8712_channel(struct wiphy *wiphy, u32 ch)
{
	if (ch < 1 || ch > R8712_NUM_CHANNELS)
		return NULL;
	return ieee80211_get_channel(wiphy,
			ieee80211_channel_to_frequency(ch, NL80211_BAND_2GHZ));
}

/* Hand one entry of the driver's scan list to cfg80211. */
static void r8712_inform_bss(struct wiphy *wiphy, struct wlan_bssid_ex *bss)
{
	struct ieee80211_channel *chan;
	struct cfg80211_bss *cbss;
	u64 tsf;
	u16 cap, bint;

	if (bss->IELength < sizeof(struct NDIS_802_11_FIXED_IEs) ||
	    bss->IELength > MAX_IE_SZ)
		return;
	chan = r8712_channel(wiphy, bss->Configuration.DSConfig);
	if (!chan)
		return;

	/* IEs[] starts with timestamp(8), beacon interval(2), capability(2) */
	tsf = get_unaligned_le64(&bss->IEs[0]);
	bint = get_unaligned_le16(&bss->IEs[8]);
	cap = get_unaligned_le16(&bss->IEs[10]);

	cbss = cfg80211_inform_bss(wiphy, chan, CFG80211_BSS_FTYPE_UNKNOWN,
				   bss->MacAddress, tsf, cap, bint,
				   &bss->IEs[12], bss->IELength - 12,
				   r8712_percent_to_mbm(bss->Rssi), GFP_ATOMIC);
	cfg80211_put_bss(wiphy, cbss);
}

static void r8712_inform_scan_results(struct _adapter *adapter)
{
	struct wiphy *wiphy = adapter->cfg->wiphy;
	struct __queue *queue = &adapter->mlmepriv.scanned_queue;
	struct wlan_network *pnetwork;
	struct list_head *plist, *phead;
	unsigned long flags;

	spin_lock_irqsave(&queue->lock, flags);
	phead = &queue->queue;
	for (plist = phead->next; !end_of_queue_search(phead, plist);
	     plist = plist->next) {
		pnetwork = container_of(plist, struct wlan_network, list);
		r8712_inform_bss(wiphy, &pnetwork->network);
	}
	spin_unlock_irqrestore(&queue->lock, flags);
}

static u32 r8712_cipher_to_privacy(u32 cipher)
{
	switch (cipher) {
	case WLAN_CIPHER_SUITE_WEP40:
		return _WEP40_;
	case WLAN_CIPHER_SUITE_WEP104:
		return _WEP104_;
	case WLAN_CIPHER_SUITE_TKIP:
		return _TKIP_;
	case WLAN_CIPHER_SUITE_CCMP:
		return _AES_;
	default:
		return _NO_PRIVACY_;
	}
}

static void r8712_reset_security(struct _adapter *adapter)
{
	struct security_priv *sec = &adapter->securitypriv;

	sec->AuthAlgrthm = 0;
	sec->PrivacyAlgrthm = _NO_PRIVACY_;
	sec->XGrpPrivacy = _NO_PRIVACY_;
	sec->XGrpKeyid = 1;
	sec->ndisauthtype = Ndis802_11AuthModeOpen;
	sec->ndisencryptstatus = Ndis802_11EncryptionDisabled;
	sec->binstallGrpkey = false;
	sec->wps_phase = false;
	sec->wps_ie_len = 0;
}

static int r8712_set_wep_key(struct _adapter *adapter, u8 idx,
			     const u8 *key, int key_len)
{
	struct NDIS_802_11_WEP wep;

	if (idx >= WEP_KEYS || (key_len != 5 && key_len != 13))
		return -EINVAL;
	memset(&wep, 0, sizeof(wep));
	wep.KeyIndex = idx;
	wep.KeyLength = key_len;
	wep.Length = key_len + offsetof(struct NDIS_802_11_WEP, KeyMaterial);
	memcpy(wep.KeyMaterial, key, key_len);
	if (r8712_set_802_11_add_wep(adapter, &wep))
		return -EIO;
	adapter->securitypriv.XGrpPrivacy = adapter->securitypriv.PrivacyAlgrthm;
	return 0;
}

static void r8712_cancel_connect_timeout(struct r8712_cfg80211 *cfg)
{
	cancel_delayed_work(&cfg->connect_timeout);
}

/* ---- cfg80211_ops ----------------------------------------------------- */

static int r8712_cfg_change_iface(struct wiphy *wiphy, struct net_device *ndev,
				  enum nl80211_iftype type,
				  struct vif_params *params)
{
	if (type != NL80211_IFTYPE_STATION)
		return -EOPNOTSUPP;
	ndev->ieee80211_ptr->iftype = type;
	return 0;
}

static int r8712_cfg_scan(struct wiphy *wiphy,
			  struct cfg80211_scan_request *request)
{
	struct r8712_cfg80211 *cfg = wiphy_to_cfg(wiphy);
	struct _adapter *adapter = cfg->adapter;
	struct mlme_priv *pmlmepriv = &adapter->mlmepriv;
	unsigned long flags;
	u8 ok;

	if (adapter->driver_stopped || adapter->surprise_removed)
		return -ENODEV;
	if (!adapter->bup || !adapter->hw_init_completed)
		return -ENETDOWN;
	if (check_fwstate(pmlmepriv, _FW_UNDER_LINKING))
		return -EBUSY;

	spin_lock_irqsave(&cfg->lock, flags);
	if (cfg->scan_req) {
		spin_unlock_irqrestore(&cfg->lock, flags);
		return -EBUSY;
	}
	cfg->scan_req = request;
	spin_unlock_irqrestore(&cfg->lock, flags);

	if (request->n_ssids && request->ssids[0].ssid_len) {
		/* directed probe, needed for hidden networks */
		struct ndis_802_11_ssid ssid;
		unsigned long irql;

		memset(&ssid, 0, sizeof(ssid));
		ssid.SsidLength = min_t(u32, request->ssids[0].ssid_len,
					IEEE80211_MAX_SSID_LEN);
		memcpy(ssid.Ssid, request->ssids[0].ssid, ssid.SsidLength);
		spin_lock_irqsave(&pmlmepriv->lock, irql);
		if (check_fwstate(pmlmepriv, _FW_UNDER_SURVEY))
			ok = true;	/* already scanning, just wait for it */
		else if (pmlmepriv->sitesurveyctrl.traffic_busy)
			ok = false;
		else
			ok = r8712_sitesurvey_cmd(adapter, &ssid);
		spin_unlock_irqrestore(&pmlmepriv->lock, irql);
	} else {
		ok = r8712_set_802_11_bssid_list_scan(adapter);
	}

	if (!ok) {
		spin_lock_irqsave(&cfg->lock, flags);
		cfg->scan_req = NULL;
		spin_unlock_irqrestore(&cfg->lock, flags);
		return -EBUSY;
	}
	return 0;
}

static void r8712_cfg_abort_scan(struct wiphy *wiphy, struct wireless_dev *wdev)
{
	r8712_cfg80211_scan_done(wiphy_to_adapter(wiphy), true);
}

static int r8712_cfg_set_crypto(struct _adapter *adapter,
				struct cfg80211_connect_params *sme)
{
	struct security_priv *sec = &adapter->securitypriv;
	struct cfg80211_crypto_settings *c = &sme->crypto;
	u32 pairwise = c->n_ciphers_pairwise ? c->ciphers_pairwise[0] : 0;
	bool psk = true;
	int i;

	r8712_reset_security(adapter);

	for (i = 0; i < c->n_akm_suites; i++) {
		switch (c->akm_suites[i]) {
		case WLAN_AKM_SUITE_PSK:
			break;
		case WLAN_AKM_SUITE_8021X:
			psk = false;
			break;
		default:
			/* SAE (WPA3), FT, OWE... are not in this firmware */
			return -EOPNOTSUPP;
		}
	}

	if (c->wpa_versions & (NL80211_WPA_VERSION_1 | NL80211_WPA_VERSION_2)) {
		if (c->wpa_versions & NL80211_WPA_VERSION_2)
			sec->ndisauthtype = psk ? Ndis802_11AuthModeWPA2PSK :
						  Ndis802_11AuthModeWPA2;
		else
			sec->ndisauthtype = psk ? Ndis802_11AuthModeWPAPSK :
						  Ndis802_11AuthModeWPA;
		sec->AuthAlgrthm = 2;	/* 802.1X / WPA */
		sec->PrivacyAlgrthm = r8712_cipher_to_privacy(pairwise);
		sec->XGrpPrivacy = r8712_cipher_to_privacy(c->cipher_group);
		switch (sec->PrivacyAlgrthm) {
		case _TKIP_:
			sec->ndisencryptstatus = Ndis802_11Encryption2Enabled;
			break;
		case _AES_:
			sec->ndisencryptstatus = Ndis802_11Encryption3Enabled;
			break;
		default:
			return -EOPNOTSUPP;
		}
		return 0;
	}

	if (pairwise == WLAN_CIPHER_SUITE_WEP40 ||
	    pairwise == WLAN_CIPHER_SUITE_WEP104 || sme->key_len) {
		sec->ndisencryptstatus = Ndis802_11Encryption1Enabled;
		switch (sme->auth_type) {
		case NL80211_AUTHTYPE_SHARED_KEY:
			sec->AuthAlgrthm = 1;
			sec->ndisauthtype = Ndis802_11AuthModeShared;
			break;
		case NL80211_AUTHTYPE_AUTOMATIC:
			sec->AuthAlgrthm = 3;
			sec->ndisauthtype = Ndis802_11AuthModeAutoSwitch;
			break;
		default:
			sec->AuthAlgrthm = 0;
			sec->ndisauthtype = Ndis802_11AuthModeOpen;
			break;
		}
		sec->PrivacyAlgrthm = r8712_cipher_to_privacy(pairwise ?
							pairwise : c->cipher_group);
		sec->XGrpPrivacy = sec->PrivacyAlgrthm;
		/* the default key (needed for shared key auth) */
		if (sme->key_len)
			return r8712_set_wep_key(adapter, sme->key_idx,
						 sme->key, sme->key_len);
		return 0;
	}

	/* open network, maybe WPS provisioning */
	if (sme->ie && sme->ie_len) {
		const u8 *wps = cfg80211_find_vendor_ie(WLAN_OUI_MICROSOFT,
						WLAN_OUI_TYPE_MICROSOFT_WPS,
						sme->ie, sme->ie_len);
		if (wps && wps[1] + 2 <= (int)sizeof(sec->wps_ie)) {
			memcpy(sec->wps_ie, wps, wps[1] + 2);
			sec->wps_ie_len = wps[1] + 2;
			sec->wps_phase = true;
		}
	}
	return 0;
}

static int r8712_cfg_connect(struct wiphy *wiphy, struct net_device *ndev,
			     struct cfg80211_connect_params *sme)
{
	struct r8712_cfg80211 *cfg = wiphy_to_cfg(wiphy);
	struct _adapter *adapter = cfg->adapter;
	struct mlme_priv *pmlmepriv = &adapter->mlmepriv;
	struct ndis_802_11_ssid ssid;
	unsigned long flags;
	int ret, i;

	if (!adapter->bup || !adapter->hw_init_completed)
		return -ENETDOWN;
	if (!sme->ssid || !sme->ssid_len ||
	    sme->ssid_len > IEEE80211_MAX_SSID_LEN)
		return -EINVAL;

	/* the firmware cannot join while a site survey is running */
	for (i = 0; i < 100 && check_fwstate(pmlmepriv, _FW_UNDER_SURVEY |
					      _FW_UNDER_LINKING); i++)
		msleep(30);
	if (check_fwstate(pmlmepriv, _FW_UNDER_SURVEY | _FW_UNDER_LINKING))
		return -EBUSY;

	if (check_fwstate(pmlmepriv, _FW_LINKED)) {
		spin_lock_irqsave(&cfg->lock, flags);
		cfg->state = R8712_CFG_IDLE;
		spin_unlock_irqrestore(&cfg->lock, flags);
		r8712_set_802_11_disassociate(adapter);
	}

	ret = r8712_cfg_set_crypto(adapter, sme);
	if (ret)
		return ret;

	memset(&ssid, 0, sizeof(ssid));
	ssid.SsidLength = sme->ssid_len;
	memcpy(ssid.Ssid, sme->ssid, sme->ssid_len);

	/* s1. infrastructure mode, s2. authentication mode, s3. join */
	r8712_set_802_11_infrastructure_mode(adapter, Ndis802_11Infrastructure);
	if (!r8712_set_802_11_authentication_mode(adapter,
			adapter->securitypriv.ndisauthtype))
		return -EIO;

	spin_lock_irqsave(&cfg->lock, flags);
	cfg->state = R8712_CFG_CONNECTING;
	if (sme->bssid)
		ether_addr_copy(cfg->bssid, sme->bssid);
	else
		eth_zero_addr(cfg->bssid);
	spin_unlock_irqrestore(&cfg->lock, flags);

	if (sme->bssid && is_valid_ether_addr(sme->bssid)) {
		unsigned long irql;

		/* used by do_join() if it has to survey for the BSS first */
		spin_lock_irqsave(&pmlmepriv->lock, irql);
		memcpy(&pmlmepriv->assoc_ssid, &ssid, sizeof(ssid));
		spin_unlock_irqrestore(&pmlmepriv->lock, irql);
		if (!r8712_set_802_11_bssid(adapter, (u8 *)sme->bssid)) {
			ret = -EIO;
			goto fail;
		}
	} else {
		r8712_set_802_11_ssid(adapter, &ssid);
	}

	schedule_delayed_work(&cfg->connect_timeout,
			      msecs_to_jiffies(MAX_JOIN_TIMEOUT + 9000));
	return 0;

fail:
	spin_lock_irqsave(&cfg->lock, flags);
	cfg->state = R8712_CFG_IDLE;
	spin_unlock_irqrestore(&cfg->lock, flags);
	return ret;
}

static int r8712_cfg_disconnect(struct wiphy *wiphy, struct net_device *ndev,
				u16 reason_code)
{
	struct r8712_cfg80211 *cfg = wiphy_to_cfg(wiphy);
	struct _adapter *adapter = cfg->adapter;
	enum r8712_cfg_state old;
	unsigned long flags;

	r8712_cancel_connect_timeout(cfg);
	spin_lock_irqsave(&cfg->lock, flags);
	old = cfg->state;
	cfg->state = R8712_CFG_IDLE;
	spin_unlock_irqrestore(&cfg->lock, flags);

	r8712_set_802_11_disassociate(adapter);
	r8712_reset_security(adapter);

	/*
	 * While connecting, cfg80211 cleans up by itself; a late join
	 * success from the firmware is undone by disassoc_work.
	 */
	if (old == R8712_CFG_CONNECTED)
		cfg80211_disconnected(ndev, reason_code, NULL, 0, true,
				      GFP_KERNEL);
	return 0;
}

static int r8712_cfg_add_key(struct wiphy *wiphy, R8712_KEY_DEV,
			     int link_id, u8 key_index, bool pairwise,
			     const u8 *mac_addr, struct key_params *params)
{
	struct _adapter *adapter = wiphy_to_adapter(wiphy);
	struct security_priv *sec = &adapter->securitypriv;
	struct mlme_priv *pmlmepriv = &adapter->mlmepriv;
	struct sta_info *psta;
	u32 alg = r8712_cipher_to_privacy(params->cipher);
	int klen = min_t(int, params->key_len, 16);

	if (alg == _NO_PRIVACY_)
		return -EOPNOTSUPP;

	/* static WEP */
	if (alg == _WEP40_ || alg == _WEP104_) {
		if (sec->AuthAlgrthm == 2)
			return -EOPNOTSUPP;	/* dynamic WEP not supported */
		sec->ndisencryptstatus = Ndis802_11Encryption1Enabled;
		return r8712_set_wep_key(adapter, key_index, params->key,
					 params->key_len);
	}

	if (sec->AuthAlgrthm != 2 ||
	    !check_fwstate(pmlmepriv, WIFI_STATION_STATE))
		return -EINVAL;
	if (alg == _TKIP_ && params->key_len < 32)
		return -EINVAL;

	if (pairwise) {
		psta = r8712_get_stainfo(&adapter->stapriv,
					 get_bssid(pmlmepriv));
		if (!psta)
			return -ENOENT;
		psta->ieee8021x_blocked = false;
		psta->XPrivacy = alg;
		memcpy(psta->x_UncstKey.skey, params->key, klen);
		if (alg == _TKIP_) {
			memcpy(psta->tkiptxmickey.skey, &params->key[16], 8);
			memcpy(psta->tkiprxmickey.skey, &params->key[24], 8);
			sec->busetkipkey = false;
			mod_timer(&sec->tkip_timer,
				  jiffies + msecs_to_jiffies(50));
		}
		r8712_setstakey_cmd(adapter, (u8 *)psta, true);
	} else {
		/* the firmware keeps two group key slots, for idx 1 and 2 */
		if (key_index < 1 || key_index > 2)
			return -EOPNOTSUPP;
		sec->XGrpPrivacy = alg;
		memcpy(sec->XGrpKey[key_index - 1].skey, params->key, klen);
		if (alg == _TKIP_) {
			memcpy(sec->XGrptxmickey[key_index - 1].skey,
			       &params->key[16], 8);
			memcpy(sec->XGrprxmickey[key_index - 1].skey,
			       &params->key[24], 8);
		}
		sec->binstallGrpkey = true;
		sec->XGrpKeyid = key_index;
		if (r8712_set_key(adapter, sec, key_index))
			return -EIO;
		if (adapter->registrypriv.power_mgnt > PS_MODE_ACTIVE &&
		    adapter->registrypriv.power_mgnt !=
		    adapter->pwrctrlpriv.pwr_mode)
			mod_timer(&pmlmepriv->dhcp_timer,
				  jiffies + msecs_to_jiffies(60000));
	}

	psta = r8712_get_bcmc_stainfo(adapter);
	if (psta) {
		psta->ieee8021x_blocked = false;
		psta->XPrivacy = sec->PrivacyAlgrthm;
	}
	return 0;
}

static int r8712_cfg_del_key(struct wiphy *wiphy, R8712_KEY_DEV,
			     int link_id, u8 key_index, bool pairwise,
			     const u8 *mac_addr)
{
	/* keys are replaced on rekey and dropped by the firmware on leave */
	return 0;
}

static int r8712_cfg_set_default_key(struct wiphy *wiphy,
				     struct net_device *ndev, int link_id,
				     u8 key_index, bool unicast, bool multicast)
{
	struct _adapter *adapter = wiphy_to_adapter(wiphy);
	struct security_priv *sec = &adapter->securitypriv;

	if (sec->AuthAlgrthm == 2 || key_index >= WEP_KEYS)
		return 0;
	sec->PrivacyKeyIndex = key_index;
	switch (sec->DefKeylen[key_index]) {
	case 5:
		sec->PrivacyAlgrthm = _WEP40_;
		break;
	case 13:
		sec->PrivacyAlgrthm = _WEP104_;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int r8712_cfg_get_station(struct wiphy *wiphy, R8712_KEY_DEV,
				 const u8 *mac, struct station_info *sinfo)
{
	struct _adapter *adapter = wiphy_to_adapter(wiphy);
	struct mlme_priv *pmlmepriv = &adapter->mlmepriv;

	if (!check_fwstate(pmlmepriv, _FW_LINKED) ||
	    !ether_addr_equal(mac, get_bssid(pmlmepriv)))
		return -ENOENT;

	sinfo->filled |= BIT_ULL(NL80211_STA_INFO_SIGNAL) |
			 BIT_ULL(NL80211_STA_INFO_RX_PACKETS) |
			 BIT_ULL(NL80211_STA_INFO_TX_PACKETS) |
			 BIT_ULL(NL80211_STA_INFO_RX_BYTES) |
			 BIT_ULL(NL80211_STA_INFO_TX_BYTES);
	sinfo->signal = r8712_percent_to_mbm(adapter->recvpriv.signal) / 100;
	sinfo->rx_packets = adapter->recvpriv.rx_pkts;
	sinfo->tx_packets = adapter->xmitpriv.tx_pkts;
	sinfo->rx_bytes = adapter->recvpriv.rx_bytes;
	sinfo->tx_bytes = adapter->xmitpriv.tx_bytes;
	return 0;
}

static int r8712_cfg_set_wiphy_params(struct wiphy *wiphy, R8712_RADIO_IDX
				      u32 changed)
{
	/* RTS/fragmentation thresholds are managed by the firmware */
	return 0;
}

static int r8712_cfg_set_power_mgmt(struct wiphy *wiphy,
				    struct net_device *ndev,
				    bool enabled, int timeout)
{
	/* power saving is configured with the power_mgnt module parameter */
	return 0;
}

static const struct cfg80211_ops r8712_cfg80211_ops = {
	.change_virtual_intf	= r8712_cfg_change_iface,
	.scan			= r8712_cfg_scan,
	.abort_scan		= r8712_cfg_abort_scan,
	.connect		= r8712_cfg_connect,
	.disconnect		= r8712_cfg_disconnect,
	.add_key		= r8712_cfg_add_key,
	.del_key		= r8712_cfg_del_key,
	.set_default_key	= r8712_cfg_set_default_key,
	.get_station		= r8712_cfg_get_station,
	.set_wiphy_params	= r8712_cfg_set_wiphy_params,
	.set_power_mgmt		= r8712_cfg_set_power_mgmt,
};

/* ---- events from the driver core ------------------------------------- */

void r8712_cfg80211_scan_done(struct _adapter *adapter, bool aborted)
{
	struct r8712_cfg80211 *cfg = adapter->cfg;
	struct cfg80211_scan_request *req;
	struct cfg80211_scan_info info = { .aborted = aborted };
	unsigned long flags;

	if (!cfg || !cfg->registered)
		return;

	/* results of every survey are useful, requested or not */
	if (!aborted)
		r8712_inform_scan_results(adapter);

	spin_lock_irqsave(&cfg->lock, flags);
	req = cfg->scan_req;
	cfg->scan_req = NULL;
	spin_unlock_irqrestore(&cfg->lock, flags);

	if (req)
		cfg80211_scan_done(req, &info);
}

void r8712_cfg80211_indicate_connect(struct _adapter *adapter)
{
	struct r8712_cfg80211 *cfg = adapter->cfg;
	struct wlan_bssid_ex *cur = &adapter->mlmepriv.cur_network.network;
	struct wlan_bssid_ex *sent = &adapter->securitypriv.sec_bss;
	const u8 *req_ie = NULL;
	size_t req_ie_len = 0;
	unsigned long flags;
	bool report;

	if (!cfg || !cfg->registered)
		return;

	spin_lock_irqsave(&cfg->lock, flags);
	report = cfg->state == R8712_CFG_CONNECTING;
	if (report)
		cfg->state = R8712_CFG_CONNECTED;
	ether_addr_copy(cfg->bssid, cur->MacAddress);
	spin_unlock_irqrestore(&cfg->lock, flags);

	if (!report) {
		/* nobody asked for this link (connect was cancelled) */
		netdev_dbg(adapter->pnetdev,
			   "r8712u: leaving unrequested association\n");
		schedule_work(&cfg->disassoc_work);
		return;
	}
	cancel_delayed_work(&cfg->connect_timeout);

	/* what limits throughput: the link mode and the USB speed */
	netdev_info(adapter->pnetdev,
		    "r8712u: connected to %pM, channel %u, %s, USB %s\n",
		    cur->MacAddress, cur->Configuration.DSConfig,
		    adapter->mlmepriv.htpriv.ht_option ? "802.11n (HT)" :
							 "802.11b/g only",
		    usb_speed_string(adapter->dvobjpriv.pusbdev->speed));
	if (adapter->dvobjpriv.pusbdev->speed != USB_SPEED_HIGH)
		netdev_warn(adapter->pnetdev,
			    "r8712u: USB full speed limits throughput to a few Mbit/s\n");

	/* cfg80211 needs the BSS in its table to accept the connection */
	r8712_inform_bss(cfg->wiphy, cur);

	/*
	 * The driver builds the WPA/RSN IE of the association request itself
	 * (r8712_restruct_sec_ie). The supplicant must use that very IE in
	 * the 4-way handshake, so report what was really sent.
	 */
	if (sent->IELength > 12 && sent->IELength <= MAX_IE_SZ) {
		req_ie = &sent->IEs[12];
		req_ie_len = sent->IELength - 12;
	}

	cfg80211_connect_result(adapter->pnetdev, cur->MacAddress,
				req_ie, req_ie_len, NULL, 0,
				WLAN_STATUS_SUCCESS, GFP_ATOMIC);
}

void r8712_cfg80211_indicate_disconnect(struct _adapter *adapter)
{
	struct r8712_cfg80211 *cfg = adapter->cfg;
	enum r8712_cfg_state old;
	unsigned long flags;
	u8 bssid[ETH_ALEN];

	if (!cfg || !cfg->registered)
		return;

	spin_lock_irqsave(&cfg->lock, flags);
	old = cfg->state;
	cfg->state = R8712_CFG_IDLE;
	ether_addr_copy(bssid, cfg->bssid);
	spin_unlock_irqrestore(&cfg->lock, flags);

	if (old == R8712_CFG_CONNECTING) {
		cancel_delayed_work(&cfg->connect_timeout);
		cfg80211_connect_result(adapter->pnetdev,
					is_zero_ether_addr(bssid) ? NULL : bssid,
					NULL, 0, NULL, 0,
					WLAN_STATUS_UNSPECIFIED_FAILURE,
					GFP_ATOMIC);
	} else if (old == R8712_CFG_CONNECTED) {
		cfg80211_disconnected(adapter->pnetdev, WLAN_REASON_UNSPECIFIED,
				      NULL, 0, false, GFP_ATOMIC);
	}
}

void r8712_cfg80211_join_failed(struct _adapter *adapter)
{
	struct r8712_cfg80211 *cfg = adapter->cfg;

	if (cfg && cfg->registered && cfg->state == R8712_CFG_CONNECTING)
		r8712_cfg80211_indicate_disconnect(adapter);
}

void r8712_cfg80211_mic_failure(struct _adapter *adapter, bool group)
{
	if (!adapter->cfg || !adapter->cfg->registered)
		return;
	cfg80211_michael_mic_failure(adapter->pnetdev,
				     adapter->mlmepriv.assoc_bssid,
				     group ? NL80211_KEYTYPE_GROUP :
					     NL80211_KEYTYPE_PAIRWISE,
				     -1, NULL, GFP_ATOMIC);
}

static void r8712_connect_timeout_work(struct work_struct *work)
{
	struct r8712_cfg80211 *cfg = container_of(to_delayed_work(work),
						  struct r8712_cfg80211,
						  connect_timeout);

	if (cfg->state != R8712_CFG_CONNECTING)
		return;
	netdev_info(cfg->adapter->pnetdev,
		    "r8712u: no answer from firmware, connect timed out\n");
	r8712_cfg80211_indicate_disconnect(cfg->adapter);
}

static void r8712_disassoc_work(struct work_struct *work)
{
	struct r8712_cfg80211 *cfg = container_of(work, struct r8712_cfg80211,
						  disassoc_work);

	if (cfg->registered && cfg->state == R8712_CFG_IDLE)
		r8712_set_802_11_disassociate(cfg->adapter);
}

/* ---- setup / teardown -------------------------------------------------- */

static void r8712_setup_band(struct r8712_cfg80211 *cfg,
			     struct _adapter *adapter)
{
	struct ieee80211_supported_band *band = &cfg->band;
	int i;

	for (i = 0; i < R8712_NUM_CHANNELS; i++) {
		struct ieee80211_channel *ch = &cfg->channels[i];

		ch->band = NL80211_BAND_2GHZ;
		ch->hw_value = i + 1;
		ch->center_freq = ieee80211_channel_to_frequency(i + 1,
							NL80211_BAND_2GHZ);
		ch->max_power = 20;
		if (i == 13)	/* channel 14: Japan, 802.11b only */
			ch->flags = IEEE80211_CHAN_NO_OFDM;
	}
	memcpy(cfg->rates, r8712_rates, sizeof(cfg->rates));

	band->band = NL80211_BAND_2GHZ;
	band->channels = cfg->channels;
	band->n_channels = R8712_NUM_CHANNELS;
	band->bitrates = cfg->rates;
	band->n_bitrates = R8712_NUM_RATES;

	if (adapter->registrypriv.ht_enable) {
		struct ieee80211_sta_ht_cap *ht = &band->ht_cap;

		ht->ht_supported = true;
		ht->cap = IEEE80211_HT_CAP_SUP_WIDTH_20_40 |
			  IEEE80211_HT_CAP_SGI_20 | IEEE80211_HT_CAP_SGI_40 |
			  IEEE80211_HT_CAP_DSSSCCK40;
		ht->ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K;
		ht->ampdu_density = IEEE80211_HT_MPDU_DENSITY_16;
		ht->mcs.rx_mask[0] = 0xff;
		if (adapter->registrypriv.rf_config != RTL8712_RF_1T1R)
			ht->mcs.rx_mask[1] = 0xff;
		ht->mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
	}
}

int r8712_cfg80211_init(struct _adapter *adapter, struct device *dev)
{
	struct r8712_cfg80211 *cfg;
	struct wiphy *wiphy;
	int ret;

	cfg = kzalloc(sizeof(*cfg), GFP_KERNEL);
	if (!cfg)
		return -ENOMEM;

	wiphy = wiphy_new(&r8712_cfg80211_ops, sizeof(struct r8712_cfg80211 *));
	if (!wiphy) {
		kfree(cfg);
		return -ENOMEM;
	}
	*(struct r8712_cfg80211 **)wiphy_priv(wiphy) = cfg;

	cfg->wiphy = wiphy;
	cfg->adapter = adapter;
	spin_lock_init(&cfg->lock);
	INIT_DELAYED_WORK(&cfg->connect_timeout, r8712_connect_timeout_work);
	INIT_WORK(&cfg->disassoc_work, r8712_disassoc_work);
	r8712_setup_band(cfg, adapter);

	set_wiphy_dev(wiphy, dev);
	memcpy(wiphy->perm_addr, adapter->pnetdev->dev_addr, ETH_ALEN);
	wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION);
	wiphy->bands[NL80211_BAND_2GHZ] = &cfg->band;
	wiphy->signal_type = CFG80211_SIGNAL_TYPE_MBM;
	wiphy->cipher_suites = r8712_cipher_suites;
	wiphy->n_cipher_suites = ARRAY_SIZE(r8712_cipher_suites);
	wiphy->max_scan_ssids = 1;
	wiphy->max_scan_ie_len = 0;
	wiphy->flags &= ~WIPHY_FLAG_PS_ON_BY_DEFAULT;

	ret = wiphy_register(wiphy);
	if (ret) {
		dev_err(dev, "r8712u: wiphy_register failed (%d)\n", ret);
		wiphy_free(wiphy);
		kfree(cfg);
		return ret;
	}

	cfg->wdev.wiphy = wiphy;
	cfg->wdev.netdev = adapter->pnetdev;
	cfg->wdev.iftype = NL80211_IFTYPE_STATION;
	adapter->pnetdev->ieee80211_ptr = &cfg->wdev;
	cfg->registered = true;
	adapter->cfg = cfg;
	return 0;
}

/* call after unregister_netdev() */
void r8712_cfg80211_deinit(struct _adapter *adapter)
{
	struct r8712_cfg80211 *cfg = adapter->cfg;

	if (!cfg)
		return;
	cfg->registered = false;
	cancel_delayed_work_sync(&cfg->connect_timeout);
	cancel_work_sync(&cfg->disassoc_work);
	wiphy_unregister(cfg->wiphy);
}

/* call after free_netdev() has been decided on; frees the wiphy */
void r8712_cfg80211_free(struct r8712_cfg80211 *cfg)
{
	if (!cfg)
		return;
	wiphy_free(cfg->wiphy);
	kfree(cfg);
}
