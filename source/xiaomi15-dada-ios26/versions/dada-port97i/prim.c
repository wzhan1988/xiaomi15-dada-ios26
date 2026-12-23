#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
#define __unused __attribute__((unused))
#define QMI_FLAG_RESP 2
#define QMI_FLAG_IND 4
#define QMI_UIM_GET_CARD_STATUS 47
#define QMI_FLAG_REQ 0
#define QRTR_LOCAL_PORT_UIM 0x4002
#define QMI_UIM_EVENT_REG               46U /* 0x002E: QMI_UIM_EVENT_REGISTRATION (UIM svc 11) */
#define QMI_UIM_STATUS_CHANGE_IND       0x0032U
#define QMI_UIM_CHANGE_PROV_SESS        0x0038U
#define QMI_UIM_EVENT_MASK_M2           0x00000011U /* bit0=CARD_STATUS | bit4=SLOT_STATUS */
#define QMI_UIM_SESS_TYPE_GW_PRI        0x00U

#define QMI_UIM_CARD_ABSENT             0U
#define QMI_UIM_CARD_PRESENT            1U
#define QMI_UIM_CARD_ERROR              2U

#define QMI_UIM_APP_UNKNOWN             0U
#define QMI_UIM_APP_SIM                 1U
#define QMI_UIM_APP_USIM                2U

#define QMI_UIM_APP_ST_UNKNOWN          0U
#define QMI_UIM_APP_ST_DETECTED         1U
#define QMI_UIM_APP_ST_PIN1_REQ         2U
#define QMI_UIM_APP_ST_PUK1_REQ         3U
#define QMI_UIM_APP_ST_PERSO            4U
#define QMI_UIM_APP_ST_BLOCKED          5U
#define QMI_UIM_APP_ST_ILLEGAL          6U
#define QMI_UIM_APP_ST_READY            7U

#define QMI_UIM_PIN_UNKNOWN             0U
#define QMI_UIM_PIN_NOT_VERIFIED        1U
#define QMI_UIM_PIN_VERIFIED            2U
#define QMI_UIM_PIN_DISABLED            3U
#define QMI_UIM_PIN_BLOCKED             4U
#define QMI_UIM_PIN_PERM_BLOCKED        5U

/* QMI NAS (svc 3) M2 message & enum constants (libqmi qmi-service-nas.json) */
#define QMI_NAS_IND_REGISTER            0x0003U
#define QMI_NAS_GET_SERVING_SYSTEM      0x0024U
#define QMI_NAS_SERVING_SYSTEM_IND      0x0024U
#define QMI_NAS_GET_SYS_INFO            0x004DU
#define QMI_NAS_SYS_INFO_IND            0x004EU
#define QMI_NAS_GET_SIG_INFO            0x004FU
#define QMI_NAS_SIG_INFO_IND            0x0051U

#define QMI_NAS_RAT_NONE                0x00U
#define QMI_NAS_RAT_GSM                 0x04U
#define QMI_NAS_RAT_UMTS                0x05U
#define QMI_NAS_RAT_LTE                 0x08U
#define QMI_NAS_RAT_TDSCDMA             0x0BU
#define QMI_NAS_RAT_NR5G                0x0CU

#define QMI_NAS_SRV_NO_SVC              0U
#define QMI_NAS_SRV_LIMITED             1U
#define QMI_NAS_SRV_AVAILABLE           2U

#define MPSS_M2_DEFAULT_NAS_POLL_S      5U
#define MPSS_M2_SIG_UNAVAIL             ((int16_t)-32768)

/* Strictly gated DMS operating-mode control (mode==6 && !bb_bridge && bb_dms_online==1 && efs_ready ONLY) */
#define QMI_DMS_SET_OP_MODE             46U /* 0x002E: QMI_DMS_SET_OPERATING_MODE */
#define QMI_DMS_OP_ONLINE               0U
#define QMI_DMS_OP_LPM                  1U
#define QMI_DMS_OP_PERSIST_LPM          5U

enum mpss_m2_dms_online_decision {
	M2_DMS_ON_ALLOW = 0,
	M2_DMS_ON_DENY_DISABLED,
	M2_DMS_ON_DENY_WRONG_MODE,
	M2_DMS_ON_DENY_BB_BRIDGE,
	M2_DMS_ON_DENY_NO_EFS,
	M2_DMS_ON_DENY_ALREADY_ATTEMPTED,
	M2_DMS_ON_DENY_WRONG_OP_MODE,
};

enum mpss_m2_prov_decision {
	M2_PROV_ALLOW = 0,
	M2_PROV_DENY_DISABLED,
	M2_PROV_DENY_ALREADY_ATTEMPTED,
	M2_PROV_DENY_NO_STATUS,
	M2_PROV_DENY_SLOT_INVALID,
	M2_PROV_DENY_SLOT_BUSY,
	M2_PROV_DENY_NO_CARD,
	M2_PROV_DENY_ALREADY_ASSIGNED,
	M2_PROV_DENY_NO_USIM,
	M2_PROV_DENY_NOT_DETECTED,
	M2_PROV_DENY_PIN_REQUIRED,
	M2_PROV_DENY_PIN_BLOCKED,
	M2_PROV_DENY_BAD_AID,
};

struct mpss_m2_uim_app_info {
	bool    present;
	uint8_t slot_idx;       /* 0-based */
	uint8_t app_idx;        /* 0-based */
	uint8_t app_type;
	uint8_t app_state;
	uint8_t perso_state;
	uint8_t pin1_state;
	uint8_t upin_state;
	uint8_t upin_replaces;
	uint8_t effective_pin;
	uint8_t aid_len;
	uint8_t aid[32];        /* internal only for 0x0038 REQ; NEVER logged */
};

