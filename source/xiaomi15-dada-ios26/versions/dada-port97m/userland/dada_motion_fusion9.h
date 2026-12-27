#ifndef DADA_MOTION_FUSION9_H
#define DADA_MOTION_FUSION9_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Exact 100-byte type-2 9-axis SPU report parsed by iOS 26.6.2 (23G90)
 * CoreMotion CLSensorFusionServiceSPU::populateDeviceMotion (0x19c6147f8)
 * on HID usage page 0xff0c, usage 4 (CLSensorFusionService9AxisSPU).
 */
struct dada_spu9_motion_report {
	uint8_t bytes[100];
};

#define DADA_MAG_CAL_MAX_PTS 96

struct dada_motion_fusion9 {
	/* 9-axis attitude quaternion (body -> XMagneticNorthZVertical world, w last) */
	float qx, qy, qz, qw;
	/* Gyro bias estimate (rad/s) */
	float gbias_x, gbias_y, gbias_z;
	/* Latest measured gravity in CoreMotion frame (-accel / g) */
	float grav_x, grav_y, grav_z;
	float grav_norm;
	/* Latest raw magnetic field in body frame (uT) */
	float raw_mag_x, raw_mag_y, raw_mag_z;
	/* Hard-iron bias estimate (uT) */
	float mbias_x, mbias_y, mbias_z;
	/* ADSP sns_mag_cal bias if available */
	float adsp_bias_x, adsp_bias_y, adsp_bias_z;
	uint8_t adsp_cal_status;
	bool have_adsp_bias;

	/* Spatially-uniform (mag, up_unit) buffer for gravity-constrained 5x5 IRLS calibration */
	float cal_m[DADA_MAG_CAL_MAX_PTS][3];
	float cal_u[DADA_MAG_CAL_MAX_PTS][3];
	uint32_t cal_pts_count;
	uint32_t cal_next_evict;
	float min_m[3], max_m[3];
	float min_u[3], max_u[3];
	bool have_minmax;
	bool have_2d_cal;
	bool online_calibrated;
	float est_radius;
	float est_bv;
	float est_med_err;
	uint32_t est_inliers;
	uint32_t cal_generation;

	/* Latest magnetic heading (degrees [0, 360)) */
	float heading_deg;
	bool have_heading;

	uint64_t last_gyro_time_ns;
	uint64_t sequence;
	bool have_gravity;
	bool have_mag;
	bool seeded;
};

void dada_motion_fusion9_reset(struct dada_motion_fusion9 *st);
void dada_motion_fusion9_load_bias(struct dada_motion_fusion9 *st, const char *path);
void dada_motion_fusion9_save_bias(const struct dada_motion_fusion9 *st, const char *path);
void dada_motion_fusion9_set_adsp_bias(struct dada_motion_fusion9 *st,
    const int32_t bias_milli_ut[3], uint64_t status);
bool dada_motion_fusion9_feed_accel(struct dada_motion_fusion9 *st,
    const int32_t accel_milli_mps2[3]);
bool dada_motion_fusion9_feed_mag(struct dada_motion_fusion9 *st,
    const int32_t mag_milli_ut[3], float cal_mag_out[3]);
bool dada_motion_fusion9_step(struct dada_motion_fusion9 *st,
    const int32_t gyro_milli_rad_s[3], uint64_t timestamp_ns,
    struct dada_spu9_motion_report *report);

#endif
