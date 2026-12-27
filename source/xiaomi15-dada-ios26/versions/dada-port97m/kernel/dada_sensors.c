/*
 * Xiaomi 15 (dada, SM8750 "sun") ADSP SSC sensor driver (/dev/annibale-sensors).
 *
 * Adapted from hackios-redmi-k90-annibale's annibale_sensors.c + annibale_sensors_ssc.inc:
 *   - ALL K90-specific GPIO bitbang I2C paths (gls6151 GPIO16/17/163, stk6a2x GPIO8/9/35)
 *     and sensors_probe / sensors_scan are COMPLETELY REMOVED so Xiaomi 15 GPIOs are NEVER
 *     toggled wrongly! Xiaomi 15 uses AMS TCS3720 (ALS+Prox) + ST LSM6DSV (Accel+Gyro) +
 *     AKM AK0991X (Mag), all managed by ADSP SSC (qsh_process / QMI SNS_CLIENT svc 400).
 *   - Uses xnu-dada-v97i's native redwood_adsp_qrtr_{find,send,set_rx,del_client}() APIs.
 *   - Starts DadaSPUStart() (AppleSPUHIDDevice/AppleSPUTimesync/AppleSPU) and
 *     dada_adsp_fastrpc_init() (sscrpcd reverse-RPC registry loader) automatically.
 *   - Enables accel, gyro, and mag diagnostics by default (opt-out via sensors_*_diag=0).
 *   - Rests accel/gyro/mag/ALS while hakios_dada_panel_is_off() is true (proximity follows
 *     ANNIBALE_SENSORS_PROX_MODE).
 *
 * Boot-args:
 *   dada_sensors=0         disables this driver
 *   sensors_accel_diag=0   disables accel ioctl
 *   sensors_gyro_diag=0    disables gyro SSC subscription & ioctl
 *   sensors_mag_diag=0     disables mag SSC subscription & ioctl
 *   als_lux=<N>            optional initial injected ALS lux
 *   prox_near=<0|1>        optional initial injected proximity
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>

#include "dada_sensors.h"

typedef void (*redwood_adsp_qrtr_rx_t)(uint32_t from_node, uint32_t from_port, uint32_t to_port,
    const uint8_t *data, uint32_t length);
extern bool redwood_adsp_qrtr_find(uint32_t service, uint32_t *node_out, uint32_t *port_out);
extern int  redwood_adsp_qrtr_send(uint32_t from_port, uint32_t to_node, uint32_t to_port,
    const void *data, uint32_t length);
extern int  redwood_adsp_qrtr_del_client(uint32_t local_port);
extern void redwood_adsp_qrtr_set_rx(uint32_t local_port, redwood_adsp_qrtr_rx_t cb);
extern bool hakios_dada_panel_is_off(void) __attribute__((weak));

SYSCTL_DECL(_kern_redwood);

extern void redwood_tl(const char *format, ...) __printflike(1, 2);
#define say(...) redwood_tl("dada-sensors: " __VA_ARGS__)

/* ---- QMI SNS_CLIENT (service 400 / 0x190) constants ----------------------------------------- */

#define QMI_SVC_SNS_CLIENT              400u
#define QRTR_LOCAL_PORT_SENSORS         0x4020u
#define QMI_SNS_CLIENT_REQ              0x0020u
#define QMI_SNS_CLIENT_RESP             0x0020u
#define QMI_SNS_CLIENT_REPORT_IND       0x0021u
#define QMI_SNS_CLIENT_JUMBO_IND        0x0022u

#define QMI_HDR_TYPE_REQ                0u
#define QMI_HDR_TYPE_RESP               2u
#define QMI_HDR_TYPE_IND                4u
#define QMI_HDR_LEN                     7u

#define SNS_STD_CLIENT_PROCESSOR_APSS   1u
#define SNS_CLIENT_DELIVERY_WAKEUP      0u

#define SNS_SUID_LOOKUP_LOW             0xababababababababULL
#define SNS_SUID_LOOKUP_HIGH            0xababababababababULL
#define SNS_SUID_MSGID_REQ              512u
#define SNS_SUID_MSGID_EVENT            768u
#define SNS_CLIENT_MSGID_DISABLE        10u
#define SNS_STD_SENSOR_MSGID_CONFIG     513u
#define SNS_STD_SENSOR_MSGID_ON_CHANGE  514u
#define SNS_STD_SENSOR_MSGID_PHYS_CFG   768u
#define SSC_MOTION_RATE_F32             0x41c80000u     /* 25.0 Hz IEEE-754 float32 (matches sns_mag_cal) */
#define SNS_PROXIMITY_MSGID_EVENT       769u
#define SNS_STD_SENSOR_MSGID_EVENT      1025u

enum environment_channel { ENV_ALS = 1, ENV_PROX = 2 };
enum ssc_sensor_id { SSC_ALS, SSC_PROX, SSC_REGISTRY, SSC_ACCEL, SSC_GYRO, SSC_MAG, SSC_MAG_CAL, SSC_SENSOR_COUNT };
#define SSC_RESTS ((1u << SSC_ACCEL) | (1u << SSC_GYRO) | (1u << SSC_MAG) | (1u << SSC_MAG_CAL) | (1u << SSC_ALS))

struct ssc_suid { uint64_t low, high; bool valid; };
struct ssc_motion_stream {
	struct ssc_suid suid;
	annibale_motion_snapshot_v1 sample;
	uint64_t ssc_ticks;
	bool has_ssc_ticks;
};
struct prox_edge { uint64_t received_at; uint32_t sequence, near; };

static LCK_GRP_DECLARE(sensors_lck_grp, "dada-sensors");
static LCK_MTX_DECLARE(sensors_lck, &sensors_lck_grp);

static bool initialized;
static volatile bool sensors_quiesced;
static uint32_t accel_diag_enabled = 1, gyro_diag_enabled = 1, mag_diag_enabled = 1;

static uint32_t ssc_srv_node, ssc_srv_port;
static bool ssc_srv_up;
static uint32_t ssc_pending_lookups, ssc_pending_configs, ssc_pending_stops, ssc_streaming;
static uint64_t ssc_service_generation;
static uint16_t ssc_txn_id;
static struct ssc_suid ssc_als_suid, ssc_prox_suid;
static struct ssc_motion_stream ssc_accel, ssc_gyro, ssc_mag, ssc_mag_cal;
static uint32_t ssc_unwanted;
static uint32_t ssc_resp_logs, ssc_als_logs, ssc_prox_logs, ssc_ind_count, ssc_cfg_logs;