struct mpss_m2_uim_card_status {
	bool     valid;
	bool     is_extended;
	uint8_t  num_cards;
	uint8_t  n_gw_roles;
	uint8_t  n_1x_roles;
	uint16_t idx_gw_pri;    /* 0xFFFF = unassigned; else (slot<<8)|app */
	uint16_t idx_gw_sec;
	uint16_t idx_1x_pri;
	uint16_t idx_1x_sec;
	int8_t   slot0_validity; /* -1=absent, 0=unknown, 1=valid, -2=malformed */
	int8_t   slot0_busy;     /* -1=absent, 0=not-busy, 1=busy, -2=malformed */
	uint8_t  slot0_card_state;
	uint8_t  slot0_upin_state;
	uint8_t  slot0_err_code;
	uint8_t  slot0_num_apps;
	struct mpss_m2_uim_app_info gw_pri_app;
	struct mpss_m2_uim_app_info slot0_first_usim;
	bool     pin_stop_flag;
};

struct mpss_m2_uim_state {
	bool     active;
	bool     prov_enabled;          /* true ONLY when boot-arg bb_uim_prov=1 */
	bool     event_reg_sent;
	bool     event_reg_ok;
	bool     prov_attempted;        /* one-shot per MPSS session; NEVER retried */
	bool     prov_resp_rx;
	int32_t  prov_res;
	int32_t  prov_err;
	uint16_t prov_txn;
	enum mpss_m2_prov_decision last_prov_decision;
	uint32_t status_rx_cnt;
	uint32_t ind_rx_cnt;
	struct mpss_m2_uim_card_status card;
};



static bool
m1_tlv_find(const uint8_t *tlvs, uint32_t tlv_len, uint8_t want, const uint8_t **val_out, uint16_t *len_out)
{
	uint32_t off = 0U;

	while (off + 3U <= tlv_len) {
		uint8_t t = tlvs[off];
		uint16_t l = (uint16_t)tlvs[off + 1U] | ((uint16_t)tlvs[off + 2U] << 8);
		if (off + 3U + (uint32_t)l > tlv_len) {
			break;
		}
		if (t == want) {
			*val_out = tlvs + off + 3U;
			*len_out = l;
			return true;
		}
		off += 3U + (uint32_t)l;
	}
	return false;
}

static bool
m1_tlv_put(uint8_t *buf, uint32_t cap, uint32_t *pos, uint8_t type, const void *val, uint16_t len)
{
	if (*pos > cap || (uint32_t)len + 3U > cap - *pos) {
		return false;
	}
	buf[*pos + 0U] = type;
	buf[*pos + 1U] = (uint8_t)(len & 0xFFU);
	buf[*pos + 2U] = (uint8_t)(len >> 8);
	if (len > 0U && val != NULL) {
		memcpy(buf + *pos + 3U, val, len);
	}
	*pos += 3U + (uint32_t)len;
	return true;
}
static bool
m2_validate_tlv_stream(const uint8_t *tlvs, uint32_t tlv_len, bool require_ok_res,
    uint16_t *res_out, uint16_t *err_out)
{
	uint32_t off = 0U;
	bool saw_res = false;
	uint16_t res = 0U, err = 0U;

	if (res_out != NULL) {
		*res_out = 0U;
	}
	if (err_out != NULL) {
		*err_out = 0U;
	}
	if (tlvs == NULL && tlv_len > 0U) {
		return false;
	}
	while (off + 3U <= tlv_len) {
		uint8_t t = tlvs[off];
		uint16_t l = (uint16_t)tlvs[off + 1U] | ((uint16_t)tlvs[off + 2U] << 8);
		if ((uint32_t)l > tlv_len - off - 3U) {
			return false;
		}
		if (t == 0x02U && require_ok_res) {
			if (saw_res || l != 4U) {
				return false;
			}
			saw_res = true;
			res = (uint16_t)tlvs[off + 3U] | ((uint16_t)tlvs[off + 4U] << 8);
			err = (uint16_t)tlvs[off + 5U] | ((uint16_t)tlvs[off + 6U] << 8);
		}
		off += 3U + (uint32_t)l;
	}
	if (off != tlv_len) {
		return false;
	}
	if (res_out != NULL) {
		*res_out = res;
	}
	if (err_out != NULL) {
		*err_out = err;
	}
	if (require_ok_res && (!saw_res || res != 0U)) {
		return false;
	}
	return true;
}

static uint16_t
m2_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/* ---- M2-1. QMI UIM legacy & extended GET_CARD_STATUS / STATUS_CHANGE_IND parser ---- */

struct m2_uim_layout {
	const uint8_t *cards;
	uint16_t       cards_len;
	uint8_t        num_cards;
	uint8_t        n_gw;
	uint8_t        n_1x;
	uint16_t       gw_pri;
	uint16_t       gw_sec;
	uint16_t       x1_pri;
	uint16_t       x1_sec;
};

