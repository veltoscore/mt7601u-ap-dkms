// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2014 Felix Fietkau <nbd@openwrt.org>
 * Copyright (C) 2015 Jakub Kicinski <kubakici@wp.pl>
 */

#include "mt7601u.h"
#include "mac.h"
#include <linux/etherdevice.h>

static int mt7601u_start(struct ieee80211_hw *hw)
{
	struct mt7601u_dev *dev = hw->priv;
	int ret;

	mutex_lock(&dev->mutex);

	ret = mt7601u_mac_start(dev);
	if (ret)
		goto out;

	mt7601u_mac_survey_start(dev);

	ieee80211_queue_delayed_work(dev->hw, &dev->mac_work,
				     MT_CALIBRATE_INTERVAL);
	ieee80211_queue_delayed_work(dev->hw, &dev->cal_work,
				     MT_CALIBRATE_INTERVAL);
out:
	mutex_unlock(&dev->mutex);
	return ret;
}

static void mt7601u_stop(struct ieee80211_hw *hw, bool suspend)
{
	struct mt7601u_dev *dev = hw->priv;

	mutex_lock(&dev->mutex);
	dev->beacon_mask = 0;
	dev->ap_count = 0;
	dev->vif_mask = 0;
	dev->pre_tbtt_paused = true;
	WRITE_ONCE(dev->ap_mode, false);
	mutex_unlock(&dev->mutex);

	mt7601u_stop_pre_tbtt_timer(dev);

	mutex_lock(&dev->mutex);
	dev->pre_tbtt_paused = false;

	cancel_delayed_work_sync(&dev->cal_work);
	cancel_delayed_work_sync(&dev->mac_work);
	mt7601u_mac_survey_stop(dev);
	mt7601u_mac_stop(dev);

	mutex_unlock(&dev->mutex);
}

static int mt7601u_add_interface(struct ieee80211_hw *hw,
				 struct ieee80211_vif *vif)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_vif *mvif = (struct mt76_vif *) vif->drv_priv;
	unsigned int idx = 0;
	unsigned int wcid;

	mutex_lock(&dev->mutex);

	/* Allow changing primary HW address when adding the first VIF */
	if (!dev->vif_mask &&
	    (((vif->addr[0] ^ dev->macaddr[0]) & ~GENMASK(4, 1)) ||
	     memcmp(vif->addr + 1, dev->macaddr + 1, ETH_ALEN - 1)))
		mt7601u_set_macaddr(dev, vif->addr);

	if (vif->addr[0] & BIT(1))
		idx = 1 + (((dev->macaddr[0] ^ vif->addr[0]) >> 2) & 7);

	/* AP-Client mode: BSS 0..7 for AP, BSS 8..15 for STA */
	if (vif->type == NL80211_IFTYPE_STATION) {
		if (idx > 7 || (dev->vif_mask & BIT(idx + 8))) {
			u8 sta_mask = dev->vif_mask >> 8;

			if (sta_mask == 0xff) {
				mutex_unlock(&dev->mutex);
				return -EBUSY;
			}
			idx = ffz(sta_mask);
		}
		idx += 8;
	} else if (idx > 7 || (dev->vif_mask & BIT(idx))) {
		mutex_unlock(&dev->mutex);
		return -EBUSY;
	}

	wcid = GROUP_WCID(idx);
	if (dev->wcid_mask[wcid / BITS_PER_LONG] & BIT(wcid % BITS_PER_LONG)) {
		mutex_unlock(&dev->mutex);
		return -ENOSPC;
	}

	dev->vif_mask |= BIT(idx);
	dev->wcid_mask[wcid / BITS_PER_LONG] |= BIT(wcid % BITS_PER_LONG);
	mvif->idx = idx;
	mvif->group_wcid.idx = wcid;
	mvif->group_wcid.hw_key_idx = -1;

	if (vif->type == NL80211_IFTYPE_AP) {
		dev->ap_count++;
		WRITE_ONCE(dev->ap_mode, true);
		mutex_unlock(&dev->mutex);

		cancel_delayed_work_sync(&dev->cal_work);
		spin_lock_bh(&dev->con_mon_lock);
		eth_zero_addr(dev->ap_bssid);
		ewma_rssi_init(&dev->avg_rssi);
		spin_unlock_bh(&dev->con_mon_lock);
		mt7601u_agc_reset_ap(dev);
		if (!test_bit(MT7601U_STATE_REMOVED, &dev->state) &&
		    !test_bit(MT7601U_STATE_SCANNING, &dev->state))
			ieee80211_queue_delayed_work(dev->hw, &dev->cal_work,
						     MT_CALIBRATE_INTERVAL);
		return 0;
	}

	mutex_unlock(&dev->mutex);
	return 0;
}

