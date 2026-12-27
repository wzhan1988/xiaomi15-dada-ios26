#include "dada_motion_fusion9.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

_Static_assert(sizeof(struct dada_spu9_motion_report) == 100,
    "CLSensorFusionServiceSPU type-2 9-axis report must be 100 bytes");

#define SPU_REPORT_TYPE_9AXIS         2
#define SPU_REPORT_STATUS_INITIALIZED 0x0100
#define RAD_TO_DEG                    57.29577951308232f

static float
clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static void
normalize_q(struct dada_motion_fusion9 *st)
{
	float n = sqrtf(st->qx * st->qx + st->qy * st->qy + st->qz * st->qz + st->qw * st->qw);
	if (!(n > 1.0e-6f) || !isfinite(n)) {
		st->qx = st->qy = st->qz = 0.0f;
		st->qw = 1.0f;
		return;
	}
	float inv = 1.0f / n;
	st->qx *= inv;
	st->qy *= inv;
	st->qz *= inv;
	st->qw *= inv;
}

static void
gravity_from_q(const struct dada_motion_fusion9 *st, float g[3])
{
	float qx = st->qx, qy = st->qy, qz = st->qz, qw = st->qw;
	g[0] =  2.0f * (qy * qw - qx * qz);
	g[1] = -2.0f * (qx * qw + qy * qz);
	g[2] =  2.0f * (qx * qx + qy * qy) - 1.0f;
}

/* Convert 3x3 rotation matrix R (body -> world, row-major) to unit quaternion (x,y,z,w). */
static void
quat_from_rotmat(const float r[3][3], float q[4])
{
	float trace = r[0][0] + r[1][1] + r[2][2];
	if (trace > 0.0f) {
		float s = sqrtf(trace + 1.0f) * 2.0f;
		q[3] = 0.25f * s;
		q[0] = (r[2][1] - r[1][2]) / s;
		q[1] = (r[0][2] - r[2][0]) / s;
		q[2] = (r[1][0] - r[0][1]) / s;
	} else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
		float s = sqrtf(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
		q[3] = (r[2][1] - r[1][2]) / s;
		q[0] = 0.25f * s;
		q[1] = (r[0][1] + r[1][0]) / s;
		q[2] = (r[0][2] + r[2][0]) / s;
	} else if (r[1][1] > r[2][2]) {
		float s = sqrtf(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
		q[3] = (r[0][2] - r[2][0]) / s;
		q[0] = (r[0][1] + r[1][0]) / s;
		q[1] = 0.25f * s;
		q[2] = (r[1][2] + r[2][1]) / s;
	} else {
		float s = sqrtf(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
		q[3] = (r[1][0] - r[0][1]) / s;
		q[0] = (r[0][2] + r[2][0]) / s;
		q[1] = (r[1][2] + r[2][1]) / s;
		q[2] = 0.25f * s;
	}
}

/*
 * Solve 5x5 linear system A * x = b by Gaussian elimination with partial pivoting.
 * Used for gravity-constrained joint IRLS hard-iron calibration:
 *   Eq 1 (sphere): (2*m_x*cx + 2*m_y*cy + 2*m_z*cz + d) = |m|^2
 *   Eq 2 (dip):    (u_x*cx + u_y*cy + u_z*cz + B_v)     = m . u
 */
static bool
solve_5x5(double a[5][5], double b[5], double out[5])
{
	double m[5][6];
	for (int i = 0; i < 5; i++) {
		for (int j = 0; j < 5; j++) m[i][j] = a[i][j];
		m[i][5] = b[i];
	}
	for (int col = 0; col < 5; col++) {
		int piv = col;
		double best = fabs(m[col][col]);
		for (int r = col + 1; r < 5; r++) {
			if (fabs(m[r][col]) > best) { best = fabs(m[r][col]); piv = r; }
		}
		if (best < 1.0e-8) return false;
		if (piv != col) {
			for (int j = col; j < 6; j++) {
				double tmp = m[col][j]; m[col][j] = m[piv][j]; m[piv][j] = tmp;
			}
		}
		double inv = 1.0 / m[col][col];
		for (int j = col; j < 6; j++) m[col][j] *= inv;
		for (int r = 0; r < 5; r++) {
			if (r == col) continue;
			double f = m[r][col];
			for (int j = col; j < 6; j++) m[r][j] -= f * m[col][j];
		}
	}
	for (int i = 0; i < 5; i++) out[i] = m[i][5];
	return true;
}

void
dada_motion_fusion9_reset(struct dada_motion_fusion9 *st)
{
	memset(st, 0, sizeof(*st));
	st->qw = 1.0f;
}

struct bias_file_v2 {
	uint32_t magic;
	float bx, by, bz, radius;
};
#define BIAS_FILE_MAGIC 0x44414D44u /* 'DAMD' */

void
dada_motion_fusion9_load_bias(struct dada_motion_fusion9 *st, const char *path)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) return;
	struct bias_file_v2 bf;
	ssize_t n = read(fd, &bf, sizeof(bf));
	close(fd);
	if (n == (ssize_t)sizeof(bf) && bf.magic == BIAS_FILE_MAGIC &&
	    isfinite(bf.bx) && isfinite(bf.by) && isfinite(bf.bz) &&
	    bf.radius >= 26.0f && bf.radius <= 72.0f) {
		st->mbias_x = bf.bx;
		st->mbias_y = bf.by;
		st->mbias_z = bf.bz;
		st->est_radius = bf.radius;
		st->online_calibrated = true;
	}
}