static bool
m2_uim_parse_layout(const uint8_t *v, uint16_t len, bool extended, struct m2_uim_layout *out)
{
	uint32_t off = 0U;
	struct m2_uim_layout l;

	memset(&l, 0, sizeof(l));
	l.gw_pri = 0xFFFFU;
	l.gw_sec = 0xFFFFU;
	l.x1_pri = 0xFFFFU;
	l.x1_sec = 0xFFFFU;

	if (v == NULL || len < (extended ? 3U : 9U)) {
		return false;
	}
	if (extended) {
		l.n_gw = v[off++];
		if (l.n_gw > 5U || 2U * (uint32_t)l.n_gw >= (uint32_t)len - off) {
			return false;
		}
		if (l.n_gw >= 1U) {
			l.gw_pri = m2_le16(v + off);
		}
		if (l.n_gw >= 2U) {
			l.gw_sec = m2_le16(v + off + 2U);
		}
		off += 2U * (uint32_t)l.n_gw;

		l.n_1x = v[off++];
		if (l.n_1x > 5U || 2U * (uint32_t)l.n_1x >= (uint32_t)len - off) {
			return false;
		}
		if (l.n_1x >= 1U) {
			l.x1_pri = m2_le16(v + off);
		}
		if (l.n_1x >= 2U) {
			l.x1_sec = m2_le16(v + off + 2U);
		}
		off += 2U * (uint32_t)l.n_1x;
	} else {
		l.n_gw = 2U;
		l.n_1x = 2U;
		l.gw_pri = m2_le16(v + 0U);
		l.x1_pri = m2_le16(v + 2U);
		l.gw_sec = m2_le16(v + 4U);
		l.x1_sec = m2_le16(v + 6U);
		off = 8U;
	}

	l.num_cards = v[off++];
	if (l.num_cards > (extended ? 5U : 2U)) {
		return false;
	}
	l.cards = v + off;
	l.cards_len = (uint16_t)(len - off);

	/* Strict walk over every card and application record to verify exact length */
	for (uint8_t s = 0U; s < l.num_cards; s++) {
		if ((uint32_t)len - off < 6U) {
			return false;
		}
		uint8_t apps = v[off + 5U];
		if (apps > (extended ? 20U : 8U)) {
			return false;
		}
		off += 6U;
		for (uint8_t a = 0U; a < apps; a++) {
			if ((uint32_t)len - off < 14U) {
				return false;
			}
			uint8_t aid_len = v[off + 6U];
			if (aid_len > 32U || (uint32_t)len - off < 14U + (uint32_t)aid_len) {
				return false;
			}
			off += 14U + (uint32_t)aid_len;
		}
	}
	if (off != (uint32_t)len) {
		return false;
	}
	*out = l;
	return true;
}

static int8_t
m2_uim_parse_slot0_flag(const uint8_t *v, uint16_t len, uint8_t max_slots)
{
	if (v == NULL) {
		return -1; /* TLV absent */
	}
	if (len < 1U || v[0] > max_slots || (uint32_t)len != 1U + (uint32_t)v[0]) {
		return -2; /* malformed */
	}
	if (v[0] == 0U) {
		return -1; /* empty array */
	}
	if (v[1] > 1U) {
		return -2; /* out-of-range flag */
	}
	return (int8_t)v[1];
}

static uint8_t
m2_uim_effective_pin(uint8_t pin1, uint8_t upin, uint8_t upin_replaces)
{
	if (upin_replaces == 0U) {
		return pin1;
	}
	if (upin_replaces == 1U) {
		return upin;
	}
	return QMI_UIM_PIN_UNKNOWN;
}

static bool
mpss_m2_uim_parse_card_status(const uint8_t *tlvs, uint32_t tlv_len, bool is_ind,
    struct mpss_m2_uim_card_status *out)
{
	const uint8_t *leg_v = NULL, *ext_v = NULL, *val_v = NULL, *busy_v = NULL;
	uint16_t leg_l = 0U, ext_l = 0U, val_l = 0U, busy_l = 0U;
	struct m2_uim_layout leg, ext;
	const struct m2_uim_layout *use;
	bool leg_ok = false, ext_ok = false;

	memset(out, 0, sizeof(*out));
	out->idx_gw_pri = 0xFFFFU;
	out->idx_gw_sec = 0xFFFFU;
	out->idx_1x_pri = 0xFFFFU;
	out->idx_1x_sec = 0xFFFFU;
	out->slot0_validity = -1;
	out->slot0_busy = -1;

	if (!m2_validate_tlv_stream(tlvs, tlv_len, !is_ind, NULL, NULL)) {
		return false;
	}

	/* Check duplicate card status / aux TLVs in known range */
	{
		uint32_t off = 0U;
		uint8_t seen = 0U;
		while (off + 3U <= tlv_len) {
			uint8_t t = tlvs[off];
			uint16_t l = m2_le16(tlvs + off + 1U);
			if (t >= 0x10U && t <= 0x15U) {
				uint8_t bit = (uint8_t)(1U << (t - 0x10U));
				if ((seen & bit) != 0U) {
					return false;
				}
				seen |= bit;
			}
			off += 3U + (uint32_t)l;
		}
	}

	(void)m1_tlv_find(tlvs, tlv_len, 0x10U, &leg_v, &leg_l);
	/* Legacy Qualcomm UIM IDL shifts optional TLV IDs by 1 between RESP (0x2F) and IND (0x32) */
	(void)m1_tlv_find(tlvs, tlv_len, is_ind ? 0x12U : 0x13U, &ext_v, &ext_l);
	(void)m1_tlv_find(tlvs, tlv_len, is_ind ? 0x11U : 0x12U, &val_v, &val_l);
	if (!is_ind) {
		(void)m1_tlv_find(tlvs, tlv_len, 0x15U, &busy_v, &busy_l);
	}

	if (leg_v != NULL) {
		leg_ok = m2_uim_parse_layout(leg_v, leg_l, false, &leg);
		if (!leg_ok) {
			return false;
		}
	}
	if (ext_v != NULL) {
		ext_ok = m2_uim_parse_layout(ext_v, ext_l, true, &ext);
		if (!ext_ok) {
			return false;
		}
	}
	if (!leg_ok && !ext_ok) {
		return false;
	}
	/* If both legacy and extended TLVs are present, verify exact agreement */
	if (leg_ok && ext_ok) {
		if (leg.gw_pri != ext.gw_pri || leg.gw_sec != ext.gw_sec ||
		    leg.x1_pri != ext.x1_pri || leg.x1_sec != ext.x1_sec ||
		    leg.num_cards > ext.num_cards || leg.cards_len > ext.cards_len ||
		    memcmp(leg.cards, ext.cards, leg.cards_len) != 0) {
			return false;
		}
	}