static void mt7601u_remove_interface(struct ieee80211_hw *hw,
				     struct ieee80211_vif *vif)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_vif *mvif = (struct mt76_vif *) vif->drv_priv;
	static const u8 zero_bssid[ETH_ALEN] = {};
	unsigned int wcid = mvif->group_wcid.idx;
	bool stop_timer = false;

	mutex_lock(&dev->mutex);

	dev->vif_mask &= ~BIT(mvif->idx);

	if (vif->type == NL80211_IFTYPE_AP) {
		mt7601u_mac_set_beacon_enable(dev, vif, false);
		if (dev->ap_count)
			dev->ap_count--;
		if (!dev->ap_count)
			WRITE_ONCE(dev->ap_mode, false);
		if (!dev->beacon_mask)
			stop_timer = true;
	} else if (!test_bit(MT7601U_STATE_REMOVED, &dev->state)) {
		mt7601u_mac_set_bssid(dev, mvif->idx, zero_bssid);
	}

	dev->wcid_mask[wcid / BITS_PER_LONG] &= ~BIT(wcid % BITS_PER_LONG);
	mutex_unlock(&dev->mutex);

	if (stop_timer)
		mt7601u_stop_pre_tbtt_timer(dev);
}

static int mt7601u_config(struct ieee80211_hw *hw, int radio_idx, u32 changed)
{
	struct mt7601u_dev *dev = hw->priv;
	bool resume_tbtt = false;
	int ret = 0;

	if (changed & IEEE80211_CONF_CHANGE_CHANNEL) {
		mutex_lock(&dev->mutex);
		dev->pre_tbtt_paused = true;
		resume_tbtt = !!dev->beacon_mask;
		mutex_unlock(&dev->mutex);

		mt7601u_stop_pre_tbtt_timer(dev);
	}

	mutex_lock(&dev->mutex);

	if (changed & IEEE80211_CONF_CHANGE_CHANNEL) {
		bool offchannel = !!(hw->conf.flags &
				     IEEE80211_CONF_OFFCHANNEL);

		if (dev->beacon_mask &&
		    !test_bit(MT7601U_STATE_REMOVED, &dev->state))
			mt7601u_wr(dev, MT_BCN_BYPASS_MASK, 0xffff);

		ieee80211_stop_queues(hw);
		mt7601u_mac_survey_pause(dev);
		ret = mt7601u_phy_set_channel(dev, &hw->conf.chandef);
		if (!ret)
			mt7601u_mac_survey_resume(dev, hw->conf.chandef.chan,
						  offchannel);
		ieee80211_wake_queues(hw);

		dev->pre_tbtt_paused = false;
		if (!ret && resume_tbtt && dev->beacon_mask &&
		    !test_bit(MT7601U_STATE_SCANNING, &dev->state))
			queue_work(system_highpri_wq, &dev->pre_tbtt_work);
	}

	if (changed & IEEE80211_CONF_CHANGE_POWER)
		mt7601u_phy_set_txpower(dev, hw->conf.power_level);

	mutex_unlock(&dev->mutex);

	return ret;
}