void
dada_motion_fusion9_save_bias(const struct dada_motion_fusion9 *st, const char *path)
{
	if (!st->online_calibrated && !(st->have_adsp_bias && st->adsp_cal_status >= 2)) return;
	struct bias_file_v2 bf;
	bf.magic = BIAS_FILE_MAGIC;
	bf.bx = st->have_adsp_bias && st->adsp_cal_status >= 2 ? st->adsp_bias_x : st->mbias_x;
	bf.by = st->have_adsp_bias && st->adsp_cal_status >= 2 ? st->adsp_bias_y : st->mbias_y;
	bf.bz = st->have_adsp_bias && st->adsp_cal_status >= 2 ? st->adsp_bias_z : st->mbias_z;
	bf.radius = (st->est_radius >= 26.0f && st->est_radius <= 72.0f) ? st->est_radius : 48.0f;
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		(void)write(fd, &bf, sizeof(bf));
		close(fd);
	}
}

void
dada_motion_fusion9_set_adsp_bias(struct dada_motion_fusion9 *st,
    const int32_t bias_milli_ut[3], uint64_t status)
{
	float bx = (float)bias_milli_ut[0] / 1000.0f;
	float by = (float)bias_milli_ut[1] / 1000.0f;
	float bz = (float)bias_milli_ut[2] / 1000.0f;
	if (!isfinite(bx) || !isfinite(by) || !isfinite(bz)) return;
	if (fabsf(bx) > 500.0f || fabsf(by) > 500.0f || fabsf(bz) > 500.0f) return;
	st->adsp_bias_x = bx;
	st->adsp_bias_y = by;
	st->adsp_bias_z = bz;
	st->adsp_cal_status = status > 3u ? 3u : (uint8_t)status;
	st->have_adsp_bias = true;
}

bool
dada_motion_fusion9_feed_accel(struct dada_motion_fusion9 *st,
    const int32_t accel_milli_mps2[3])
{
	float g[3];
	for (unsigned i = 0; i < 3; i++) {
		g[i] = -(float)accel_milli_mps2[i] / 1000.0f / 9.80665f;
	}
	float n2 = g[0] * g[0] + g[1] * g[1] + g[2] * g[2];
	if (!isfinite(n2) || n2 < 0.25f || n2 > 4.0f) return false;
	st->grav_x = g[0];
	st->grav_y = g[1];
	st->grav_z = g[2];
	st->grav_norm = sqrtf(n2);
	st->have_gravity = true;
	return true;
}