	use = ext_ok ? &ext : &leg;
	out->valid = true;
	out->is_extended = ext_ok;
	out->num_cards = use->num_cards;
	out->n_gw_roles = use->n_gw;
	out->n_1x_roles = use->n_1x;
	out->idx_gw_pri = use->gw_pri;
	out->idx_gw_sec = use->gw_sec;
	out->idx_1x_pri = use->x1_pri;
	out->idx_1x_sec = use->x1_sec;
	out->slot0_validity = m2_uim_parse_slot0_flag(val_v, val_l, ext_ok ? 5U : 5U);
	out->slot0_busy = m2_uim_parse_slot0_flag(busy_v, busy_l, 5U);

	/* Extract slot 0 summary, GW primary app, and first USIM candidate on slot 0 */
	uint32_t off = 0U;
	for (uint8_t s = 0U; s < use->num_cards; s++) {
		uint8_t c_state = use->cards[off + 0U];
		uint8_t upin = use->cards[off + 1U];
		uint8_t c_err = use->cards[off + 4U];
		uint8_t n_apps = use->cards[off + 5U];
		off += 6U;

		if (s == 0U) {
			out->slot0_card_state = c_state;
			out->slot0_upin_state = upin;
			out->slot0_err_code = c_err;
			out->slot0_num_apps = n_apps;
		}
		for (uint8_t a = 0U; a < n_apps; a++) {
			uint8_t a_type = use->cards[off + 0U];
			uint8_t a_state = use->cards[off + 1U];
			uint8_t perso = use->cards[off + 2U];
			uint8_t aid_len = use->cards[off + 6U];
			uint8_t upin_rep = use->cards[off + 7U + aid_len];
			uint8_t pin1 = use->cards[off + 8U + aid_len];
			uint8_t eff_pin = m2_uim_effective_pin(pin1, upin, upin_rep);
			uint16_t idx = (uint16_t)(((uint16_t)s << 8) | a);

			struct mpss_m2_uim_app_info ai;
			memset(&ai, 0, sizeof(ai));
			ai.present = true;
			ai.slot_idx = s;
			ai.app_idx = a;
			ai.app_type = a_type;
			ai.app_state = a_state;
			ai.perso_state = perso;
			ai.pin1_state = pin1;
			ai.upin_state = upin;
			ai.upin_replaces = upin_rep;
			ai.effective_pin = eff_pin;
			ai.aid_len = aid_len;
			if (aid_len > 0U && aid_len <= sizeof(ai.aid)) {
				memcpy(ai.aid, use->cards + off + 7U, aid_len);
			}

			if (idx == use->gw_pri) {
				out->gw_pri_app = ai;
			}
			if (s == 0U && a_type == QMI_UIM_APP_USIM && !out->slot0_first_usim.present) {
				out->slot0_first_usim = ai;
			}
			if (s == 0U && (a_type == QMI_UIM_APP_USIM || idx == use->gw_pri)) {
				if (eff_pin == QMI_UIM_PIN_NOT_VERIFIED ||
				    eff_pin == QMI_UIM_PIN_BLOCKED ||
				    eff_pin == QMI_UIM_PIN_PERM_BLOCKED ||
				    a_state == QMI_UIM_APP_ST_PIN1_REQ ||
				    a_state == QMI_UIM_APP_ST_PUK1_REQ ||
				    a_state == QMI_UIM_APP_ST_BLOCKED) {
					out->pin_stop_flag = true;
				}
			}
			off += 14U + (uint32_t)aid_len;
		}
	}
	return true;
}

/*
 * Strict provisioning policy gate for UIM_CHANGE_PROVISIONING_SESSION (0x0038).
 * ONLY returns M2_PROV_ALLOW when EVERY safety prerequisite holds; never retries, never sends PIN.
 */
static enum mpss_m2_prov_decision
mpss_m2_uim_eval_prov(const struct mpss_m2_uim_state *u)
{
	const struct mpss_m2_uim_card_status *c = &u->card;
	const struct mpss_m2_uim_app_info *usim = &c->slot0_first_usim;

	if (!u->prov_enabled) {
		return M2_PROV_DENY_DISABLED;
	}
	if (u->prov_attempted) {
		return M2_PROV_DENY_ALREADY_ATTEMPTED;
	}
	if (!c->valid || c->num_cards == 0U) {
		return M2_PROV_DENY_NO_STATUS;
	}
	if (c->slot0_validity == 0 || c->slot0_validity < -1) {
		return M2_PROV_DENY_SLOT_INVALID;
	}
	if (c->slot0_busy == 1 || c->slot0_busy < -1) {
		return M2_PROV_DENY_SLOT_BUSY;
	}
	if (c->slot0_card_state != QMI_UIM_CARD_PRESENT || c->slot0_err_code != 0U) {
		return M2_PROV_DENY_NO_CARD;
	}
	if (c->idx_gw_pri != 0xFFFFU) {
		return M2_PROV_DENY_ALREADY_ASSIGNED;
	}
	if (!usim->present || usim->app_type != QMI_UIM_APP_USIM) {
		return M2_PROV_DENY_NO_USIM;
	}
	/* PIN stop checks take priority even if app_state reflects PIN1_REQ/PUK1_REQ/BLOCKED */
	if (usim->effective_pin == QMI_UIM_PIN_NOT_VERIFIED ||
	    usim->app_state == QMI_UIM_APP_ST_PIN1_REQ) {
		return M2_PROV_DENY_PIN_REQUIRED;
	}
	if (usim->effective_pin == QMI_UIM_PIN_BLOCKED ||
	    usim->effective_pin == QMI_UIM_PIN_PERM_BLOCKED ||
	    usim->app_state == QMI_UIM_APP_ST_PUK1_REQ ||
	    usim->app_state == QMI_UIM_APP_ST_BLOCKED) {
		return M2_PROV_DENY_PIN_BLOCKED;
	}
	if (c->pin_stop_flag || usim->upin_replaces > 1U ||
	    (usim->effective_pin != QMI_UIM_PIN_UNKNOWN &&
	     usim->effective_pin != QMI_UIM_PIN_DISABLED &&
	     usim->effective_pin != QMI_UIM_PIN_VERIFIED)) return M2_PROV_DENY_PIN_REQUIRED;
	if (usim->slot_idx || c->idx_gw_sec == usim->app_idx) return M2_PROV_DENY_SLOT_INVALID;
	if (usim->app_state != QMI_UIM_APP_ST_DETECTED) {
		return M2_PROV_DENY_NOT_DETECTED;
	}
	if (usim->aid_len == 0U || usim->aid_len > sizeof(usim->aid)) {
		return M2_PROV_DENY_BAD_AID;
	}
	return M2_PROV_ALLOW;
}



