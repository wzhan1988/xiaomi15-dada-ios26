/*
 * /dev/annibale-sensors: Xiaomi 15 (dada, SM8750 "sun") ADSP SSC sensor bridge
 * and AppleSPUHIDDevice virtual event/ID control interface.
 *
 * Keeps the exact device path (/dev/annibale-sensors) and ioctl ABI ('S', 1..13)
 * of K90's annibale_sensors.h so upstream tools and userland services remain
 * binary-compatible, while completely disabling K90-specific GPIO bitbang I2C
 * (K90 uses gls6151/stk6a2x; Xiaomi 15 uses AMS TCS3720 + ST LSM6DSV + AKM AK0991X
 * all served over ADSP SSC QMI SNS_CLIENT).
 */
#ifndef _SYS_DADA_SENSORS_H_
#define _SYS_DADA_SENSORS_H_

#include <sys/ioccom.h>
#include <sys/types.h>
#include <stdint.h>

#define ANNIBALE_SENSORS_DEVICE          "/dev/annibale-sensors"
#define DADA_SENSORS_DEVICE              ANNIBALE_SENSORS_DEVICE

/* Apple Vendor HID usage page (0xFF00) usages */
#define HID_PAGE_APPLE_VENDOR            0xff00
#define HID_USAGE_APPLE_ALS              0x0004
#define HID_USAGE_APPLE_PROXIMITY        0x0008

/* Sample source flags (matches input26_service / dada_sensors_service contract). */
#define ANNIBALE_SENSOR_SRC_DEFAULT      (1u << 0)
#define ANNIBALE_SENSOR_SRC_HW_I2C       (1u << 1)
#define ANNIBALE_SENSOR_SRC_ADSP_SSC     (1u << 2)
#define ANNIBALE_SENSOR_SRC_INJECTED     (1u << 3)
#define ANNIBALE_SENSOR_SRC_FRONT_OK     (1u << 4)
#define ANNIBALE_SENSOR_SRC_BACK_OK      (1u << 5)

/* Xiaomi 15 (dada) TCS3720 proximity defaults from sm8750_tcs3720_fb.json (.fac_cal / .hw_cal) */
#define DADA_TCS3720_PROX_OFFSET         50u
#define DADA_TCS3720_PROX_NEAR           140u
#define DADA_TCS3720_PROX_FAR            80u

struct annibale_sensor_sample {
	uint64_t timestamp;             /* mach_absolute_time() of latest update */
	uint32_t als_lux;               /* calibrated ambient light illuminance in lux */
	uint32_t clear_raw;             /* front ALS clear channel raw count */
	uint32_t ir_raw;                /* front ALS IR channel raw count */
	uint32_t prox_raw;              /* proximity raw ADC count */
	uint16_t prox_distance_mm;      /* estimated distance in mm (0 = near, 50 = far) */
	uint8_t  prox_near;             /* 1 = near (detected), 0 = far */
	uint8_t  source_flags;          /* ANNIBALE_SENSOR_SRC_* bitmask */
};

struct annibale_sensors_state {
	struct annibale_sensor_sample sample;
	uint32_t back_als_lux;
	uint32_t prox_crosstalk;
	uint32_t prox_near_thresh;
	uint32_t prox_far_thresh;
	uint32_t als_scale_milli;
	uint32_t front_irq_gpio;
	uint32_t back_irq_gpio;
	uint32_t poll_count;
};

#define ANNIBALE_SENSORS_GET_STATE       _IOR('S', 1, struct annibale_sensors_state)
#define ANNIBALE_SENSORS_SET_STATE       _IOW('S', 2, struct annibale_sensor_sample)
#define ANNIBALE_SENSORS_CALIBRATE       _IOWR('S', 3, struct annibale_sensors_state)