static void
update_online_cal(struct dada_motion_fusion9 *st, float mx, float my, float mz)
{
	if (!st->have_gravity || fabsf(st->grav_norm - 1.0f) > 0.14f) return;
	float invg = 1.0f / st->grav_norm;
	/* Unit UP vector in body frame = -gravity */
	float ux = -st->grav_x * invg;
	float uy = -st->grav_y * invg;
	float uz = -st->grav_z * invg;

	if (!st->have_minmax) {
		st->min_m[0] = st->max_m[0] = mx;
		st->min_m[1] = st->max_m[1] = my;
		st->min_m[2] = st->max_m[2] = mz;
		st->min_u[0] = st->max_u[0] = ux;
		st->min_u[1] = st->max_u[1] = uy;
		st->min_u[2] = st->max_u[2] = uz;
		st->have_minmax = true;
	} else {
		if (mx < st->min_m[0]) st->min_m[0] = mx;
		if (mx > st->max_m[0]) st->max_m[0] = mx;
		if (my < st->min_m[1]) st->min_m[1] = my;
		if (my > st->max_m[1]) st->max_m[1] = my;
		if (mz < st->min_m[2]) st->min_m[2] = mz;
		if (mz > st->max_m[2]) st->max_m[2] = mz;
		if (ux < st->min_u[0]) st->min_u[0] = ux;
		if (ux > st->max_u[0]) st->max_u[0] = ux;
		if (uy < st->min_u[1]) st->min_u[1] = uy;
		if (uy > st->max_u[1]) st->max_u[1] = uy;
		if (uz < st->min_u[2]) st->min_u[2] = uz;
		if (uz > st->max_u[2]) st->max_u[2] = uz;
	}

	/*
	 * Insert only samples at distinct 3D orientations/magnetic vectors so stationary
	 * points or stray desk magnets at one posture never cluster and skew the fit.
	 */
	bool far_enough = true;
	for (uint32_t i = 0; i < st->cal_pts_count; i++) {
		float dmx = mx - st->cal_m[i][0];
		float dmy = my - st->cal_m[i][1];
		float dmz = mz - st->cal_m[i][2];
		float dux = ux - st->cal_u[i][0];
		float duy = uy - st->cal_u[i][1];
		float duz = uz - st->cal_u[i][2];
		float dm2 = dmx * dmx + dmy * dmy + dmz * dmz;
		float du2 = dux * dux + duy * duy + duz * duz;
		if (dm2 < 64.0f && du2 < 0.04f) {
			far_enough = false;
			break;
		}
		/* Reject moving near a stray magnet at the exact same posture unless mag changed cleanly */
		if (du2 < 0.008f && dm2 < 144.0f) {
			far_enough = false;
			break;
		}
	}
	if (!far_enough) return;

	uint32_t idx;
	if (st->cal_pts_count < DADA_MAG_CAL_MAX_PTS) {
		idx = st->cal_pts_count++;
	} else {
		/* Once full, evict the worst outlier if calibrated, else ring-buffer replace. */
		idx = st->cal_next_evict % DADA_MAG_CAL_MAX_PTS;
		st->cal_next_evict++;
		if (st->online_calibrated) {
			float worst_e = 10.0f;
			for (uint32_t i = 0; i < DADA_MAG_CAL_MAX_PTS; i++) {
				float dx = st->cal_m[i][0] - st->mbias_x;
				float dy = st->cal_m[i][1] - st->mbias_y;
				float dz = st->cal_m[i][2] - st->mbias_z;
				float es = fabsf(sqrtf(dx * dx + dy * dy + dz * dz) - st->est_radius);
				float ed = fabsf((dx * st->cal_u[i][0] + dy * st->cal_u[i][1] + dz * st->cal_u[i][2]) - st->est_bv);
				float e = es > ed ? es : ed;
				if (e > worst_e) { worst_e = e; idx = i; }
			}
		}
	}
	st->cal_m[idx][0] = mx; st->cal_m[idx][1] = my; st->cal_m[idx][2] = mz;
	st->cal_u[idx][0] = ux; st->cal_u[idx][1] = uy; st->cal_u[idx][2] = uz;

	/* Check 3D tilt coverage (at least 2 gravity axes span >= 0.45, i.e. ~27+ deg tilt each) */
	float sux = st->max_u[0] - st->min_u[0];
	float suy = st->max_u[1] - st->min_u[1];
	float suz = st->max_u[2] - st->min_u[2];
	int axes_tilted = (sux >= 0.45f ? 1 : 0) + (suy >= 0.45f ? 1 : 0) + (suz >= 0.35f ? 1 : 0);

	if (st->cal_pts_count >= 14u && axes_tilted >= 2) {
		uint32_t n = st->cal_pts_count;
		double w_s[DADA_MAG_CAL_MAX_PTS];
		double w_d[DADA_MAG_CAL_MAX_PTS];
		for (uint32_t i = 0; i < n; i++) { w_s[i] = 1.0; w_d[i] = 2.0; }

		double sol[5] = { 0 };
		bool ok = false;
		for (int iter = 0; iter < 5; iter++) {
			double A[5][5] = { { 0 } };
			double B[5] = { 0 };
			double scale = 0.01; /* 1 / (2 * 50 uT) */
			if (ok) {
				double rad2 = sol[3] + sol[0] * sol[0] + sol[1] * sol[1] + sol[2] * sol[2];
				if (rad2 > 400.0) scale = 1.0 / (2.0 * sqrt(rad2));
			}
			for (uint32_t i = 0; i < n; i++) {
				double x = st->cal_m[i][0], y = st->cal_m[i][1], z = st->cal_m[i][2];
				double u0 = st->cal_u[i][0], u1 = st->cal_u[i][1], u2 = st->cal_u[i][2];
				double r2 = x * x + y * y + z * z;
				double row1[5] = { 2.0 * x * scale, 2.0 * y * scale, 2.0 * z * scale, scale, 0.0 };
				double rhs1 = r2 * scale;
				double ws = w_s[i];
				for (int r = 0; r < 5; r++) {
					B[r] += ws * row1[r] * rhs1;
					for (int c = 0; c < 5; c++) A[r][c] += ws * row1[r] * row1[c];
				}
				double row2[5] = { u0, u1, u2, 0.0, 1.0 };
				double rhs2 = x * u0 + y * u1 + z * u2;
				double wd = w_d[i];
				for (int r = 0; r < 5; r++) {
					B[r] += wd * row2[r] * rhs2;
					for (int c = 0; c < 5; c++) A[r][c] += wd * row2[r] * row2[c];
				}
			}
			if (!solve_5x5(A, B, sol)) { ok = false; break; }
			double rad2 = sol[3] + sol[0] * sol[0] + sol[1] * sol[1] + sol[2] * sol[2];
			if (!(rad2 > 100.0)) { ok = false; break; }
			double R = sqrt(rad2);
			ok = true;
			/* IRLS Huber/Tukey reweighting: suppress stray desk/laptop magnetic spikes */
			for (uint32_t i = 0; i < n; i++) {
				double dx = st->cal_m[i][0] - sol[0];
				double dy = st->cal_m[i][1] - sol[1];
				double dz = st->cal_m[i][2] - sol[2];
				double es = fabs(sqrt(dx * dx + dy * dy + dz * dz) - R);
				double ed = fabs((dx * st->cal_u[i][0] + dy * st->cal_u[i][1] + dz * st->cal_u[i][2]) - sol[4]);
				double e = es > ed ? es : ed;
				double w = (e <= 4.0) ? 1.0 : ((e <= 15.0) ? (4.0 / e) : 0.05);
				w_s[i] = w;
				w_d[i] = 2.0 * w;
			}
		}

		if (ok) {
			double cx = sol[0], cy = sol[1], cz = sol[2], bv = sol[4];
			double rad2 = sol[3] + cx * cx + cy * cy + cz * cz;
			if (rad2 >= 676.0 && rad2 <= 5184.0) { /* R in [26, 72] uT */
				double R = sqrt(rad2);
				double bh2 = R * R - bv * bv;
				if (bh2 >= 100.0) { /* horizontal field >= 10 uT */
					float errs[DADA_MAG_CAL_MAX_PTS];
					uint32_t inliers = 0;
					for (uint32_t i = 0; i < n; i++) {
						double dx = st->cal_m[i][0] - cx;
						double dy = st->cal_m[i][1] - cy;
						double dz = st->cal_m[i][2] - cz;
						double es = fabs(sqrt(dx * dx + dy * dy + dz * dz) - R);
						double ed = fabs((dx * st->cal_u[i][0] + dy * st->cal_u[i][1] + dz * st->cal_u[i][2]) - bv);
						float e = (float)(es > ed ? es : ed);
						errs[i] = e;
						if (e < 10.0f) inliers++;
					}
					/* Insertion sort to find exact median error */
					for (uint32_t i = 1; i < n; i++) {
						float key = errs[i];
						uint32_t j = i;
						while (j > 0 && errs[j - 1] > key) { errs[j] = errs[j - 1]; j--; }
						errs[j] = key;
					}
					float med_err = errs[n / 2u];
					if (med_err < 8.5f && inliers * 10u >= n * 6u) {
						st->mbias_x = (float)cx;
						st->mbias_y = (float)cy;
						st->mbias_z = (float)cz;
						st->est_radius = (float)R;
						st->est_bv = (float)bv;
						st->est_med_err = med_err;
						st->est_inliers = inliers;
						st->online_calibrated = true;
						st->cal_generation++;
						return;
					}
				}
			}
		}
	}

	/* Fallback while spinning flat (2D rotation): use min/max midpoint once X & Y span >= 38 uT. */
	float sx = st->max_m[0] - st->min_m[0];
	float sy = st->max_m[1] - st->min_m[1];
	float sz = st->max_m[2] - st->min_m[2];
	if (!st->online_calibrated && sx >= 38.0f && sy >= 38.0f) {
		st->mbias_x = 0.5f * (st->min_m[0] + st->max_m[0]);
		st->mbias_y = 0.5f * (st->min_m[1] + st->max_m[1]);
		if (sz >= 38.0f) {
			st->mbias_z = 0.5f * (st->min_m[2] + st->max_m[2]);
		}
		st->est_radius = 0.25f * (sx + sy);
		st->have_2d_cal = true;
	}
}