static bool
mpss_m2_uim_encode_change_prov(uint8_t slot_1based, const uint8_t *aid, uint8_t aid_len,
    uint8_t *out, uint32_t cap, uint32_t *len_out)
{
	uint32_t pos = 7U;
	uint8_t sess[2] = { QMI_UIM_SESS_TYPE_GW_PRI, 1U };
	uint8_t app_info[34];

	if (out == NULL || len_out == NULL || aid == NULL || slot_1based == 0U ||
	    aid_len == 0U || aid_len > 32U || cap < 48U) {
		return false;
	}
	app_info[0] = slot_1based;
	app_info[1] = aid_len;
	memcpy(app_info + 2U, aid, aid_len);
	if (!m1_tlv_put(out, cap, &pos, 0x01U, sess, (uint16_t)sizeof(sess)) ||
	    !m1_tlv_put(out, cap, &pos, 0x10U, app_info, (uint16_t)(2U + aid_len))) {
		return false;
	}
	*len_out = pos;
	return true;
}

struct mpss_qmi_sess {int dms_op_mode; unsigned dms_node,dms_port,uim_node,uim_port; bool dms_found,uim_found;};
struct mpss_m1_ctx {
 struct {bool dms_lpm_sent;struct mpss_m2_uim_state uim;} m2;
 struct mpss_qmi_sess qmi;
 unsigned probe_mode;
 bool m2_enabled,bb_bridge_active,dpm_opened,dms_hw_restricted,efs_ready,m2_prov_attempted_ever;
 struct {bool published;} bb_ready_gate;
 struct {bool open,broken;} gl;
 struct {
		uint32_t enabled, pending, queried, invalid, other, primary, skipped, peer, dms;
		uint64_t expires, deadline;
		bool authorised;
	} d97i;
	

};
static int sent,reads,refresh,fail;
static uint64_t tick;
static volatile uint32_t mpss_bb_uim_prov_req,mpss_m1_stop_req;
static bool ipa,efs;
#define hakios_bb_efs_ready() efs
#define mpss_m4_ipa_is_data_ready(ctx) ipa
#define now_ms() tick
#define say(...) do {if(0)printf(__VA_ARGS__);}while(0)
#define mpss_m2_prov_decision_name(x) "mock"
#define mpss_m2_pin_name(x) "mock"
#define mpss_m1_wake() ((void)0)
#define qmi_handle_uim_resp(...) ((void)0)
#define qmi_send_empty_req(...) (++refresh)
#define m1_send_qmi(a,b,c,d,e,f,g,h,i,j) record(c,d,e,g,h,i,j)
static int record(int port,int node,int dst,int txn,int id,uint8_t *pkt,unsigned len){
 assert(port==0x4002&&!node&&dst==200);
 if(id==47){assert(len==7&&txn==0x2111+reads);reads++;return fail;}
 assert(id==56&&txn==0x2100&&len==18);
 const uint8_t ref[]={1,2,0,0,1,16,3,0,1,1,42};assert(!memcmp(pkt+7,ref,11));sent++;return fail;
}

static void
m1_bb_uim_prov_cb(__unused void *opaque, __unused uint8_t slot, __unused uint8_t session_type)
{
	/* OR preserves a conflicting primary map received in the same drain. */
	uint32_t flags = (session_type == 0xffU || slot == 0xffU) ? 4U :
	    (session_type != QMI_UIM_SESS_TYPE_GW_PRI ? (slot == 1U ? 2U : 8U) : (slot == 1U ? 1U : 2U));
	(void)__atomic_fetch_or(&mpss_bb_uim_prov_req, flags, __ATOMIC_RELEASE);
	mpss_m1_wake();
}

static void
d97i_cancel(struct mpss_m1_ctx *ctx)
{
	ctx->d97i.pending = 0U;
	ctx->d97i.authorised = false;
	ctx->d97i.expires = 0;
	ctx->d97i.peer = 0;
	ctx->d97i.dms = 0;
	(void)__atomic_exchange_n(&mpss_bb_uim_prov_req, 0U, __ATOMIC_ACQ_REL);
}