static void
mt76_configure_filter(struct ieee80211_hw *hw, unsigned int changed_flags,
		      unsigned int *total_flags, u64 multicast)
{
	struct mt7601u_dev *dev = hw->priv;
	u32 flags = 0;

#define MT76_FILTER(_flag, _hw) do { \
		flags |= *total_flags & FIF_##_flag;			\
		dev->rxfilter &= ~(_hw);				\
		dev->rxfilter |= !(flags & FIF_##_flag) * (_hw);	\
	} while (0)

	mutex_lock(&dev->mutex);

	dev->rxfilter &= ~MT_RX_FILTR_CFG_OTHER_BSS;

	MT76_FILTER(OTHER_BSS, MT_RX_FILTR_CFG_PROMISC);
	MT76_FILTER(FCSFAIL, MT_RX_FILTR_CFG_CRC_ERR);
	MT76_FILTER(PLCPFAIL, MT_RX_FILTR_CFG_PHY_ERR);
	MT76_FILTER(CONTROL, MT_RX_FILTR_CFG_ACK |
			     MT_RX_FILTR_CFG_CTS |
			     MT_RX_FILTR_CFG_CFEND |
			     MT_RX_FILTR_CFG_CFACK |
			     MT_RX_FILTR_CFG_BA |
			     MT_RX_FILTR_CFG_CTRL_RSV);
	MT76_FILTER(PSPOLL, MT_RX_FILTR_CFG_PSPOLL);

	*total_flags = flags;
	mt76_wr(dev, MT_RX_FILTR_CFG, dev->rxfilter);

	mutex_unlock(&dev->mutex);
}

static void
mt7601u_bss_info_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			 struct ieee80211_bss_conf *info, u64 changed)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_vif *mvif = (struct mt76_vif *)vif->drv_priv;
	bool stop_timer = false;

	mutex_lock(&dev->mutex);

	if (changed & BSS_CHANGED_ASSOC && vif->type != NL80211_IFTYPE_AP)
		mt7601u_phy_con_cal_onoff(dev, info);

	if (changed & BSS_CHANGED_BSSID) {
		if (vif->type != NL80211_IFTYPE_AP) {
			mt7601u_mac_set_bssid(dev, mvif->idx, info->bssid);

			if (is_zero_ether_addr(info->bssid) &&
			    !dev->beacon_mask)
				mt7601u_mac_config_tsf(dev, false, false, 0);
		}
	}

	if (changed & BSS_CHANGED_BASIC_RATES) {
		mt7601u_wr(dev, MT_LEGACY_BASIC_RATE, info->basic_rates);
		mt7601u_wr(dev, MT_HT_FBK_CFG0, 0x65432100);
		mt7601u_wr(dev, MT_HT_FBK_CFG1, 0xedcba980);
		mt7601u_wr(dev, MT_LG_FBK_CFG0, 0xedcba988);
		mt7601u_wr(dev, MT_LG_FBK_CFG1, 0x00002100);
	}

	if (changed & BSS_CHANGED_BEACON_INT && info->beacon_int > 0) {
		int interval = min_t(int, info->beacon_int,
				     FIELD_MAX(MT_BEACON_TIME_CFG_INTVAL) >> 4);

		dev->beacon_int = interval;
		if (vif->type == NL80211_IFTYPE_AP) {
			if (!(changed & BSS_CHANGED_BEACON_ENABLED) &&
			    dev->beacon_mask) {
				u32 iv = FIELD_PREP(MT_BEACON_TIME_CFG_INTVAL,
						    interval << 4);
				u32 val = mt7601u_rr(dev, MT_BEACON_TIME_CFG);

				if (val != ~0U) {
					val &= ~MT_BEACON_TIME_CFG_INTVAL;
					mt7601u_wr(dev, MT_BEACON_TIME_CFG,
						   val | iv);
				}
			}
		} else if (!dev->beacon_mask && info->bssid &&
			   !is_zero_ether_addr(info->bssid)) {
			mt7601u_mac_config_tsf(dev, true, false, interval);
		}
	}

	if (vif->type == NL80211_IFTYPE_AP &&
	    (changed & BSS_CHANGED_BEACON_ENABLED)) {
		mt7601u_mac_set_beacon_enable(dev, vif, info->enable_beacon);
		if (!dev->beacon_mask)
			stop_timer = true;
	}

	if (changed & BSS_CHANGED_HT || changed & BSS_CHANGED_ERP_CTS_PROT)
		mt7601u_mac_set_protection(dev, info->use_cts_prot,
					   info->ht_operation_mode);

	if (changed & BSS_CHANGED_ERP_PREAMBLE)
		mt7601u_mac_set_short_preamble(dev, info->use_short_preamble);

	if (changed & BSS_CHANGED_ERP_SLOT) {
		int slottime = info->use_short_slot ? 9 : 20;

		mt76_rmw_field(dev, MT_BKOFF_SLOT_CFG,
			       MT_BKOFF_SLOT_CFG_SLOTTIME, slottime);
	}

	if (changed & BSS_CHANGED_ASSOC && vif->type != NL80211_IFTYPE_AP)
		mt7601u_phy_recalibrate_after_assoc(dev);

	mutex_unlock(&dev->mutex);

	if (stop_timer)
		mt7601u_stop_pre_tbtt_timer(dev);
}