static void
active_mag_bias(const struct dada_motion_fusion9 *st, float bias[3], uint8_t *cal_level)
{
	if (st->have_adsp_bias && st->adsp_cal_status >= 1) {
		bias[0] = st->adsp_bias_x;
		bias[1] = st->adsp_bias_y;
		bias[2] = st->adsp_bias_z;
		*cal_level = st->adsp_cal_status >= 3 ? 2u : (st->adsp_cal_status == 2 ? 1u : 0u);
		return;
	}
	if (st->online_calibrated) {
		bias[0] = st->mbias_x;
		bias[1] = st->mbias_y;
		bias[2] = st->mbias_z;
		*cal_level = 2u;
		return;
	}
	if (st->have_2d_cal) {
		bias[0] = st->mbias_x;
		bias[1] = st->mbias_y;
		bias[2] = st->mbias_z;
		*cal_level = 1u;
		return;
	}
	bias[0] = bias[1] = bias[2] = 0.0f;
	*cal_level = 0u;
}

bool
dada_motion_fusion9_feed_mag(struct dada_motion_fusion9 *st,
    const int32_t mag_milli_ut[3], float cal_mag_out[3])
{
	float mx = (float)mag_milli_ut[0] / 1000.0f;
	float my = (float)mag_milli_ut[1] / 1000.0f;
	float mz = (float)mag_milli_ut[2] / 1000.0f;
	if (!isfinite(mx) || !isfinite(my) || !isfinite(mz)) return false;

	st->raw_mag_x = mx;
	st->raw_mag_y = my;
	st->raw_mag_z = mz;
	st->have_mag = true;

	update_online_cal(st, mx, my, mz);

	float bias[3];
	uint8_t lvl = 0;
	active_mag_bias(st, bias, &lvl);
	if (cal_mag_out) {
		cal_mag_out[0] = mx - bias[0];
		cal_mag_out[1] = my - bias[1];
		cal_mag_out[2] = mz - bias[2];
	}
	return true;
}