static uint64_t als_received_at, prox_received_at;
static unsigned ssc_channels;
static struct prox_edge prox_edges[4];
static uint32_t prox_edge_head, prox_edge_count, prox_edge_sequence;
static uint8_t prox_edge_last_near;
static bool prox_edge_have_last;
static uint32_t sensor_reports;

static struct annibale_sensors_state sensor_state = {
	.sample = {
		.timestamp = 0,
		.als_lux = 150,
		.clear_raw = 600,
		.ir_raw = 120,
		.prox_raw = DADA_TCS3720_PROX_OFFSET,
		.prox_distance_mm = 50,
		.prox_near = 0,
		.source_flags = ANNIBALE_SENSOR_SRC_DEFAULT,
	},
	.back_als_lux = 0,
	.prox_crosstalk = DADA_TCS3720_PROX_OFFSET,
	.prox_near_thresh = DADA_TCS3720_PROX_NEAR,
	.prox_far_thresh = DADA_TCS3720_PROX_FAR,
	.als_scale_milli = 1000,
};

static const struct { const char *name; struct ssc_suid *suid; } ssc_sensors[SSC_SENSOR_COUNT] = {
	[SSC_ALS]      = { "ambient_light", &ssc_als_suid },
	[SSC_PROX]     = { "proximity", &ssc_prox_suid },
	[SSC_REGISTRY] = { "registry", NULL },
	[SSC_ACCEL]    = { "accel", &ssc_accel.suid },
	[SSC_GYRO]     = { "gyro", &ssc_gyro.suid },
	[SSC_MAG]      = { "mag", &ssc_mag.suid },
	[SSC_MAG_CAL]  = { "mag_cal", &ssc_mag_cal.suid },
};

static void
sensor_reported_locked(void)
{
	sensor_reports++;
	thread_wakeup((event_t)&sensor_reports);
}

static void
record_environment_locked(unsigned channels, bool from_ssc)
{
	uint64_t now = mach_absolute_time();

	sensor_reported_locked();
	if (channels & ENV_ALS) als_received_at = now;
	if (channels & ENV_PROX) {
		prox_received_at = now;
		if (!prox_edge_have_last || sensor_state.sample.prox_near != prox_edge_last_near) {
			struct prox_edge *e = &prox_edges[prox_edge_head];
			e->received_at = now;
			e->sequence = prox_edge_sequence++;
			e->near = sensor_state.sample.prox_near ? 1u : 0u;
			prox_edge_head = (prox_edge_head + 1u) % 4u;
			if (prox_edge_count < 4u) prox_edge_count++;
			prox_edge_last_near = sensor_state.sample.prox_near;
			prox_edge_have_last = true;
		}
	}
	if (from_ssc) ssc_channels |= channels;
	else ssc_channels &= ~channels;
}

/* ---- Integer-only IEEE-754 float32 conversion (no FP instructions in kernel) ---------------- */

static uint32_t
ssc_f32_to_u32(uint32_t bits, uint32_t max_val)
{
	uint32_t sign = bits >> 31, exp = (bits >> 23) & 0xffu, frac = bits & 0x7fffffu;
	if (sign != 0 || exp < 127u) return 0u;
	if (exp == 0xffu) return frac == 0 ? max_val : 0u;
	uint32_t shift = exp - 127u, mant = (1u << 23) | frac;
	if (shift >= 31u) return max_val;
	uint32_t val = shift >= 23u ? (mant << (shift - 23u)) : (mant >> (23u - shift));
	return val > max_val ? max_val : val;
}

static int32_t
ssc_f32_to_milli(uint32_t bits)
{
	uint32_t exp = (bits >> 23) & 0xffu;
	uint64_t m = (uint64_t)((1u << 23) | (bits & 0x7fffffu)) * 1000u;
	int32_t shift = (int32_t)exp - 150;

	if (exp == 0 || (exp == 0xffu && (bits & 0x7fffffu) != 0)) return 0;
	if (exp == 0xffu || shift > 20) m = INT32_MAX;
	else if (shift >= 0) m <<= shift;
	else m = shift <= -64 ? 0 : m >> -shift;
	if (m > INT32_MAX) m = INT32_MAX;
	return (bits >> 31) != 0 ? -(int32_t)m : (int32_t)m;
}

/* ---- Minimal bounds-checked Protobuf encoder/decoder ---------------------------------------- */

struct pb_w { uint8_t *buf; size_t cap, pos; bool ovf; };
struct pb_r { const uint8_t *buf; size_t len, pos; };