static int
mt76_wcid_alloc(struct mt7601u_dev *dev)
{
	int i, idx = 0;

	for (i = 0; i < ARRAY_SIZE(dev->wcid_mask); i++) {
		idx = ffs(~dev->wcid_mask[i]);
		if (!idx)
			continue;

		idx--;
		dev->wcid_mask[i] |= BIT(idx);
		break;
	}

	idx = i * BITS_PER_LONG + idx;
	if (idx > 110)
		return -1;

	return idx;
}

static int
mt7601u_sta_add(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		struct ieee80211_sta *sta)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_sta *msta = (struct mt76_sta *) sta->drv_priv;
	struct mt76_vif *mvif = (struct mt76_vif *) vif->drv_priv;
	int ret = 0;
	int idx = 0;

	mutex_lock(&dev->mutex);

	idx = mt76_wcid_alloc(dev);
	if (idx < 0) {
		ret = -ENOSPC;
		goto out;
	}

	msta->wcid.idx = idx;
	msta->wcid.hw_key_idx = -1;
	mt7601u_mac_wcid_setup(dev, idx, mvif->idx, sta->addr);
	mt76_clear(dev, MT_WCID_DROP(idx), MT_WCID_DROP_MASK(idx));
	rcu_assign_pointer(dev->wcid[idx], &msta->wcid);
	mt7601u_mac_set_ampdu_factor(dev);

out:
	mutex_unlock(&dev->mutex);

	return ret;
}

static int
mt7601u_sta_remove(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		   struct ieee80211_sta *sta)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_sta *msta = (struct mt76_sta *) sta->drv_priv;
	int idx = msta->wcid.idx;

	mutex_lock(&dev->mutex);
	rcu_assign_pointer(dev->wcid[idx], NULL);
	mt76_set(dev, MT_WCID_DROP(idx), MT_WCID_DROP_MASK(idx));
	dev->wcid_mask[idx / BITS_PER_LONG] &= ~BIT(idx % BITS_PER_LONG);
	mt7601u_mac_wcid_setup(dev, idx, 0, NULL);
	mt7601u_mac_set_ampdu_factor(dev);
	mutex_unlock(&dev->mutex);

	return 0;
}

static void
mt7601u_sta_notify(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		   enum sta_notify_cmd cmd, struct ieee80211_sta *sta)
{
}

static void
mt7601u_sw_scan(struct ieee80211_hw *hw,
		struct ieee80211_vif *vif,
		const u8 *mac_addr)
{
	struct mt7601u_dev *dev = hw->priv;

	mt7601u_agc_save(dev);
	set_bit(MT7601U_STATE_SCANNING, &dev->state);
	mt7601u_stop_pre_tbtt_timer(dev);

	mutex_lock(&dev->mutex);
	if (dev->beacon_mask && !test_bit(MT7601U_STATE_REMOVED, &dev->state))
		mt7601u_wr(dev, MT_BCN_BYPASS_MASK, 0xffff);
	mutex_unlock(&dev->mutex);
}

static void
mt7601u_sw_scan_complete(struct ieee80211_hw *hw,
			 struct ieee80211_vif *vif)
{
	struct mt7601u_dev *dev = hw->priv;

	mt7601u_agc_restore(dev);
	clear_bit(MT7601U_STATE_SCANNING, &dev->state);

	mutex_lock(&dev->mutex);
	if (dev->beacon_mask)
		mt7601u_start_pre_tbtt_timer(dev);
	mutex_unlock(&dev->mutex);