/*
 * Build right-handed body -> XMagneticNorthZVertical rotation matrix R from
 * gravity g_body (CoreMotion frame, down = -up) and calibrated magnetic field m_body (uT):
 *   Row 0 (+X_world = Magnetic North): N = normalize(m - (m . U) * U)
 *   Row 1 (+Y_world = Magnetic West):  W = U x N
 *   Row 2 (+Z_world = Vertical Up):    U = normalize(-g_body)
 */
static bool
build_triad_rotmat(const float g_body[3], const float m_body[3], float r[3][3])
{
	float gn = sqrtf(g_body[0] * g_body[0] + g_body[1] * g_body[1] + g_body[2] * g_body[2]);
	if (!(gn > 0.25f)) return false;
	float u[3] = { -g_body[0] / gn, -g_body[1] / gn, -g_body[2] / gn };

	float md = m_body[0] * u[0] + m_body[1] * u[1] + m_body[2] * u[2];
	float n[3] = { m_body[0] - md * u[0], m_body[1] - md * u[1], m_body[2] - md * u[2] };
	float nn = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	if (!(nn > 1.0f)) return false;
	n[0] /= nn; n[1] /= nn; n[2] /= nn;

	float w[3] = {
		u[1] * n[2] - u[2] * n[1],
		u[2] * n[0] - u[0] * n[2],
		u[0] * n[1] - u[1] * n[0],
	};

	r[0][0] = n[0]; r[0][1] = n[1]; r[0][2] = n[2];
	r[1][0] = w[0]; r[1][1] = w[1]; r[1][2] = w[2];
	r[2][0] = u[0]; r[2][1] = u[1]; r[2][2] = u[2];
	return true;
}