static void pb_byte(struct pb_w *w, uint8_t b) { if (w->pos < w->cap) w->buf[w->pos++] = b; else w->ovf = true; }
static void pb_bytes(struct pb_w *w, const void *s, size_t n) {
	if (w->pos + n <= w->cap) { memcpy(w->buf + w->pos, s, n); w->pos += n; } else w->ovf = true;
}
static void pb_var(struct pb_w *w, uint64_t v) {
	do { uint8_t b = (uint8_t)(v & 0x7fu); v >>= 7; if (v) b |= 0x80u; pb_byte(w, b); } while (v);
}
static void pb_tag(struct pb_w *w, uint32_t f, uint32_t wire) { pb_var(w, ((uint64_t)f << 3) | (wire & 7u)); }
static void pb_f32(struct pb_w *w, uint32_t f, uint32_t v) {
	uint8_t le[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	pb_tag(w, f, 5u); pb_bytes(w, le, 4u);
}
static void pb_f64(struct pb_w *w, uint32_t f, uint64_t v) {
	uint8_t le[8]; for (unsigned i = 0; i < 8u; i++) le[i] = (uint8_t)(v >> (8u * i));
	pb_tag(w, f, 1u); pb_bytes(w, le, 8u);
}
static void pb_ld(struct pb_w *w, uint32_t f, const void *d, size_t l) { pb_tag(w, f, 2u); pb_var(w, l); pb_bytes(w, d, l); }

static bool pb_gvar(struct pb_r *r, uint64_t *o) {
	uint64_t v = 0; unsigned sh = 0;
	while (r->pos < r->len && sh < 64u) {
		uint8_t b = r->buf[r->pos++]; v |= (uint64_t)(b & 0x7fu) << sh;
		if ((b & 0x80u) == 0) { *o = v; return true; }
		sh += 7u;
	}
	return false;
}
static bool pb_gf32(struct pb_r *r, uint32_t *o) {
	if (r->len - r->pos < 4u) return false;
	memcpy(o, r->buf + r->pos, 4u); r->pos += 4u; return true;
}
static bool pb_gf64(struct pb_r *r, uint64_t *o) {
	if (r->len - r->pos < 8u) return false;
	memcpy(o, r->buf + r->pos, 8u); r->pos += 8u; return true;
}
static bool pb_skip(struct pb_r *r, uint32_t wire) {
	uint64_t v = 0;
	if (wire == 0u) return pb_gvar(r, &v);
	if (wire == 1u) { if (r->len - r->pos < 8u) return false; r->pos += 8u; return true; }
	if (wire == 2u) { if (!pb_gvar(r, &v) || v > r->len - r->pos) return false; r->pos += (size_t)v; return true; }
	if (wire == 5u) { if (r->len - r->pos < 4u) return false; r->pos += 4u; return true; }
	return false;
}

/* ---- QMI SNS_CLIENT TX/RX over redwood_adsp_qrtr_* ------------------------------------------ */

static int
ssc_send_pb(uint32_t node, uint32_t port, uint64_t suid_lo, uint64_t suid_hi,
    uint32_t msg_id, const uint8_t *inner, size_t inner_len)
{
	uint8_t suid_b[24], susp_b[8], std_b[128], pb[192], qmi[256];
	struct pb_w sw = { suid_b, sizeof(suid_b), 0, false };
	struct pb_w cw = { susp_b, sizeof(susp_b), 0, false };
	struct pb_w rw = { std_b, sizeof(std_b), 0, false };
	struct pb_w mw = { pb, sizeof(pb), 0, false };

	pb_f64(&sw, 1u, suid_lo); pb_f64(&sw, 2u, suid_hi);
	pb_tag(&cw, 1u, 0u); pb_var(&cw, SNS_STD_CLIENT_PROCESSOR_APSS);
	pb_tag(&cw, 2u, 0u); pb_var(&cw, SNS_CLIENT_DELIVERY_WAKEUP);
	if (inner && inner_len) pb_ld(&rw, 2u, inner, inner_len);
	pb_ld(&mw, 1u, suid_b, sw.pos);
	pb_f32(&mw, 2u, msg_id);
	pb_ld(&mw, 3u, susp_b, cw.pos);
	pb_ld(&mw, 4u, std_b, rw.pos);
	if (sw.ovf || cw.ovf || rw.ovf || mw.ovf || mw.pos > 230u) return EINVAL;

	uint16_t txn = ++ssc_txn_id;
	uint16_t mid = QMI_SNS_CLIENT_REQ;
	uint16_t plen = (uint16_t)mw.pos, t1len = (uint16_t)(2u + mw.pos), blen = (uint16_t)(3u + t1len + 4u);
	qmi[0] = QMI_HDR_TYPE_REQ;
	memcpy(qmi + 1, &txn, 2u); memcpy(qmi + 3, &mid, 2u); memcpy(qmi + 5, &blen, 2u);
	size_t at = QMI_HDR_LEN;
	qmi[at++] = 0x01u; memcpy(qmi + at, &t1len, 2u); at += 2u;
	memcpy(qmi + at, &plen, 2u); at += 2u;
	memcpy(qmi + at, pb, mw.pos); at += mw.pos;
	qmi[at++] = 0x10u; qmi[at++] = 0x01u; qmi[at++] = 0x00u; qmi[at++] = 0x00u;
	return redwood_adsp_qrtr_send(QRTR_LOCAL_PORT_SENSORS, node, port, qmi, (uint32_t)at);
}

static int
ssc_send_suid_lookup(uint32_t node, uint32_t port, const char *dtype)
{
	uint8_t inner[48];
	struct pb_w w = { inner, sizeof(inner), 0, false };
	pb_ld(&w, 1u, dtype, strlen(dtype));
	pb_tag(&w, 2u, 0u); pb_var(&w, 1u);
	return w.ovf ? EINVAL : ssc_send_pb(node, port, SNS_SUID_LOOKUP_LOW, SNS_SUID_LOOKUP_HIGH, SNS_SUID_MSGID_REQ, inner, w.pos);
}

static bool
ssc_decode_suid(const uint8_t *buf, size_t len, struct ssc_suid *out)
{
	struct pb_r r = { buf, len, 0 };
	bool lo = false, hi = false;
	out->low = out->high = 0; out->valid = false;
	while (r.pos < r.len) {
		uint64_t tag = 0; if (!pb_gvar(&r, &tag)) return false;
		uint32_t f = (uint32_t)(tag >> 3), w = (uint32_t)(tag & 7u);
		if (f == 1u && w == 1u) { if (!pb_gf64(&r, &out->low)) return false; lo = true; }
		else if (f == 2u && w == 1u) { if (!pb_gf64(&r, &out->high)) return false; hi = true; }
		else if (!pb_skip(&r, w)) return false;
	}
	out->valid = lo && hi;
	return out->valid;
}

static bool ssc_suid_is(const struct ssc_suid *a, const struct ssc_suid *b)
{
	return b->valid && a->low == b->low && a->high == b->high;
}

static void
ssc_handle_suid_event(const uint8_t *buf, size_t len)
{
	struct pb_r r = { buf, len, 0 };
	char dtype[32] = { 0 };
	struct ssc_suid first = { 0, 0, false };
	uint32_t count = 0;

	while (r.pos < r.len) {
		uint64_t tag = 0, fl = 0; if (!pb_gvar(&r, &tag)) break;
		uint32_t f = (uint32_t)(tag >> 3), w = (uint32_t)(tag & 7u);
		if (f == 1u && w == 2u) {
			if (!pb_gvar(&r, &fl) || fl > r.len - r.pos) break;
			size_t n = fl < sizeof(dtype) - 1u ? (size_t)fl : sizeof(dtype) - 1u;
			memcpy(dtype, r.buf + r.pos, n); dtype[n] = '\0'; r.pos += (size_t)fl;
		} else if (f == 2u && w == 2u) {
			if (!pb_gvar(&r, &fl) || fl > r.len - r.pos) break;
			struct ssc_suid s;
			if (ssc_decode_suid(r.buf + r.pos, (size_t)fl, &s)) { if (count++ == 0) first = s; }
			r.pos += (size_t)fl;
		} else if (!pb_skip(&r, w)) break;
	}
	say("SUID event \"%s\" count=%u first=0x%016llx:%016llx\n",
	    dtype, count, (unsigned long long)first.high, (unsigned long long)first.low);
	if (!first.valid) return;
	lck_mtx_lock(&sensors_lck);
	for (unsigned i = 0; i < SSC_SENSOR_COUNT; i++) {
		struct ssc_suid *suid = ssc_sensors[i].suid;
		if (suid != NULL && !suid->valid &&
		    (i != SSC_GYRO || gyro_diag_enabled == 1) &&
		    ((i != SSC_MAG && i != SSC_MAG_CAL) || mag_diag_enabled == 1) &&
		    strcmp(dtype, ssc_sensors[i].name) == 0) {
			*suid = first;
			ssc_pending_configs |= 1u << i;
			break;
		}
	}
	lck_mtx_unlock(&sensors_lck);
}

static void
ssc_handle_motion(struct ssc_motion_stream *st, const struct ssc_suid *uid,
    const uint32_t *f32, uint32_t n, uint64_t status, const uint64_t *ticks)
{
	if (n < 3u) return;
	for (uint32_t i = 0; i < 3u; i++) if (((f32[i] >> 23) & 0xffu) == 0xffu) return;
	lck_mtx_lock(&sensors_lck);
	if (!ssc_srv_up || !ssc_suid_is(uid, &st->suid)) { lck_mtx_unlock(&sensors_lck); return; }
	for (uint32_t i = 0; i < 3u; i++) st->sample.sensor_xyz_milli[i] = ssc_f32_to_milli(f32[i]);
	st->ssc_ticks = ticks ? *ticks : 0;
	st->has_ssc_ticks = ticks != NULL;
	st->sample.received_at = mach_absolute_time();
	st->sample.ssc_status = status;
	uint32_t count = ++st->sample.sequence;
	sensor_reported_locked();
	int32_t xyz[3]; memcpy(xyz, st->sample.sensor_xyz_milli, sizeof(xyz));
	lck_mtx_unlock(&sensors_lck);
	if (count <= 5u || count % 300u == 0) {
		say("ssc %s #%u x=%d y=%d z=%d status=%llu\n",
		    st == &ssc_accel ? "accel" : st == &ssc_gyro ? "gyro" : st == &ssc_mag ? "mag" : "mag_cal",
		    count, xyz[0], xyz[1], xyz[2], (unsigned long long)status);
	}
}

static void
ssc_handle_std_event(const struct ssc_suid *uid, const uint8_t *buf, size_t len, const uint64_t *ticks)
{
	struct pb_r r = { buf, len, 0 };
	uint32_t f32[4] = { 0 }, n = 0;
	uint64_t status = 0;
	while (r.pos < r.len) {
		uint64_t tag = 0, pl = 0; if (!pb_gvar(&r, &tag)) break;
		uint32_t f = (uint32_t)(tag >> 3), w = (uint32_t)(tag & 7u);
		if (f == 1u && w == 5u) { uint32_t v = 0; if (!pb_gf32(&r, &v)) break; if (n < 4u) f32[n++] = v; }
		else if (f == 1u && w == 2u) {
			if (!pb_gvar(&r, &pl) || pl > r.len - r.pos) break;
			size_t end = r.pos + (size_t)pl;
			while (r.pos + 4u <= end) { uint32_t v = 0; (void)pb_gf32(&r, &v); if (n < 4u) f32[n++] = v; }
			r.pos = end;
		} else if (f == 2u && w == 0u) { if (!pb_gvar(&r, &status)) break; }
		else if (!pb_skip(&r, w)) break;
	}
	if (n == 0) return;
	if (ssc_suid_is(uid, &ssc_accel.suid)) ssc_handle_motion(&ssc_accel, uid, f32, n, status, ticks);
	else if (ssc_suid_is(uid, &ssc_gyro.suid)) ssc_handle_motion(&ssc_gyro, uid, f32, n, status, ticks);
	else if (ssc_suid_is(uid, &ssc_mag.suid)) ssc_handle_motion(&ssc_mag, uid, f32, n, status, ticks);
	else if (ssc_suid_is(uid, &ssc_mag_cal.suid)) ssc_handle_motion(&ssc_mag_cal, uid, f32, n, status, ticks);
	else if (ssc_suid_is(uid, &ssc_als_suid)) {
		uint32_t lux = ssc_f32_to_u32(f32[0], 100000u);
		uint32_t raw = n >= 2u ? ssc_f32_to_u32(f32[1], 1000000u) : lux * 4u;
		lck_mtx_lock(&sensors_lck);
		sensor_state.sample.als_lux = lux;
		sensor_state.sample.clear_raw = raw;
		sensor_state.sample.source_flags |= ANNIBALE_SENSOR_SRC_ADSP_SSC | ANNIBALE_SENSOR_SRC_FRONT_OK;
		record_environment_locked(ENV_ALS, true);
		sensor_state.sample.timestamp = mach_absolute_time();
		lck_mtx_unlock(&sensors_lck);
		if (ssc_als_logs < 5u) { ssc_als_logs++; say("ssc ambient_light lux=%u raw=%u\n", lux, raw); }
	}
}

static void
ssc_handle_prox(const struct ssc_suid *uid, const uint8_t *buf, size_t len)
{
	struct pb_r r = { buf, len, 0 };
	uint64_t ptype = 0, raw_adc = 0, status = 0;
	bool ht = false, ha = false, hs = false;
	while (r.pos < r.len) {
		uint64_t tag = 0; if (!pb_gvar(&r, &tag)) return;
		uint32_t f = (uint32_t)(tag >> 3), w = (uint32_t)(tag & 7u);
		if (f == 1u && w == 0u) { if (!pb_gvar(&r, &ptype)) return; ht = true; }
		else if (f == 2u && w == 0u) { if (!pb_gvar(&r, &raw_adc)) return; ha = true; }
		else if (f == 3u && w == 0u) { if (!pb_gvar(&r, &status)) return; hs = true; }
		else if (!pb_skip(&r, w)) return;
	}
	if (!ht || ptype > 1u || !ha || raw_adc > UINT32_MAX || !hs) return;
	uint8_t near = ptype == 1u ? 1u : 0u;
	lck_mtx_lock(&sensors_lck);
	if (!ssc_suid_is(uid, &ssc_prox_suid)) { lck_mtx_unlock(&sensors_lck); return; }
	sensor_state.sample.prox_near = near;
	sensor_state.sample.prox_distance_mm = near ? 0u : 50u;
	sensor_state.sample.prox_raw = (uint32_t)raw_adc;
	record_environment_locked(ENV_PROX, true);
	sensor_state.sample.timestamp = mach_absolute_time();
	lck_mtx_unlock(&sensors_lck);
	if (ssc_prox_logs < 5u) { ssc_prox_logs++; say("ssc proximity near=%u raw=%u\n", near, (uint32_t)raw_adc); }
}

static void
ssc_decode_event_msg(const uint8_t *pb, size_t pb_len)
{
	struct pb_r r = { pb, pb_len, 0 };
	struct ssc_suid uid = { 0, 0, false };
	while (r.pos < r.len) {
		uint64_t tag = 0, fl = 0; if (!pb_gvar(&r, &tag)) break;
		uint32_t f = (uint32_t)(tag >> 3), w = (uint32_t)(tag & 7u);
		if (f == 1u && w == 2u) {
			if (!pb_gvar(&r, &fl) || fl > r.len - r.pos) break;
			(void)ssc_decode_suid(r.buf + r.pos, (size_t)fl, &uid);
			r.pos += (size_t)fl;
		} else if (f == 2u && w == 2u) {
			if (!pb_gvar(&r, &fl) || fl > r.len - r.pos) break;
			struct pb_r er = { r.buf + r.pos, (size_t)fl, 0 };
			uint32_t mid = 0; uint64_t ticks = 0; bool hticks = false;
			const uint8_t *ep = NULL; size_t epl = 0;
			while (er.pos < er.len) {
				uint64_t et = 0, ev = 0; if (!pb_gvar(&er, &et)) break;
				uint32_t ef = (uint32_t)(et >> 3), ew = (uint32_t)(et & 7u);
				if (ef == 1u && ew == 5u) { if (!pb_gf32(&er, &mid)) break; }
				else if (ef == 1u && ew == 0u) { if (!pb_gvar(&er, &ev)) break; mid = (uint32_t)ev; }
				else if (ef == 2u && ew == 1u) { hticks = pb_gf64(&er, &ticks); if (!hticks) break; }
				else if (ef == 3u && ew == 2u) {
					if (!pb_gvar(&er, &ev) || ev > er.len - er.pos) break;
					ep = er.buf + er.pos; epl = (size_t)ev; er.pos += (size_t)ev;
				} else if (!pb_skip(&er, ew)) break;
			}
			if (ep) {
				if (mid == SNS_SUID_MSGID_EVENT && uid.low == SNS_SUID_LOOKUP_LOW && uid.high == SNS_SUID_LOOKUP_HIGH) {
					ssc_handle_suid_event(ep, epl);
				} else if (mid == SNS_STD_SENSOR_MSGID_PHYS_CFG && ssc_cfg_logs < 8u) {
					ssc_cfg_logs++;
					say("ssc physical config received\n");
				} else if (mid == SNS_STD_SENSOR_MSGID_EVENT) {
					ssc_handle_std_event(&uid, ep, epl, hticks ? &ticks : NULL);
				} else if (mid == SNS_PROXIMITY_MSGID_EVENT) {
					ssc_handle_prox(&uid, ep, epl);
				}
			}
			r.pos += (size_t)fl;
		} else if (!pb_skip(&r, w)) break;
	}
}

static void
ssc_qrtr_rx(uint32_t node, uint32_t port, uint32_t to_port __unused, const uint8_t *p, uint32_t length)
{
	if (sensors_quiesced || p == NULL || length < QMI_HDR_LEN) return;
	lck_mtx_lock(&sensors_lck);
	bool current = ssc_srv_up && node == ssc_srv_node && port == ssc_srv_port;
	lck_mtx_unlock(&sensors_lck);
	if (!current) return;

	uint8_t type = p[0];
	uint16_t txn = 0, msg_id = 0, blen = 0;
	memcpy(&txn, p + 1, 2u); memcpy(&msg_id, p + 3, 2u); memcpy(&blen, p + 5, 2u);
	if ((uint32_t)QMI_HDR_LEN + blen > length) return;
	size_t at = QMI_HDR_LEN, end = QMI_HDR_LEN + blen;

	if (type == QMI_HDR_TYPE_RESP && msg_id == QMI_SNS_CLIENT_RESP) {
		if (ssc_resp_logs < 6u) { ssc_resp_logs++; say("QMI resp txn=%u len=%u\n", txn, blen); }
	} else if (type == QMI_HDR_TYPE_IND &&
	    (msg_id == QMI_SNS_CLIENT_REPORT_IND || msg_id == QMI_SNS_CLIENT_JUMBO_IND)) {
		ssc_ind_count++;
		while (at + 3u <= end) {
			uint8_t t = p[at]; uint16_t l = 0; memcpy(&l, p + at + 1, 2u); at += 3u;
			if (at + l > end) break;
			if (t == 0x02u && l >= 2u) {
				uint16_t pbl = 0; memcpy(&pbl, p + at, 2u);
				if ((size_t)2u + pbl <= l) ssc_decode_event_msg(p + at + 2u, pbl);
			}
			at += l;
		}
	}
}

/* Called by redwood_adsp.c (weak hook) OR polled in sensors_thread() */
void
redwood_sensors_service_event(bool arrived, uint32_t node, uint32_t port)
{
	lck_mtx_lock(&sensors_lck);
	bool current = ssc_srv_up && ssc_srv_node == node && ssc_srv_port == port;
	if (current == arrived) { lck_mtx_unlock(&sensors_lck); return; }

	if (ssc_channels & ENV_ALS) als_received_at = 0;
	if (ssc_channels & ENV_PROX) prox_received_at = 0;
	ssc_channels = 0;
	ssc_accel.sample.received_at = ssc_gyro.sample.received_at = ssc_mag.sample.received_at = ssc_mag_cal.sample.received_at = 0;
	ssc_als_suid.valid = ssc_prox_suid.valid = ssc_accel.suid.valid =
	    ssc_gyro.suid.valid = ssc_mag.suid.valid = ssc_mag_cal.suid.valid = false;
	ssc_pending_configs = ssc_pending_stops = ssc_streaming = ssc_pending_lookups = 0;
	ssc_service_generation++;
	if (!arrived) {
		ssc_srv_up = false;
		lck_mtx_unlock(&sensors_lck);
		return;
	}
	ssc_srv_node = node; ssc_srv_port = port; ssc_srv_up = true;
	ssc_pending_lookups = (1u << SSC_SENSOR_COUNT) - 1u;
	if (gyro_diag_enabled != 1) ssc_pending_lookups &= ~(1u << SSC_GYRO);
	if (mag_diag_enabled != 1) ssc_pending_lookups &= ~((1u << SSC_MAG) | (1u << SSC_MAG_CAL));
	lck_mtx_unlock(&sensors_lck);
	say("SNS_CLIENT online at node %u port %u\n", node, port);
}

static void
ssc_tick(void)
{
	uint32_t node = 0, port = 0;
	bool found = redwood_adsp_qrtr_find(QMI_SVC_SNS_CLIENT, &node, &port);
	if (found) redwood_sensors_service_event(true, node, port);

	bool panel_off = (hakios_dada_panel_is_off != NULL) && hakios_dada_panel_is_off();
	uint32_t rest = (panel_off ? SSC_RESTS : 0u) | os_atomic_load(&ssc_unwanted, relaxed);

	lck_mtx_lock(&sensors_lck);
	if (!ssc_srv_up) { lck_mtx_unlock(&sensors_lck); return; }
	ssc_pending_stops = ssc_streaming & rest;
	ssc_pending_configs &= ~rest;
	for (unsigned i = 0; i < SSC_SENSOR_COUNT; i++) {
		if (((SSC_RESTS | (1u << SSC_PROX)) & ~rest & ~ssc_streaming & (1u << i)) != 0 &&
		    ssc_sensors[i].suid != NULL && ssc_sensors[i].suid->valid) {
			ssc_pending_configs |= 1u << i;
		}
	}
	uint64_t gen = ssc_service_generation;
	uint32_t lookups = ssc_pending_lookups, configs = ssc_pending_configs, stops = ssc_pending_stops;
	uint32_t snode = ssc_srv_node, sport = ssc_srv_port;
	lck_mtx_unlock(&sensors_lck);

	for (unsigned i = 0; i < SSC_SENSOR_COUNT; i++) {
		uint32_t bit = 1u << i;
		if (lookups & bit) {
			int err = ssc_send_suid_lookup(snode, sport, ssc_sensors[i].name);
			if (err == 0) {
				lck_mtx_lock(&sensors_lck);
				if (ssc_service_generation == gen) ssc_pending_lookups &= ~bit;
				lck_mtx_unlock(&sensors_lck);
			}
		}
		if ((configs & bit) && ssc_sensors[i].suid != NULL) {
			lck_mtx_lock(&sensors_lck);
			struct ssc_suid suid = *ssc_sensors[i].suid;
			lck_mtx_unlock(&sensors_lck);
			int err;
			if (i == SSC_ACCEL || i == SSC_GYRO || i == SSC_MAG) {
				uint8_t cfg[8]; struct pb_w w = { cfg, sizeof(cfg), 0, false };
				pb_f32(&w, 1u, SSC_MOTION_RATE_F32);
				err = ssc_send_pb(snode, sport, suid.low, suid.high, SNS_STD_SENSOR_MSGID_CONFIG, cfg, w.pos);
			} else {
				err = ssc_send_pb(snode, sport, suid.low, suid.high, SNS_STD_SENSOR_MSGID_ON_CHANGE, NULL, 0);
			}
			if (err == 0) {
				lck_mtx_lock(&sensors_lck);
				if (ssc_service_generation == gen) { ssc_pending_configs &= ~bit; ssc_streaming |= bit; }
				lck_mtx_unlock(&sensors_lck);
				say("subscribed %s\n", ssc_sensors[i].name);
			}
		}
		if ((stops & bit) && ssc_sensors[i].suid != NULL) {
			lck_mtx_lock(&sensors_lck);
			struct ssc_suid suid = *ssc_sensors[i].suid;
			lck_mtx_unlock(&sensors_lck);
			int err = ssc_send_pb(snode, sport, suid.low, suid.high, SNS_CLIENT_MSGID_DISABLE, NULL, 0);
			if (err == 0) {
				lck_mtx_lock(&sensors_lck);
				if (ssc_service_generation == gen) {
					ssc_pending_stops &= ~bit; ssc_streaming &= ~bit;
					if (i == SSC_PROX) { prox_received_at = 0; prox_edge_have_last = false; }
				}
				lck_mtx_unlock(&sensors_lck);
			}
		}
	}
}

/* ---- Public kernel helpers + sysctl + /dev/annibale-sensors --------------------------------- */

int
dada_sensors_accel_xyz(int32_t xyz[3], uint64_t *received_at)
{
	if (!xyz || !received_at) return EINVAL;
	lck_mtx_lock(&sensors_lck);
	if (!ssc_srv_up || !ssc_accel.suid.valid || !ssc_accel.sample.received_at) {
		lck_mtx_unlock(&sensors_lck); return EAGAIN;
	}
	memcpy(xyz, ssc_accel.sample.sensor_xyz_milli, sizeof(int32_t) * 3);
	*received_at = ssc_accel.sample.received_at;
	lck_mtx_unlock(&sensors_lck);
	return 0;
}

int
dada_sensors_mag_xyz(int32_t xyz[3], uint64_t *received_at)
{
	if (!xyz || !received_at) return EINVAL;
	lck_mtx_lock(&sensors_lck);
	if (!ssc_srv_up || !ssc_mag.suid.valid || !ssc_mag.sample.received_at) {
		lck_mtx_unlock(&sensors_lck); return EAGAIN;
	}
	memcpy(xyz, ssc_mag.sample.sensor_xyz_milli, sizeof(int32_t) * 3);
	*received_at = ssc_mag.sample.received_at;
	lck_mtx_unlock(&sensors_lck);
	return 0;
}

static int
motion_snapshot(const struct ssc_motion_stream *st, void *data, bool v2)
{
	lck_mtx_lock(&sensors_lck);
	if (!ssc_srv_up || !st->suid.valid || !st->sample.received_at) {
		lck_mtx_unlock(&sensors_lck); return EAGAIN;
	}
	if (v2) {
		struct annibale_motion_snapshot_v2 *o = (struct annibale_motion_snapshot_v2 *)data;
		o->sample = st->sample;
		o->ssc_ticks = st->ssc_ticks;
		o->flags = st->has_ssc_ticks ? ANNIBALE_MOTION_HAS_SSC_TICKS : 0;
	} else {
		*(annibale_motion_snapshot_v1 *)data = st->sample;
	}
	lck_mtx_unlock(&sensors_lck);
	return 0;
}

static int
sysctl_als_lux(__unused struct sysctl_oid *oidp, __unused void *a1, __unused int a2, struct sysctl_req *req)
{
	lck_mtx_lock(&sensors_lck);
	int value = (int)sensor_state.sample.als_lux;
	lck_mtx_unlock(&sensors_lck);
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (err != 0 || req->newptr == 0) return err;
	if (value < 0 || value > 100000) return EINVAL;
	lck_mtx_lock(&sensors_lck);
	sensor_state.sample.als_lux = (uint32_t)value;
	sensor_state.sample.clear_raw = (uint32_t)value * 4;
	sensor_state.sample.source_flags |= ANNIBALE_SENSOR_SRC_INJECTED;
	sensor_state.sample.timestamp = mach_absolute_time();
	record_environment_locked(ENV_ALS, false);
	lck_mtx_unlock(&sensors_lck);
	return 0;
}

static int
sysctl_prox_near(__unused struct sysctl_oid *oidp, __unused void *a1, __unused int a2, struct sysctl_req *req)
{
	lck_mtx_lock(&sensors_lck);
	int value = (int)sensor_state.sample.prox_near;
	lck_mtx_unlock(&sensors_lck);
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (err != 0 || req->newptr == 0) return err;
	lck_mtx_lock(&sensors_lck);
	sensor_state.sample.prox_near = value ? 1 : 0;
	sensor_state.sample.prox_distance_mm = value ? 0 : 50;
	sensor_state.sample.timestamp = mach_absolute_time();
	record_environment_locked(ENV_PROX, false);
	lck_mtx_unlock(&sensors_lck);
	return 0;
}

SYSCTL_PROC(_kern_redwood, OID_AUTO, als_lux, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    NULL, 0, sysctl_als_lux, "I", "Xiaomi 15 ALS illuminance in lux");
SYSCTL_PROC(_kern_redwood, OID_AUTO, prox_near, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    NULL, 0, sysctl_prox_near, "I", "Xiaomi 15 proximity near state");

static int sensors_open(__unused dev_t dev, __unused int f, __unused int t, __unused struct proc *p) { return 0; }

static int
sensors_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	user_ssize_t resid = uio_resid(uio);
	if (resid <= 0) return 0;
	lck_mtx_lock(&sensors_lck);
	if (sensor_state.sample.timestamp == 0) sensor_state.sample.timestamp = mach_absolute_time();
	struct annibale_sensors_state snap = sensor_state;
	lck_mtx_unlock(&sensors_lck);
	if (resid >= (user_ssize_t)sizeof(snap)) return uiomove((caddr_t)&snap, sizeof(snap), uio);
	return uiomove((caddr_t)&snap.sample, (int)MIN(sizeof(snap.sample), (size_t)resid), uio);
}