struct annibale_accel_snapshot_v1 {
	uint64_t received_at;           /* AP mach_absolute_time() */
	uint64_t ssc_status;            /* raw SSC status */
	uint32_t sequence;              /* accepted finite SSC samples since boot */
	int32_t sensor_xyz_milli[3];    /* SSC axes: mm/s^2 (accel), mrad/s (gyro), milli-uT (mag) */
};
#define ANNIBALE_SENSORS_GET_ACCEL_V1    _IOR('S', 4, struct annibale_accel_snapshot_v1)

typedef struct annibale_accel_snapshot_v1 annibale_motion_snapshot_v1;
#define ANNIBALE_SENSORS_GET_GYRO_V1     _IOR('S', 5, annibale_motion_snapshot_v1)
#define ANNIBALE_SENSORS_GET_MAG_V1      _IOR('S', 7, annibale_motion_snapshot_v1)

struct annibale_environment_snapshot_v1 {
	struct annibale_sensor_sample sample;
	uint64_t als_received_at;
	uint64_t prox_received_at;
};
#define ANNIBALE_SENSORS_GET_ENVIRONMENT_V1 _IOR('S', 6, struct annibale_environment_snapshot_v1)

struct annibale_environment_edge_v1 {
	uint64_t received_at;
	uint32_t sequence;
	uint32_t near;
};

#define ANNIBALE_ENV_VALID_FRONT_ALS     (1u << 0)
#define ANNIBALE_ENV_VALID_FRONT_IR      (1u << 1)
#define ANNIBALE_ENV_VALID_BACK_RAW      (1u << 2)

struct annibale_environment_snapshot_v2 {
	struct annibale_environment_snapshot_v1 front;
	uint64_t generation;
	uint64_t back_received_at;
	uint32_t back_als_lux;
	uint32_t back_raw;
	uint32_t valid;
	uint32_t edge_count;
	struct annibale_environment_edge_v1 edges[4];
};
#define ANNIBALE_SENSORS_GET_ENVIRONMENT_V2 _IOR('S', 9, struct annibale_environment_snapshot_v2)

struct annibale_motion_snapshot_v2 {
	annibale_motion_snapshot_v1 sample;
	uint64_t ssc_ticks;
	uint64_t flags;
};
#define ANNIBALE_MOTION_HAS_SSC_TICKS    (1ULL << 0)
#define ANNIBALE_SENSORS_GET_ACCEL_V2    _IOR('S', 4, struct annibale_motion_snapshot_v2)
#define ANNIBALE_SENSORS_GET_GYRO_V2     _IOR('S', 5, struct annibale_motion_snapshot_v2)
#define ANNIBALE_SENSORS_GET_MAG_V2      _IOR('S', 8, struct annibale_motion_snapshot_v2)

#define ANNIBALE_SENSORS_SET_SPU_ID      _IOW('S', 10, uint64_t)

struct annibale_spu_event {
	uint64_t registry_id;
	uint32_t length;
	uint8_t data[256];
};
#define ANNIBALE_SENSORS_SPU_EVENT       _IOW('S', 11, struct annibale_spu_event)

#define ANNIBALE_SENSORS_WAIT            _IOWR('S', 12, uint32_t)
#define ANNIBALE_SENSORS_PROX_MODE       _IOW('S', 13, uint32_t)
#define ANNIBALE_SENSORS_GET_MAG_CAL     _IOR('S', 14, struct annibale_motion_snapshot_v2)

#ifdef KERNEL
#ifdef __cplusplus
extern "C" {
#endif
void dada_sensors_init(void);
void dada_sensors_quiesce(void);
void dada_adsp_fastrpc_init(void);
void dada_adsp_fastrpc_quiesce(void);
bool DadaSPUStart(void);
int  dada_spu_set_virtual_id(uint64_t value);
int  dada_spu_post_event(uint64_t registry_id, const void *data, uint32_t length);
int  dada_sensors_accel_xyz(int32_t xyz[3], uint64_t *received_at);
int  dada_sensors_mag_xyz(int32_t xyz[3], uint64_t *received_at);
#ifdef __cplusplus
}
#endif
#endif

#endif /* _SYS_DADA_SENSORS_H_ */