static bool
d97i_online(struct mpss_m1_ctx *ctx, uint64_t now)
{
	struct mpss_qmi_sess *q = &ctx->qmi;
	return ctx->d97i.enabled && ctx->probe_mode == 5U && !ctx->m2_enabled &&
	    ctx->bb_bridge_active && ctx->bb_ready_gate.published &&
	    ctx->m2.uim.prov_enabled && !ctx->m2_prov_attempted_ever &&
	    !ctx->m2.uim.prov_attempted && !ctx->m2.dms_lpm_sent &&
	    ctx->gl.open && !ctx->gl.broken && now < ctx->d97i.deadline &&
	    !__atomic_load_n(&mpss_m1_stop_req, __ATOMIC_ACQUIRE) &&
	    q->dms_found && q->uim_found && !q->uim_node && !q->dms_node &&
	    q->dms_port && q->uim_port && q->dms_op_mode == 0 &&
	    !ctx->dms_hw_restricted && ctx->dpm_opened &&
	    ctx->efs_ready && hakios_bb_efs_ready() && mpss_m4_ipa_is_data_ready(ctx);
}

static void
d97i_step(struct mpss_m1_ctx *ctx, uint64_t now, uint32_t flags)
{
	if (!ctx->d97i.enabled || ctx->m2_prov_attempted_ever) return;
	if (flags & 4U) ctx->d97i.invalid++;
	if (flags & 10U) ctx->d97i.other++;
	if (flags & 1U) ctx->d97i.primary++;
	if ((flags & 6U) || now >= ctx->d97i.deadline) {
		d97i_cancel(ctx);
		return;
	}
	if (ctx->d97i.pending && now >= ctx->d97i.expires) {
		ctx->d97i.skipped++;
		ctx->d97i.pending = 0;
	}
	if ((flags & 1U) && !ctx->d97i.pending && ctx->d97i.queried < 3U) {
		ctx->d97i.pending = 1U;
		ctx->d97i.expires = now + 5000U;
	}
	if (ctx->d97i.pending != 1U || !d97i_online(ctx, now)) return;
	ctx->d97i.peer = ctx->qmi.uim_port;
	ctx->d97i.dms = ctx->qmi.dms_port;
	uint16_t txn = (uint16_t)(0x2110U + ++ctx->d97i.queried);
	ctx->d97i.pending = txn;
	ctx->d97i.expires = now + 2000U;
	uint8_t pkt[7];
	int rc = m1_send_qmi(m1_cb_qmi_tx, ctx, QRTR_LOCAL_PORT_UIM, 0U, ctx->d97i.peer,
	    QMI_FLAG_REQ, txn, QMI_UIM_GET_CARD_STATUS, pkt, sizeof(pkt));
	if (rc) { ctx->d97i.pending = 0U; ctx->d97i.skipped++; }
	say("D97i fresh read=%u rc=%d\n", ctx->d97i.queried, rc);
}

static void
d97i_status(struct mpss_m1_ctx *ctx, unsigned phase)
{
	struct mpss_m2_uim_state *u = &ctx->m2.uim;
	say("D97i status phase=%u enabled=%u primary=%u other=%u invalid=%u reads=%u skipped=%u attempted=%u response=%u result=%d error=%d gate=%u\n",
	    phase, ctx->d97i.enabled, ctx->d97i.primary, ctx->d97i.other, ctx->d97i.invalid,
	    ctx->d97i.queried, ctx->d97i.skipped, (unsigned)u->prov_attempted,
	    (unsigned)u->prov_resp_rx, u->prov_res, u->prov_err, (unsigned)u->last_prov_decision);
}

static void
mpss_m2_uim_maybe_provision(struct mpss_m1_ctx *ctx)
{
	struct mpss_m2_uim_state *u = &ctx->m2.uim;
	struct mpss_qmi_sess *q = &ctx->qmi;
	enum mpss_m2_prov_decision dec;
	uint8_t pkt[64];
	uint32_t plen = 0U;

	if ((!ctx->m2_enabled && !ctx->bb_bridge_active) || !q->uim_found) {
		return;
	}
	/* Independent M2 owner only after a fresh online observation.
	 * M3 follows the existing explicit CommCenter request path. */
	if (ctx->m2_enabled && !ctx->bb_bridge_active &&
	    (!ctx->dpm_opened || !ctx->efs_ready || !hakios_bb_efs_ready() || ctx->qmi.dms_op_mode != 0 ||
	    ctx->dms_hw_restricted || ctx->m2.dms_lpm_sent)) return;
	if (ctx->bb_bridge_active && (!ctx->d97i.authorised || !d97i_online(ctx, now_ms()) ||
	    (__atomic_load_n(&mpss_bb_uim_prov_req, __ATOMIC_ACQUIRE) & 6U))) return;
	dec = mpss_m2_uim_eval_prov(u);
	if (dec != u->last_prov_decision) {
		u->last_prov_decision = dec;
		if (dec == M2_PROV_DENY_PIN_REQUIRED || dec == M2_PROV_DENY_PIN_BLOCKED) {
			say("mpss-m2:   UIM provisioning STOPPED (%s; NEVER sending PIN)\n",
			    mpss_m2_prov_decision_name(dec));
		} else if (u->prov_enabled && dec != M2_PROV_ALLOW) {
			say("mpss-m2:   UIM provisioning gate=%s\n", mpss_m2_prov_decision_name(dec));
		}
	}
	if (dec != M2_PROV_ALLOW) {
		return;
	}
	const struct mpss_m2_uim_app_info *usim = &u->card.slot0_first_usim;
	if (!mpss_m2_uim_encode_change_prov(1U, usim->aid, usim->aid_len, pkt, (uint32_t)sizeof(pkt), &plen)) {
		u->last_prov_decision = M2_PROV_DENY_BAD_AID;
		return;
	}
	/* One-shot: mark attempted BEFORE sending (and persist across SSR) so failure is NEVER retried */
	u->prov_attempted = true;
	ctx->m2_prov_attempted_ever = true;
	u->prov_txn = 0x2100U;
	int err = m1_send_qmi(m1_cb_qmi_tx, ctx, QRTR_LOCAL_PORT_UIM, q->uim_node, q->uim_port,
	    QMI_FLAG_REQ, u->prov_txn, QMI_UIM_CHANGE_PROV_SESS, pkt, plen);
	say("mpss-m2:   UIM CHANGE_PROVISIONING_SESSION (GW primary -> slot=1 app=%u, aid_len=%u) sent rc=%d (one-shot)\n",
	    usim->app_idx, usim->aid_len, err);
}