static int
sensors_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)
{
	switch (cmd) {
	case ANNIBALE_SENSORS_GET_ACCEL_V1:
	case ANNIBALE_SENSORS_GET_ACCEL_V2:
		if (accel_diag_enabled != 1) return ENOTTY;
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		return motion_snapshot(&ssc_accel, data, cmd == ANNIBALE_SENSORS_GET_ACCEL_V2);
	case ANNIBALE_SENSORS_GET_GYRO_V1:
	case ANNIBALE_SENSORS_GET_GYRO_V2:
		if (gyro_diag_enabled != 1) return ENOTTY;
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		return motion_snapshot(&ssc_gyro, data, cmd == ANNIBALE_SENSORS_GET_GYRO_V2);
	case ANNIBALE_SENSORS_GET_MAG_V1:
	case ANNIBALE_SENSORS_GET_MAG_V2:
		if (mag_diag_enabled != 1) return ENOTTY;
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		return motion_snapshot(&ssc_mag, data, cmd == ANNIBALE_SENSORS_GET_MAG_V2);
	case ANNIBALE_SENSORS_GET_MAG_CAL:
		if (mag_diag_enabled != 1) return ENOTTY;
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		return motion_snapshot(&ssc_mag_cal, data, true);
	case ANNIBALE_SENSORS_GET_ENVIRONMENT_V1: {
		struct annibale_environment_snapshot_v1 *out = (struct annibale_environment_snapshot_v1 *)data;
		lck_mtx_lock(&sensors_lck);
		out->sample = sensor_state.sample;
		out->als_received_at = als_received_at;
		out->prox_received_at = prox_received_at;
		lck_mtx_unlock(&sensors_lck);
		return 0;
	}
	case ANNIBALE_SENSORS_GET_ENVIRONMENT_V2: {
		struct annibale_environment_snapshot_v2 *out = (struct annibale_environment_snapshot_v2 *)data;
		lck_mtx_lock(&sensors_lck);
		memset(out, 0, sizeof(*out));
		out->front.sample = sensor_state.sample;
		out->front.als_received_at = als_received_at;
		out->front.prox_received_at = prox_received_at;
		out->generation = ssc_service_generation;
		if (als_received_at && (sensor_state.sample.source_flags &
		    (ANNIBALE_SENSOR_SRC_FRONT_OK | ANNIBALE_SENSOR_SRC_ADSP_SSC | ANNIBALE_SENSOR_SRC_INJECTED))) {
			out->valid |= ANNIBALE_ENV_VALID_FRONT_ALS;
		}
		out->edge_count = prox_edge_count;
		for (uint32_t i = 0; i < prox_edge_count; i++) {
			uint32_t slot = (prox_edge_head + 4u - prox_edge_count + i) % 4u;
			out->edges[i].received_at = prox_edges[slot].received_at;
			out->edges[i].sequence = prox_edges[slot].sequence;
			out->edges[i].near = prox_edges[slot].near;
		}
		lck_mtx_unlock(&sensors_lck);
		return 0;
	}
	case ANNIBALE_SENSORS_GET_STATE:
		lck_mtx_lock(&sensors_lck);
		*(struct annibale_sensors_state *)data = sensor_state;
		lck_mtx_unlock(&sensors_lck);
		return 0;
	case ANNIBALE_SENSORS_SET_STATE:
		lck_mtx_lock(&sensors_lck);
		sensor_state.sample = *(const struct annibale_sensor_sample *)data;
		if (sensor_state.sample.timestamp == 0) sensor_state.sample.timestamp = mach_absolute_time();
		sensor_state.sample.source_flags |= ANNIBALE_SENSOR_SRC_INJECTED;
		record_environment_locked(ENV_ALS | ENV_PROX, false);
		lck_mtx_unlock(&sensors_lck);
		return 0;
	case ANNIBALE_SENSORS_SET_SPU_ID:
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		return dada_spu_set_virtual_id(*(const uint64_t *)data);
	case ANNIBALE_SENSORS_WAIT: {
		wait_result_t woken = THREAD_AWAKENED;
		lck_mtx_lock(&sensors_lck);
		while (sensor_reports == *(uint32_t *)data && woken == THREAD_AWAKENED) {
			woken = lck_mtx_sleep(&sensors_lck, LCK_SLEEP_DEFAULT, (event_t)&sensor_reports, THREAD_ABORTSAFE);
		}
		*(uint32_t *)data = sensor_reports;
		lck_mtx_unlock(&sensors_lck);
		return woken == THREAD_AWAKENED ? 0 : EINTR;
	}
	case ANNIBALE_SENSORS_PROX_MODE:
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		os_atomic_store(&ssc_unwanted, *(const uint32_t *)data == 0 ? (1u << SSC_PROX) : 0u, relaxed);
		return 0;
	case ANNIBALE_SENSORS_SPU_EVENT: {
		const struct annibale_spu_event *ev = (const struct annibale_spu_event *)data;
		if (suser(kauth_cred_get(), NULL) != 0) return EPERM;
		if (ev->length == 0 || ev->length > sizeof(ev->data)) return EINVAL;
		return dada_spu_post_event(ev->registry_id, ev->data, ev->length);
	}
	default:
		return ENOTTY;
	}
}