	ieee80211_queue_delayed_work(dev->hw, &dev->cal_work,
				     MT_CALIBRATE_INTERVAL);
	if (dev->freq_cal.enabled)
		ieee80211_queue_delayed_work(dev->hw, &dev->freq_cal.work,
					     MT_FREQ_CAL_INIT_DELAY);
}

static int
mt7601u_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd,
		struct ieee80211_vif *vif, struct ieee80211_sta *sta,
		struct ieee80211_key_conf *key)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_vif *mvif = (struct mt76_vif *) vif->drv_priv;
	struct mt76_sta *msta = sta ? (struct mt76_sta *) sta->drv_priv : NULL;
	struct mt76_wcid *wcid = msta ? &msta->wcid : &mvif->group_wcid;
	u8 prev_key_idx = wcid->hw_key_idx;
	bool clear_wcid = false;
	int idx = key->keyidx;
	int ret;

	/*
	 * In USB AP mode, buffered bc/mc frames are placed directly in beacon
	 * SRAM slots and sent by the HW beacon engine, so they must already be
	 * encrypted by mac80211. Also avoid multi-VIF GTK offload quirks by
	 * using software crypto for non-pairwise keys.
	 */
	if (!(key->flags & IEEE80211_KEY_FLAG_PAIRWISE))
		return -EOPNOTSUPP;

	/* fall back to sw encryption for unsupported ciphers */
	switch (key->cipher) {
	case WLAN_CIPHER_SUITE_WEP40:
	case WLAN_CIPHER_SUITE_WEP104:
	case WLAN_CIPHER_SUITE_TKIP:
	case WLAN_CIPHER_SUITE_CCMP:
		break;
	default:
		return -EOPNOTSUPP;
	}

	if (cmd == SET_KEY) {
		key->hw_key_idx = wcid->idx;
		WRITE_ONCE(wcid->hw_key_idx, idx);
	} else {
		clear_wcid = (idx == wcid->hw_key_idx);
		key = NULL;
	}

	if (!msta) {
		if (key || clear_wcid) {
			ret = mt76_mac_wcid_set_key(dev, wcid->idx, key);
			if (ret) {
				if (cmd == SET_KEY)
					WRITE_ONCE(wcid->hw_key_idx,
						   prev_key_idx);
				return ret;
			}
		}

		ret = mt76_mac_shared_key_setup(dev, mvif->idx, idx, key);
		if (clear_wcid)
			WRITE_ONCE(wcid->hw_key_idx, 0xff);
		return ret;
	}

	ret = mt76_mac_wcid_set_key(dev, msta->wcid.idx, key);
	if (ret && cmd == SET_KEY)
		WRITE_ONCE(wcid->hw_key_idx, prev_key_idx);
	else if (clear_wcid)
		WRITE_ONCE(wcid->hw_key_idx, 0xff);

	return ret;
}

static int mt7601u_set_rts_threshold(struct ieee80211_hw *hw, int radio_idx,
				     u32 value)
{
	struct mt7601u_dev *dev = hw->priv;

	mt76_rmw_field(dev, MT_TX_RTS_CFG, MT_TX_RTS_CFG_THRESH, value);

	return 0;
}

static int
mt76_ampdu_action(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
		  struct ieee80211_ampdu_params *params)
{
	struct mt7601u_dev *dev = hw->priv;
	struct ieee80211_sta *sta = params->sta;
	enum ieee80211_ampdu_mlme_action action = params->action;
	u16 tid = params->tid;
	u16 ssn = params->ssn;
	struct mt76_sta *msta = (struct mt76_sta *) sta->drv_priv;

	WARN_ON(msta->wcid.idx > GROUP_WCID(0));

	switch (action) {
	case IEEE80211_AMPDU_RX_START:
		mt76_set(dev, MT_WCID_ADDR(msta->wcid.idx) + 4, BIT(16 + tid));
		break;
	case IEEE80211_AMPDU_RX_STOP:
		mt76_clear(dev, MT_WCID_ADDR(msta->wcid.idx) + 4,
			   BIT(16 + tid));
		break;
	case IEEE80211_AMPDU_TX_OPERATIONAL:
		ieee80211_send_bar(vif, sta->addr, tid, msta->agg_ssn[tid]);
		break;
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		break;
	case IEEE80211_AMPDU_TX_START:
		msta->agg_ssn[tid] = ssn << 4;
		return IEEE80211_AMPDU_TX_START_IMMEDIATE;
	case IEEE80211_AMPDU_TX_STOP_CONT:
		ieee80211_stop_tx_ba_cb_irqsafe(vif, sta->addr, tid);
		break;
	}