static void
mpss_m2_uim_handle_rx(struct mpss_m1_ctx *ctx, uint32_t src_node, uint32_t src_port,
    uint8_t flags, uint16_t txn, uint16_t msg_id, const uint8_t *tlvs, uint32_t tlv_len)
{
	struct mpss_qmi_sess *q = &ctx->qmi;
	struct mpss_m2_uim_state *u = &ctx->m2.uim;

	if (!q->uim_found || src_node != q->uim_node || src_port != q->uim_port) {
		return;
	}
	if (ctx->bb_bridge_active && msg_id == QMI_UIM_GET_CARD_STATUS &&
	    flags == QMI_FLAG_RESP && txn >= 0x2111U && txn <= 0x2113U) {
		if (ctx->d97i.pending != txn) return;
		ctx->d97i.pending = 0;
		uint64_t now = now_ms();
		uint16_t err = 0U;
		if (now >= ctx->d97i.expires || !d97i_online(ctx, now) ||
		    ctx->d97i.peer != src_port || ctx->d97i.dms != q->dms_port ||
		    !m2_validate_tlv_stream(tlvs, tlv_len, true, NULL, &err) || err ||
		    !mpss_m2_uim_parse_card_status(tlvs, tlv_len, false, &u->card) ||
		    !u->card.valid || !u->card.n_gw_roles || u->card.idx_gw_sec == 0U ||
		    u->card.slot0_num_apps != 1U) {
			memset(&u->card, 0, sizeof(u->card));
			ctx->d97i.skipped++;
			return;
		}
		u->status_rx_cnt++;
		ctx->d97i.authorised = true;
		mpss_m2_uim_maybe_provision(ctx);
		ctx->d97i.authorised = false;
		memset(u->card.slot0_first_usim.aid, 0, sizeof(u->card.slot0_first_usim.aid));
		memset(u->card.gw_pri_app.aid, 0, sizeof(u->card.gw_pri_app.aid));
		return;
	}
	if (msg_id == QMI_UIM_EVENT_REG && flags == QMI_FLAG_RESP) {
		uint16_t res = 0U, err = 0U;
		bool ok = m2_validate_tlv_stream(tlvs, tlv_len, true, &res, &err);
		u->event_reg_ok = ok;
		say("mpss-m2:   UIM EVENT_REG (mask=0x%x): %s (res=%u err=%u)\n",
		    QMI_UIM_EVENT_MASK_M2, ok ? "OK" : "ERR", res, err);
		return;
	}
	if (msg_id == QMI_UIM_CHANGE_PROV_SESS && flags == QMI_FLAG_RESP) {
		uint16_t res = 0U, err = 0U;
		if (!u->prov_attempted || !u->prov_txn || txn != u->prov_txn || u->prov_resp_rx) {
			return;
		}
		if ((!m2_validate_tlv_stream(tlvs, tlv_len, true, &res, &err) && !res) || (!res && err)) {
			say("D97 malformed radio response dropped\n");
			return;
		}
		u->prov_resp_rx = true;
		u->prov_res = (int32_t)res;
		u->prov_err = (int32_t)err;
		say("mpss-m2:   UIM CHANGE_PROVISIONING_SESSION resp: res=%u err=%u%s\n",
		    res, err, res != 0U ? " (failed, NOT retrying)" : " (OK -> refreshing card status)");
		if (res == 0U && (!ctx->bb_bridge_active ||
		    (ctx->bb_ready_gate.published && ctx->m2.uim.prov_enabled &&
		     !__atomic_load_n(&mpss_m1_stop_req, __ATOMIC_ACQUIRE) &&
		     now_ms() < ctx->d97i.deadline))) {
			qmi_send_empty_req(&ctx->gl, QRTR_LOCAL_PORT_UIM, q->uim_node, q->uim_port,
			    0x2101U, QMI_UIM_GET_CARD_STATUS);
		}
		return;
	}
	if (msg_id == QMI_UIM_GET_CARD_STATUS || msg_id == QMI_UIM_STATUS_CHANGE_IND) {
		bool is_ind = (msg_id == QMI_UIM_STATUS_CHANGE_IND);
		if (flags != (is_ind ? QMI_FLAG_IND : QMI_FLAG_RESP)) {
			return;
		}
		if (!is_ind) {
			qmi_handle_uim_resp(q, msg_id, tlvs, tlv_len);
		}
		struct mpss_m2_uim_card_status parsed;
		if (!mpss_m2_uim_parse_card_status(tlvs, tlv_len, is_ind, &parsed)) {
			say("mpss-m2:   UIM %s (0x%04x) malformed/error (len=%u)\n",
			    is_ind ? "STATUS_CHANGE_IND" : "GET_CARD_STATUS", msg_id, tlv_len);
			return;
		}
		u->card = parsed;
		u->status_rx_cnt++;
		if (is_ind) {
			u->ind_rx_cnt++;
		}
		const struct mpss_m2_uim_app_info *ra = parsed.gw_pri_app.present ?
		    &parsed.gw_pri_app : &parsed.slot0_first_usim;
		say("mpss-m2:   UIM %s fmt=%s cards=%u s0(card=%u err=%u val=%d busy=%d apps=%u) gw=0x%04x/0x%04x app(usim=%u st=%u pin=%s)\n",
		    is_ind ? "IND" : "CARD", parsed.is_extended ? "ext" : "leg",
		    parsed.num_cards, parsed.slot0_card_state, parsed.slot0_err_code,
		    (int)parsed.slot0_validity, (int)parsed.slot0_busy, parsed.slot0_num_apps,
		    parsed.idx_gw_pri, parsed.idx_gw_sec,
		    parsed.slot0_first_usim.present ? 1U : 0U,
		    ra->present ? ra->app_state : 0U,
		    ra->present ? mpss_m2_pin_name(ra->effective_pin) : "none");
		mpss_m2_uim_maybe_provision(ctx);
		return;
	}
	if (flags == QMI_FLAG_RESP) {
		qmi_handle_uim_resp(q, msg_id, tlvs, tlv_len);
	}
}