static const struct cdevsw sensors_cdevsw = {
	.d_open = sensors_open, .d_close = sensors_open, .d_read = sensors_read, .d_write = eno_rdwrt,
	.d_ioctl = sensors_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
sensors_thread(__unused void *param, __unused wait_result_t wr)
{
	if (!DadaSPUStart()) {
		say("DadaSPUStart() failed (AppleSPUHIDDevice not published)\n");
	}
	dada_adsp_fastrpc_init();
	redwood_adsp_qrtr_set_rx(QRTR_LOCAL_PORT_SENSORS, ssc_qrtr_rx);
	while (!sensors_quiesced) {
		ssc_tick();
		delay_for_interval(250, NSEC_PER_MSEC);
	}
}

void
dada_sensors_init(void)
{
	int enabled = 1, major;
	uint32_t boot_lux = 0, boot_prox = 0;
	thread_t th = THREAD_NULL;

	(void)PE_parse_boot_argn("dada_sensors", &enabled, sizeof(enabled));
	if (enabled == 0 || initialized) return;
	initialized = true;

	(void)PE_parse_boot_argn("sensors_accel_diag", &accel_diag_enabled, sizeof(accel_diag_enabled));
	(void)PE_parse_boot_argn("sensors_gyro_diag", &gyro_diag_enabled, sizeof(gyro_diag_enabled));
	(void)PE_parse_boot_argn("sensors_mag_diag", &mag_diag_enabled, sizeof(mag_diag_enabled));

	lck_mtx_lock(&sensors_lck);
	if (PE_parse_boot_argn("als_lux", &boot_lux, sizeof(boot_lux)) && boot_lux <= 100000) {
		sensor_state.sample.als_lux = boot_lux;
		sensor_state.sample.clear_raw = boot_lux * 4;
		sensor_state.sample.source_flags |= ANNIBALE_SENSOR_SRC_INJECTED;
		record_environment_locked(ENV_ALS, false);
	}
	if (PE_parse_boot_argn("prox_near", &boot_prox, sizeof(boot_prox))) {
		sensor_state.sample.prox_near = boot_prox ? 1 : 0;
		sensor_state.sample.prox_distance_mm = boot_prox ? 0 : 50;
		record_environment_locked(ENV_PROX, false);
	}
	sensor_state.sample.timestamp = mach_absolute_time();
	lck_mtx_unlock(&sensors_lck);

	major = cdevsw_add(-1, &sensors_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666,
	    "annibale-sensors") == NULL) {
		say("/dev/annibale-sensors cannot be made\n");
		return;
	}
	say("/dev/annibale-sensors ready (ADSP SSC only, K90 GPIO bitbang disabled; accel=%u gyro=%u mag=%u)\n",
	    accel_diag_enabled, gyro_diag_enabled, mag_diag_enabled);

	if (kernel_thread_start(sensors_thread, NULL, &th) == KERN_SUCCESS) {
		thread_set_thread_name(th, "dada-sensors");
		thread_deallocate(th);
	}
}

void
dada_sensors_quiesce(void)
{
	sensors_quiesced = true;
	redwood_adsp_qrtr_set_rx(0, NULL);
	dada_adsp_fastrpc_quiesce();
}