static void
rotmat_from_q(const struct dada_motion_fusion9 *st, float r[3][3])
{
	float x = st->qx, y = st->qy, z = st->qz, w = st->qw;
	r[0][0] = 1.0f - 2.0f * (y * y + z * z);
	r[0][1] = 2.0f * (x * y - z * w);
	r[0][2] = 2.0f * (x * z + y * w);
	r[1][0] = 2.0f * (x * y + z * w);
	r[1][1] = 1.0f - 2.0f * (x * x + z * z);
	r[1][2] = 2.0f * (y * z - x * w);
	r[2][0] = 2.0f * (x * z - y * w);
	r[2][1] = 2.0f * (y * z + x * w);
	r[2][2] = 1.0f - 2.0f * (x * x + y * y);
}

bool
dada_motion_fusion9_step(struct dada_motion_fusion9 *st,
    const int32_t gyro_milli_rad_s[3], uint64_t timestamp_ns,
    struct dada_spu9_motion_report *report)
{
	if (!st->have_gravity || !st->have_mag) return false;

	float bias[3];
	uint8_t cal_level = 0u;
	active_mag_bias(st, bias, &cal_level);

	float raw_m[3] = { st->raw_mag_x, st->raw_mag_y, st->raw_mag_z };
	float cal_m[3] = { raw_m[0] - bias[0], raw_m[1] - bias[1], raw_m[2] - bias[2] };
	float cm_norm = sqrtf(cal_m[0] * cal_m[0] + cal_m[1] * cal_m[1] + cal_m[2] * cal_m[2]);
	if (!(cm_norm > 2.0f)) {
		/* Avoid CoreMotion zero-field warning & NaN division */
		cal_m[0] = raw_m[0]; cal_m[1] = raw_m[1]; cal_m[2] = raw_m[2];
		bias[0] = bias[1] = bias[2] = 0.0f;
		cm_norm = sqrtf(cal_m[0] * cal_m[0] + cal_m[1] * cal_m[1] + cal_m[2] * cal_m[2]);
		if (!(cm_norm > 2.0f)) return false;
	}