	return 0;
}

static void
mt76_sta_rate_tbl_update(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			 struct ieee80211_sta *sta)
{
	struct mt7601u_dev *dev = hw->priv;
	struct mt76_sta *msta = (struct mt76_sta *) sta->drv_priv;
	struct ieee80211_sta_rates *rates;
	struct ieee80211_tx_rate rate = {};

	rcu_read_lock();
	rates = rcu_dereference(sta->rates);

	if (!rates)
		goto out;

	rate.idx = rates->rate[0].idx;
	rate.flags = rates->rate[0].flags;
	mt76_mac_wcid_set_rate(dev, &msta->wcid, &rate);

out:
	rcu_read_unlock();
}

static int mt7601u_get_survey(struct ieee80211_hw *hw, int idx,
			      struct survey_info *survey)
{
	struct mt7601u_dev *dev = hw->priv;
	struct ieee80211_supported_band *sband = dev->sband_2g;
	struct ieee80211_channel *chan;
	struct mt7601u_channel_state *state;
	int chan_idx;

	if (!sband || idx < 0 || idx >= sband->n_channels)
		return -ENOENT;

	chan = &sband->channels[idx];
	chan_idx = chan->hw_value - 1;
	if (chan_idx < 0 || chan_idx >= ARRAY_SIZE(dev->survey))
		return -ENOENT;

	mutex_lock(&dev->survey_mutex);

	if (idx == 0)
		mt7601u_mac_update_survey_locked(dev);

	state = &dev->survey[chan_idx];

	memset(survey, 0, sizeof(*survey));
	survey->channel = chan;

	if (dev->survey_active && dev->survey_chan_idx == chan_idx &&
	    !dev->survey_offchannel)
		survey->filled |= SURVEY_INFO_IN_USE;

	if (state->time_us >= 1000) {
		survey->filled |= SURVEY_INFO_TIME | SURVEY_INFO_TIME_BUSY;
		survey->time = div_u64(state->time_us, 1000);
		survey->time_busy = div_u64(state->busy_us, 1000);
	}

	mutex_unlock(&dev->survey_mutex);

	return 0;
}

static int mt7601u_get_txpower(struct ieee80211_hw *hw,
			       struct ieee80211_vif *vif,
			       unsigned int link_id, int *dbm)
{
	struct mt7601u_dev *dev = hw->priv;

	*dbm = READ_ONCE(dev->txpower_dbm);

	return 0;
}

const struct ieee80211_ops mt7601u_ops = {
	.add_chanctx = ieee80211_emulate_add_chanctx,
	.remove_chanctx = ieee80211_emulate_remove_chanctx,
	.change_chanctx = ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx = ieee80211_emulate_switch_vif_chanctx,
	.tx = mt7601u_tx,
	.wake_tx_queue = ieee80211_handle_wake_tx_queue,
	.start = mt7601u_start,
	.stop = mt7601u_stop,
	.add_interface = mt7601u_add_interface,
	.remove_interface = mt7601u_remove_interface,
	.config = mt7601u_config,
	.configure_filter = mt76_configure_filter,
	.bss_info_changed = mt7601u_bss_info_changed,
	.sta_add = mt7601u_sta_add,
	.sta_remove = mt7601u_sta_remove,
	.sta_notify = mt7601u_sta_notify,
	.set_key = mt7601u_set_key,
	.conf_tx = mt7601u_conf_tx,
	.sw_scan_start = mt7601u_sw_scan,
	.sw_scan_complete = mt7601u_sw_scan_complete,
	.ampdu_action = mt76_ampdu_action,
	.sta_rate_tbl_update = mt76_sta_rate_tbl_update,
	.set_rts_threshold = mt7601u_set_rts_threshold,
	.get_survey = mt7601u_get_survey,
	.get_txpower = mt7601u_get_txpower,
};