static struct mpss_m1_ctx st;
static uint8_t data[100],base[]={2,4,0,0,0,0,0,0x10,30,0,255,255,255,255,255,255,255,255,1,1,3,0,0,0,1,2,1,0,0,0,0,1,42,0,3,0,0,0,0,0};
static void init(void){
 memset(&st,0,sizeof st);memcpy(data,base,40);
 st.probe_mode=5;st.bb_bridge_active=st.dpm_opened=st.efs_ready=st.bb_ready_gate.published=true;
 st.gl.open=st.qmi.uim_found=st.qmi.dms_found=st.m2.uim.prov_enabled=true;
 st.qmi.dms_port=100;st.qmi.uim_port=200;st.d97i.enabled=1;st.d97i.deadline=55000;
 tick=100;ipa=efs=true;reads=sent=refresh=fail=mpss_m1_stop_req=mpss_bb_uim_prov_req=0;
}
static void step(void){d97i_step(&st,tick,__atomic_exchange_n(&mpss_bb_uim_prov_req,0,__ATOMIC_ACQ_REL));}
static void ask(void){m1_bb_uim_prov_cb(NULL,1,0);step();}
static void reply(unsigned n){mpss_m2_uim_handle_rx(&st,0,200,2,0x2111,47,data,n);}
int main(void){
 for(unsigned slot=0;slot<256;slot++)for(unsigned sess=0;sess<256;sess++){
  init();m1_bb_uim_prov_cb(NULL,slot,sess);step();reply(40);
  assert(sent==(slot==1&&sess==0));
 }
 init();st.qmi.dms_op_mode=5;ask();assert(!reads);st.qmi.dms_op_mode=0;tick=2600;step();assert(reads==1);
 mpss_m2_uim_handle_rx(&st,0,201,2,0x2111,47,data,40);
 mpss_m2_uim_handle_rx(&st,0,200,2,0x2112,47,data,40);
 assert(!sent);reply(40);assert(sent==1&&st.m2_prov_attempted_ever);
 for(int j=0;j<10;j++){ask();reply(40);}
 assert(sent==1&&reads==1);
 uint8_t ok[]={2,4,0,0,0,0,0};
 for(unsigned n=0;n<7;n++)mpss_m2_uim_handle_rx(&st,0,200,2,0x2100,56,ok,n);
 assert(!refresh);
 for(int j=0;j<2;j++)mpss_m2_uim_handle_rx(&st,0,200,2,0x2100,56,ok,7);
 assert(refresh==1&&st.m2.uim.prov_resp_rx);d97i_status(&st,4);
 for(int i=0;i<26;i++){
  init();ask();assert(reads==1);
  switch(i){
  case 0:st.d97i.enabled=0;break;case 1:st.probe_mode=6;break;case 2:st.m2_enabled=true;break;
  case 3:st.bb_bridge_active=false;st.m2.uim.prov_enabled=false;break;case 4:st.bb_ready_gate.published=false;break;
  case 5:st.gl.broken=true;break;case 6:st.gl.open=false;break;case 7:tick+=2001;break;
  case 8:mpss_m1_stop_req=1;break;case 9:st.qmi.dms_port++;break;case 10:st.qmi.dms_op_mode=4;break;
  case 11:st.dms_hw_restricted=true;break;case 12:st.dpm_opened=false;break;case 13:efs=false;break;
  case 14:ipa=false;break;case 15:d97i_cancel(&st);break;case 16:data[10]=data[11]=0;break;
  case 17:data[34]=1;break;case 18:data[26]=7;break;case 19:data[5]=1;break;
  case 20:m1_bb_uim_prov_cb(NULL,2,0);break;case 21:m1_bb_uim_prov_cb(NULL,255,255);step();break;
  case 22:st.m2.uim.prov_enabled=false;break;case 23:st.m2.dms_lpm_sent=true;break;
  case 24:st.qmi.uim_port++;break;case 25:tick=55000;break;}
  reply(40);assert(!sent);
 }
 for(unsigned i=0;i<40;i++){init();ask();reply(i);assert(!sent);}
 init();for(int i=0;i<10;i++){ask();tick+=2200;}assert(reads==3&&!sent);
 init();ask();fail=1;reply(40);ask();assert(sent==1&&reads==1);
 init();st.bb_bridge_active=false;st.m2_enabled=true;st.probe_mode=6;
 mpss_m2_uim_handle_rx(&st,0,200,2,11,47,data,40);assert(sent==1);
 init();for(int i=0;i<50000;i++){unsigned n=rand()%sizeof(data);for(unsigned j=0;j<n;j++)data[j]=rand();
 mpss_m2_uim_parse_card_status(data,n,i%2,&st.m2.uim.card);}
 puts("PASS 65536 slot/session pairs, fresh status, online delay, duplicate map, 26 blocks, truncations, expiry, no retry, matched ack and refresh, standalone control, 50000 parser cases");
}