	float g_meas[3] = { st->grav_x, st->grav_y, st->grav_z };
	if (!st->seeded) {
		float r[3][3], q[4];
		if (!build_triad_rotmat(g_meas, cal_m, r)) return false;
		quat_from_rotmat(r, q);
		st->qx = q[0]; st->qy = q[1]; st->qz = q[2]; st->qw = q[3];
		normalize_q(st);
		st->last_gyro_time_ns = timestamp_ns;
		st->seeded = true;
	}

	float dt = 0.0f;
	if (st->last_gyro_time_ns != 0 && timestamp_ns > st->last_gyro_time_ns) {
		dt = clampf((float)((double)(timestamp_ns - st->last_gyro_time_ns) * 1.0e-9), 0.001f, 0.25f);
	}
	st->last_gyro_time_ns = timestamp_ns;

	float rate[3] = {
		(float)gyro_milli_rad_s[0] / 1000.0f,
		(float)gyro_milli_rad_s[1] / 1000.0f,
		(float)gyro_milli_rad_s[2] / 1000.0f,
	};

	/* Stationary gyro bias tracking (zero-rate update when stillness holds) */
	float rate_norm = sqrtf(rate[0] * rate[0] + rate[1] * rate[1] + rate[2] * rate[2]);
	if (dt > 0.0f && rate_norm < 0.035f) {
		float a = clampf(0.15f * dt, 0.0f, 0.05f);
		st->gbias_x = clampf(st->gbias_x + a * (rate[0] - st->gbias_x), -0.1f, 0.1f);
		st->gbias_y = clampf(st->gbias_y + a * (rate[1] - st->gbias_y), -0.1f, 0.1f);
		st->gbias_z = clampf(st->gbias_z + a * (rate[2] - st->gbias_z), -0.1f, 0.1f);
	}

	/* 1) Gravity complementary correction (pitch/roll) */
	float g_pred[3];
	gravity_from_q(st, g_pred);
	float g_norm = sqrtf(g_meas[0] * g_meas[0] + g_meas[1] * g_meas[1] + g_meas[2] * g_meas[2]);
	float err[3] = { 0.0f, 0.0f, 0.0f };
	if (dt > 0.0f && fabsf(g_norm - 1.0f) < 0.15f) {
		float invg = 1.0f / g_norm;
		float gm[3] = { g_meas[0] * invg, g_meas[1] * invg, g_meas[2] * invg };
		float gerr[3] = {
			gm[1] * g_pred[2] - gm[2] * g_pred[1],
			gm[2] * g_pred[0] - gm[0] * g_pred[2],
			gm[0] * g_pred[1] - gm[1] * g_pred[0],
		};
		err[0] += gerr[0];
		err[1] += gerr[1];
		err[2] += gerr[2];
		st->gbias_x = clampf(st->gbias_x - 0.015f * gerr[0] * dt, -0.1f, 0.1f);
		st->gbias_y = clampf(st->gbias_y - 0.015f * gerr[1] * dt, -0.1f, 0.1f);
		st->gbias_z = clampf(st->gbias_z - 0.015f * gerr[2] * dt, -0.1f, 0.1f);
	}

	/*
	 * 2) Magnetometer yaw correction in world horizontal plane (negative feedback!):
	 * Rotate cal_m into world frame; horizontal magnetic field must align with +X_world (North).
	 */
	if (dt > 0.0f) {
		float r[3][3];
		rotmat_from_q(st, r);
		float mw_x = r[0][0] * cal_m[0] + r[0][1] * cal_m[1] + r[0][2] * cal_m[2];
		float mw_y = r[1][0] * cal_m[0] + r[1][1] * cal_m[1] + r[1][2] * cal_m[2];
		float mh = sqrtf(mw_x * mw_x + mw_y * mw_y);
		if (mh > 5.0f) {
			float yaw_err = -atan2f(mw_y, mw_x);
			float k_mag = 0.85f;
			float yaw_corr = clampf(k_mag * yaw_err, -1.8f, 1.8f);
			err[0] += yaw_corr * r[2][0];
			err[1] += yaw_corr * r[2][1];
			err[2] += yaw_corr * r[2][2];
		}

		float omega[3] = {
			rate[0] - st->gbias_x + err[0],
			rate[1] - st->gbias_y + err[1],
			rate[2] - st->gbias_z + err[2],
		};

		float half_dt = 0.5f * dt;
		float qx = st->qx + half_dt * (st->qw * omega[0] + st->qy * omega[2] - st->qz * omega[1]);
		float qy = st->qy + half_dt * (st->qw * omega[1] + st->qz * omega[0] - st->qx * omega[2]);
		float qz = st->qz + half_dt * (st->qw * omega[2] + st->qx * omega[1] - st->qy * omega[0]);
		float qw = st->qw - half_dt * (st->qx * omega[0] + st->qy * omega[1] + st->qz * omega[2]);
		st->qx = qx; st->qy = qy; st->qz = qz; st->qw = qw;
		normalize_q(st);
	}

	gravity_from_q(st, g_pred);

	/* Compute magnetic heading [0, 360) clockwise from Magnetic North from fused attitude R. */
	float r[3][3];
	rotmat_from_q(st, r);
	float d_north, d_east;
	if (fabsf(r[2][1]) < 0.82f) {
		/* Flat to moderately tilted: heading of top edge (+Y_body) */
		d_north = r[0][1];
		d_east  = -r[1][1];
	} else {
		/* Held upright: heading of rear camera (-Z_body) */
		d_north = -r[0][2];
		d_east  =  r[1][2];
	}
	float hdg = atan2f(d_east, d_north) * RAD_TO_DEG;
	if (hdg < 0.0f) hdg += 360.0f;
	if (hdg >= 360.0f) hdg -= 360.0f;
	st->heading_deg = hdg;
	st->have_heading = true;

	/* Pack exact 100-byte type-2 9-axis SPU packet verified against 23G90 CoreMotion 0x19c6147f8 */
	struct {
		uint8_t  type;
		uint8_t  calibration_level;
		uint16_t status;
		uint64_t client_id;
		uint32_t reserved;
		float    raw_mag_x, raw_mag_y, raw_mag_z;
		float    qx, qy, qz, qw;
		float    rate_x, rate_y, rate_z;
		float    accel_x, accel_y, accel_z;
		float    heading;
		float    heading_accuracy;
		float    mag_bias_x, mag_bias_y, mag_bias_z;
		float    mag_bias_var_x, mag_bias_var_y, mag_bias_var_z;
	} __attribute__((packed)) pkt;

	_Static_assert(sizeof(pkt) == 100, "SPU type-2 9-axis packet must be 100 bytes");
	memset(&pkt, 0, sizeof(pkt));
	pkt.type = SPU_REPORT_TYPE_9AXIS;
	pkt.calibration_level = cal_level;
	pkt.status = SPU_REPORT_STATUS_INITIALIZED;
	pkt.client_id = ++st->sequence;
	pkt.raw_mag_x = raw_m[0];
	pkt.raw_mag_y = raw_m[1];
	pkt.raw_mag_z = raw_m[2];
	pkt.qx = st->qx;
	pkt.qy = st->qy;
	pkt.qz = st->qz;
	pkt.qw = st->qw;
	pkt.rate_x = rate[0] - st->gbias_x;
	pkt.rate_y = rate[1] - st->gbias_y;
	pkt.rate_z = rate[2] - st->gbias_z;
	pkt.accel_x = st->grav_x - g_pred[0];
	pkt.accel_y = st->grav_y - g_pred[1];
	pkt.accel_z = st->grav_z - g_pred[2];
	pkt.heading = hdg;
	pkt.heading_accuracy = (cal_level >= 2u) ? 10.0f : (cal_level == 1u ? 20.0f : 35.0f);
	pkt.mag_bias_x = bias[0];
	pkt.mag_bias_y = bias[1];
	pkt.mag_bias_z = bias[2];
	pkt.mag_bias_var_x = 1.0f;
	pkt.mag_bias_var_y = 1.0f;
	pkt.mag_bias_var_z = 1.0f;

	memcpy(report->bytes, &pkt, sizeof(pkt));
	return true;
}
