/*
 * dada-sensors-service: standalone sensor-only HID LaunchDaemon for Xiaomi 15 (dada).
 *
 * Adapted from hackios-xnu-userland's input26_service.c + input26_mag.c for
 * coexistence with dada's libredwood26.dylib (inject26.c):
 *   - Does NOT open /dev/redwood-touch or create touch/button HID services
 *     (libredwood26.dylib inside backboardd owns touch, buttons, and D123 tap-to-wake).
 *   - Publishes Proximity (0xff00/0x08), ALS (0xff00/0x04, gated on real SSC/injected
 *     data), Accelerometer (0xff00/0x03), Gyroscope (0xff00/0x09), Magnetometer
 *     (0xff00/0x0a), Device Orientation (0x20/0x8a), and the 8 AppleSPU motion
 *     services (0xff0c/{4,8,26,20,1,7,3,5}) bound to DadaSPU.cpp via
 *     ANNIBALE_SENSORS_SET_SPU_ID + ANNIBALE_SENSORS_SPU_EVENT.
 *   - Runs K90's 6-axis complementary fusion (input26_motion_fusion.c) to feed
 *     52-byte type-3 reports to CoreMotion's CLSensorFusionServiceSPU.
 *
 * Xiaomi 15 IMU/Mag orientation remap (boot-arg dada_imu_orient=<0|1|2>):
 *   0 (default): Identity (+x, +y, +z) — ADSP qsh_process already applies
 *                sm8750_lsm6dsv_0.json (.orient: +y, -x, +z) and sm8750_ak991x_0.json
 *                (.orient: -y, +x, +z) before emitting SNS_STD_SENSOR_EVENT.
 *   1:           Raw chip -> Android body frame using Xiaomi 15 .orient matrices:
 *                  LSM6DSV (accel/gyro): (+y, -x, +z), det = +1 (right-handed)
 *                  AK0991X (mag):        (-y, +x, +z), det = +1 (right-handed)
 *                Use ONLY if live 6-face check shows ADSP emitted raw un-oriented chip axes.
 *   2:           K80 Pro (miro) remap (-y, -x, -z), det = +1 (diagnostic comparison only).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "dada_sensors.h"
#include "dada_motion_fusion9.h"
#include "input26_motion_fusion.h"

static void
say(const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n > 0) {
		write(STDERR_FILENO, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
	}
}

/* Private IOKit HID APIs (verified against iOS 26 / 23G90 dyld shared cache). */
typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystemClient *IOHIDEventSystemClientRef;
typedef struct __IOHIDServiceClient *IOHIDServiceClientRef;

struct virtual_service_callbacks {
	uint64_t version;
	void (*notification)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, CFDictionaryRef property);
	Boolean (*setProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value);
	CFTypeRef (*copyProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key);
	IOHIDEventRef (*copyEvent)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, IOHIDEventRef matching, uint32_t options);
	int (*setOutputEvent)(void *target, void *refcon, IOHIDServiceClientRef service, IOHIDEventRef event);
	CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, IOHIDServiceClientRef service, CFDictionaryRef matching);
};

extern IOHIDEventSystemClientRef IOHIDEventSystemClientCreateWithType(CFAllocatorRef allocator, int type, CFDictionaryRef attributes);
extern void IOHIDEventSystemClientScheduleWithDispatchQueue(IOHIDEventSystemClientRef client, dispatch_queue_t queue);
extern void IOHIDEventSystemClientUnscheduleFromDispatchQueue(IOHIDEventSystemClientRef client, dispatch_queue_t queue);
extern CFTypeRef IOHIDServiceClientGetRegistryID(IOHIDServiceClientRef service);
extern IOHIDServiceClientRef IOHIDVirtualServiceClientCreateWithCallbacks(IOHIDEventSystemClientRef client, CFDictionaryRef attributes,
    const struct virtual_service_callbacks *callbacks, void *target, void *refcon);
extern Boolean IOHIDVirtualServiceClientRemove(IOHIDServiceClientRef service);
extern Boolean IOHIDVirtualServiceClientDispatchEvent(IOHIDServiceClientRef service, IOHIDEventRef event);
extern IOHIDEventRef IOHIDEventCreateAmbientLightSensorEvent(CFAllocatorRef allocator, uint64_t time, uint32_t level, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateProximtyEvent(CFAllocatorRef allocator, uint64_t time, uint32_t detection_mask, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateAccelerometerEvent(CFAllocatorRef allocator, uint64_t time, double x, double y, double z, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateGyroEvent(CFAllocatorRef allocator, uint64_t time, double x, double y, double z, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateCompassEvent(CFAllocatorRef allocator, uint64_t time, double x, double y, double z, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateDeviceOrientationEventWithUsage(CFAllocatorRef allocator, uint64_t time, uint32_t usage, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateVendorDefinedEvent(CFAllocatorRef allocator, uint64_t time, uint32_t usage_page, uint32_t usage,
    uint32_t version, const uint8_t *data, uint32_t size, uint32_t options);
extern CFDataRef IOHIDEventCreateData(CFAllocatorRef allocator, IOHIDEventRef event);
extern void IOHIDEventAppendEvent(IOHIDEventRef parent, IOHIDEventRef child, uint32_t options);
extern void IOHIDEventSetIntegerValue(IOHIDEventRef event, uint32_t field, CFIndex value);
extern void IOHIDEventSetFloatValue(IOHIDEventRef event, uint32_t field, double value);

#define HID_CLIENT_SIMPLE               4
#define HID_USAGE_APPLE_ACCEL           0x0003
#define HID_USAGE_APPLE_GYRO            0x0009
#define HID_USAGE_APPLE_MAG             0x000a
#define HID_PAGE_SENSOR                 0x20
#define HID_USAGE_DEVICE_ORIENTATION    0x8a
#define HID_PAGE_SPU_MOTION             0xff0c
#define HID_EVENT_TYPE_ORIENTATION      10
#define HID_EVENT_TYPE_ALS              12
#define HID_EVENT_TYPE_ACCEL            13
#define HID_EVENT_TYPE_PROXIMITY        14
#define HID_EVENT_TYPE_GYRO             20
#define HID_EVENT_TYPE_MAG              21

#define FIELD_IS_BUILT_IN               0x4
#define FIELD_ALS_RAW_CH0               0xc0001
#define FIELD_ALS_RAW_CH1               0xc0002
#define FIELD_ALS_BRIGHTNESS_CHANGED    0xc0005
#define FIELD_ALS_ILLUMINANCE           0xc000b
#define PROXIMITY_MASK_NEAR             0x440
#define SENSOR_SRC_ALS_PUBLISH          (ANNIBALE_SENSOR_SRC_HW_I2C | ANNIBALE_SENSOR_SRC_ADSP_SSC | ANNIBALE_SENSOR_SRC_INJECTED)

/* ---- Xiaomi 15 right-handed orthogonal axis remap ------------------------------------------- */

static int dada_imu_orient_mode = 0;

static void
dada_remap_imu(int32_t xyz[3])
{
	int32_t ox = xyz[0], oy = xyz[1], oz = xyz[2];

	if (dada_imu_orient_mode == 0) {
		/*
		 * Xiaomi 15 (dada) 6-face verified raw LSM6DSV ADSP SSC -> Android/iOS body frame:
		 * Qualcomm sm8750_lsm6dsv_0.json .orient (x="+y", y="-x", z="+z") expresses body->chip,
		 * so the exact inverse chip->body transform is (-oy, +ox, +oz), det = +1 (right-handed).
		 * Verified against Test #10 raw ADSP log & Android ground truth:
		 *   Flat face-up:   raw ( 0.0,  0.0, +9.8) -> ( 0.0,  0.0, +9.8) -> ori=5
		 *   Portrait up:    raw (+9.7,  0.0,  0.0) -> ( 0.0, +9.7,  0.0) -> ori=1
		 *   Landscape left: raw ( 0.0, -9.7,  0.0) -> (+9.7,  0.0,  0.0) -> ori=3
		 *   Landscape right:raw ( 0.0, +9.7,  0.0) -> (-9.7,  0.0,  0.0) -> ori=4
		 *   Upside down:    raw (-9.7,  0.0,  0.0) -> ( 0.0, -9.7,  0.0) -> ori=2
		 */
		xyz[0] = -oy;
		xyz[1] = ox;
		xyz[2] = oz;
	} else if (dada_imu_orient_mode == 1) {
		/* Diagnostic: (+oy, -ox, +oz), det = +1 */
		xyz[0] = oy;
		xyz[1] = -ox;
		xyz[2] = oz;
	} else if (dada_imu_orient_mode == 2) {
		/* Diagnostic: K80 Pro (miro) remap (-y, -x, -z), det = +1 */
		xyz[0] = -oy;
		xyz[1] = -ox;
		xyz[2] = -oz;
	}
	/* mode 3 = raw identity (+x, +y, +z) */
}

static void
dada_remap_mag(int32_t xyz[3])
{
	int32_t ox = xyz[0], oy = xyz[1], oz = xyz[2];

	if (dada_imu_orient_mode == 0) {
		/* Inverse of sm8750_ak991x_0.json .orient (x="-y", y="+x", z="+z"): (+oy, -ox, +oz), det = +1 */
		xyz[0] = oy;
		xyz[1] = -ox;
		xyz[2] = oz;
	} else if (dada_imu_orient_mode == 1) {
		xyz[0] = -oy;
		xyz[1] = ox;
		xyz[2] = oz;
	}
}

/* ---- Timebase & service state --------------------------------------------------------------- */

struct service {
	CFDictionaryRef properties;
	CFMutableDictionaryRef dynamic_properties;
	uint32_t sensor_event_type;
	uint16_t spu_usage;
};

static pthread_mutex_t prop_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int64_t report_interval_us[3] = { -1, -1, -1 }; /* 0=accel, 1=gyro, 2=mag */
static uint64_t last_dispatch_us[3];
static _Atomic int64_t spu6_report_interval_us = -1;
static uint64_t spu6_last_dispatch_us;
static uint64_t spu6_registry_id;
static struct input26_motion_fusion spu6_fusion;
static struct input26_spu_motion_report spu6_report;
static uint64_t spu6_report_ts, spu6_dispatched_seq;
static uint32_t spu6_dispatch_count;

static _Atomic int64_t spu9_report_interval_us = -1;
static uint64_t spu9_last_dispatch_us;
static uint64_t spu9_registry_id;
static struct dada_motion_fusion9 spu9_fusion;
static struct dada_spu9_motion_report spu9_report;
static uint64_t spu9_report_ts, spu9_dispatched_seq;
static uint32_t spu9_dispatch_count;
static const char *const mag_bias_path = "/private/var/dada/mag_bias.bin";

static struct annibale_motion_snapshot_v2 cached_accel, cached_gyro, cached_mag;
static bool valid_accel, valid_gyro, valid_mag;
static int cached_orientation = 1;
static uint64_t cached_orientation_ts, last_orientation_dispatch_us;
static bool valid_orientation;
static struct annibale_environment_snapshot_v2 cached_env;
static bool valid_env;
static _Atomic uint32_t prox_detection_mode = 0;

static IOHIDServiceClientRef prox_svc, als_svc, accel_svc, gyro_svc, mag_svc, orient_svc;
static IOHIDServiceClientRef aux_svcs[8];
static int sensors_fd = -1;

static uint64_t
ticks_to_ns(uint64_t ticks)
{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) mach_timebase_info(&tb);
	return ticks * tb.numer / tb.denom;
}

static uint64_t
now_us(void)
{
	return ticks_to_ns(mach_absolute_time()) / 1000ULL;
}

static CFNumberRef
cf_int(int v)
{
	return CFNumberCreate(NULL, kCFNumberIntType, &v);
}

static IOHIDEventRef
make_accel_event(const struct annibale_motion_snapshot_v2 *s)
{
	/* Android specific force (+g up) -> Apple CoreMotion (-g up). */
	double x = -(double)s->sample.sensor_xyz_milli[0] / 1000.0 / 9.80665;
	double y = -(double)s->sample.sensor_xyz_milli[1] / 1000.0 / 9.80665;
	double z = -(double)s->sample.sensor_xyz_milli[2] / 1000.0 / 9.80665;
	IOHIDEventRef ev = IOHIDEventCreateAccelerometerEvent(NULL, s->sample.received_at, x, y, z, 0);
	if (ev) {
		IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
		IOHIDEventSetIntegerValue(ev, 0xd0003, 0);
	}
	return ev;
}

static IOHIDEventRef
make_gyro_event(const struct annibale_motion_snapshot_v2 *s)
{
	double x = (double)s->sample.sensor_xyz_milli[0] / 1000.0;
	double y = (double)s->sample.sensor_xyz_milli[1] / 1000.0;
	double z = (double)s->sample.sensor_xyz_milli[2] / 1000.0;
	IOHIDEventRef ev = IOHIDEventCreateGyroEvent(NULL, s->sample.received_at, x, y, z, 0);
	if (ev) IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
	return ev;
}

static IOHIDEventRef
make_mag_event(const struct annibale_motion_snapshot_v2 *s)
{
	double x = (double)s->sample.sensor_xyz_milli[0] / 1000.0;
	double y = (double)s->sample.sensor_xyz_milli[1] / 1000.0;
	double z = (double)s->sample.sensor_xyz_milli[2] / 1000.0;
	IOHIDEventRef ev = IOHIDEventCreateCompassEvent(NULL, s->sample.received_at, x, y, z, 0);
	if (ev) IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
	return ev;
}

static IOHIDEventRef
make_orient_event(int orientation, uint64_t ts)
{
	uint64_t stamp = ts ? ts : mach_absolute_time();
	IOHIDEventRef ev = IOHIDEventCreateDeviceOrientationEventWithUsage(NULL, stamp, 0x64u + (uint32_t)orientation, 0);
	if (!ev) return NULL;
	IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
	IOHIDEventRef child = IOHIDEventCreateVendorDefinedEvent(NULL, stamp, 0xff15, 2, 0,
	    (const uint8_t *)&stamp, sizeof(stamp), 0);
	if (child) { IOHIDEventAppendEvent(ev, child, 0); CFRelease(child); }
	return ev;
}

static IOHIDEventRef
make_als_event(const struct annibale_sensor_sample *s, uint64_t ts)
{
	IOHIDEventRef ev = IOHIDEventCreateAmbientLightSensorEvent(NULL, ts ? ts : mach_absolute_time(), s->als_lux, 0);
	if (!ev) return NULL;
	IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
	IOHIDEventSetIntegerValue(ev, FIELD_ALS_RAW_CH0, (CFIndex)s->clear_raw);
	IOHIDEventSetIntegerValue(ev, FIELD_ALS_RAW_CH1, (CFIndex)s->ir_raw);
	IOHIDEventSetIntegerValue(ev, FIELD_ALS_BRIGHTNESS_CHANGED, 1);
	IOHIDEventSetFloatValue(ev, FIELD_ALS_ILLUMINANCE, (double)s->als_lux);
	return ev;
}

static IOHIDEventRef
make_prox_event(uint64_t ts, bool near)
{
	IOHIDEventRef ev = IOHIDEventCreateProximtyEvent(NULL, ts ? ts : mach_absolute_time(), near ? PROXIMITY_MASK_NEAR : 0u, 0);
	if (ev) IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
	return ev;
}

/* ---- Virtual service callbacks -------------------------------------------------------------- */

static dispatch_semaphore_t probe_reset_sem;

static void
probe_notify(__unused void *t, __unused void *rc, __unused IOHIDServiceClientRef s, uint32_t type, __unused CFDictionaryRef p)
{
	if (type == 5 && probe_reset_sem != NULL) {
		dispatch_semaphore_signal(probe_reset_sem);
	}
}

static const struct virtual_service_callbacks probe_vcallbacks = {
	.version = 2,
	.notification = probe_notify,
};

/*
 * iOS 26 (23G90) backboardd resets HID virtual services once during early startup.
 * Services registered before that reset are torn down and subsequent creates on the
 * same client fail. Register a throwaway probe service and wait briefly for reset
 * (type == 5) before building the real sensor & SPU services on a fresh client.
 */
static void
wait_for_hid_service_reset(void)
{
	dispatch_queue_t q = dispatch_queue_create("com.redwood.sensors.probe", DISPATCH_QUEUE_SERIAL);
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);
	IOHIDEventSystemClientRef client = NULL;
	IOHIDServiceClientRef svc = NULL;
	if (!q || !sem) {
		if (sem) dispatch_release(sem);
		if (q) dispatch_release(q);
		return;
	}
	for (int attempt = 0; attempt < 400 && client == NULL; attempt++) {
		client = IOHIDEventSystemClientCreateWithType(NULL, HID_CLIENT_SIMPLE, NULL);
		if (!client) { usleep(20000); continue; }
		IOHIDEventSystemClientScheduleWithDispatchQueue(client, q);
		CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFNumberRef pnum = cf_int(0xff00), unum = cf_int(0xfd);
		CFArrayRef pairs = NULL;
		if (props && pair && pnum && unum) {
			CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), pnum);
			CFDictionarySetValue(pair, CFSTR("DeviceUsage"), unum);
			pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
		}
		if (pairs) {
			CFDictionarySetValue(props, CFSTR("PrimaryUsagePage"), pnum);
			CFDictionarySetValue(props, CFSTR("PrimaryUsage"), unum);
			CFDictionarySetValue(props, CFSTR("DeviceUsagePairs"), pairs);
			CFDictionarySetValue(props, CFSTR("Built-In"), kCFBooleanTrue);
			CFDictionarySetValue(props, CFSTR("Manufacturer"), CFSTR("dada"));
			CFDictionarySetValue(props, CFSTR("Product"), CFSTR("Dada HID probe"));
			CFDictionarySetValue(props, CFSTR("Transport"), CFSTR("SPI"));
			probe_reset_sem = sem;
			svc = IOHIDVirtualServiceClientCreateWithCallbacks(client, props, &probe_vcallbacks, NULL, NULL);
		}
		if (pairs) CFRelease(pairs);
		if (pnum) CFRelease(pnum);
		if (unum) CFRelease(unum);
		if (pair) CFRelease(pair);
		if (props) CFRelease(props);
		if (!svc) {
			probe_reset_sem = NULL;
			IOHIDEventSystemClientUnscheduleFromDispatchQueue(client, q);
			CFRelease(client);
			client = NULL;
			usleep(20000);
		}
	}
	if (client) {
		bool saw_reset = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC)) == 0;
		probe_reset_sem = NULL;
		if (svc && !saw_reset) IOHIDVirtualServiceClientRemove(svc);
		IOHIDEventSystemClientUnscheduleFromDispatchQueue(client, q);
		CFRelease(client);
		say("dada-sensors-service: HID probe done (saw_reset=%d)\n", saw_reset ? 1 : 0);
		if (saw_reset) usleep(20000);
	}
	dispatch_release(sem);
	dispatch_release(q);
}

static void
cb_notify(__unused void *t, __unused void *rc, __unused IOHIDServiceClientRef s, uint32_t type, __unused CFDictionaryRef p)
{
	if (type == 5) {
		/* backboardd reset/restarted its HID server; exit immediately so launchd respawns us cleanly. */
		static const char msg[] = "dada-sensors-service: HID service reset (type=5); exiting for restart\n";
		write(STDERR_FILENO, msg, sizeof(msg) - 1);
		_exit(1);
	}
}

static Boolean
cb_set_prop(__unused void *t, void *rc, IOHIDServiceClientRef s, CFStringRef key, CFTypeRef val)
{
	struct service *srv = rc;
	if (!srv || !key) return true;
	if (CFEqual(key, CFSTR("ReportInterval")) && val && CFGetTypeID(val) == CFNumberGetTypeID()) {
		double asked = -1.0;
		if (CFNumberGetValue((CFNumberRef)val, kCFNumberDoubleType, &asked) && asked >= 0.0 && asked < 4294967295.0) {
			int64_t iv = (int64_t)asked;
			if (srv->sensor_event_type == HID_EVENT_TYPE_ACCEL) {
				atomic_store(&report_interval_us[0], iv);
				say("dada-sensors-service: accel ReportInterval=%.0fus\n", asked);
			} else if (srv->sensor_event_type == HID_EVENT_TYPE_GYRO) {
				atomic_store(&report_interval_us[1], iv);
				say("dada-sensors-service: gyro ReportInterval=%.0fus\n", asked);
			} else if (srv->sensor_event_type == HID_EVENT_TYPE_MAG) {
				atomic_store(&report_interval_us[2], iv);
				say("dada-sensors-service: mag ReportInterval=%.0fus\n", asked);
			} else if (srv->spu_usage == 5) {
				atomic_store(&spu6_report_interval_us, iv);
				say("dada-sensors-service: spu6 ReportInterval=%.0fus\n", asked);
			} else if (srv->spu_usage == 4) {
				atomic_store(&spu9_report_interval_us, iv);
				say("dada-sensors-service: spu9 ReportInterval=%.0fus\n", asked);
			}
		}
	} else if (CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) && val &&
	    CFGetTypeID(val) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)val)) {
		say("dada-sensors-service: DeviceOpenedByEventSystem svc=%p type=%u spu=%u\n",
		    (void *)s, srv->sensor_event_type, srv->spu_usage);
	} else if (CFEqual(key, CFSTR("DetectionMode")) && srv->sensor_event_type == HID_EVENT_TYPE_PROXIMITY &&
	    val && CFGetTypeID(val) == CFNumberGetTypeID()) {
		int32_t mode = 0;
		if (CFNumberGetValue((CFNumberRef)val, kCFNumberSInt32Type, &mode)) {
			uint32_t m = (uint32_t)mode;
			atomic_store(&prox_detection_mode, m);
			if (sensors_fd >= 0) (void)ioctl(sensors_fd, ANNIBALE_SENSORS_PROX_MODE, &m);
			say("dada-sensors-service: proximity DetectionMode=%#x\n", m);
		}
	}
	pthread_mutex_lock(&prop_lock);
	if (srv->dynamic_properties && val) CFDictionarySetValue(srv->dynamic_properties, key, val);
	pthread_mutex_unlock(&prop_lock);
	return true;
}

static CFTypeRef
cb_copy_prop(__unused void *t, void *rc, __unused IOHIDServiceClientRef s, CFStringRef key)
{
	struct service *srv = rc;
	CFTypeRef v = NULL;
	if (!srv || !key) return NULL;
	pthread_mutex_lock(&prop_lock);
	if (srv->dynamic_properties) v = CFDictionaryGetValue(srv->dynamic_properties, key);
	if (!v && srv->properties) v = CFDictionaryGetValue(srv->properties, key);
	if (v) CFRetain(v);
	pthread_mutex_unlock(&prop_lock);
	return v;
}

static IOHIDEventRef
cb_copy_event(__unused void *t, void *rc, __unused IOHIDServiceClientRef s, uint32_t type, __unused IOHIDEventRef m, __unused uint32_t opt)
{
	struct service *srv = rc;
	if (!srv) return NULL;
	pthread_mutex_lock(&state_lock);
	IOHIDEventRef ev = NULL;
	if (type == HID_EVENT_TYPE_ACCEL && valid_accel) ev = make_accel_event(&cached_accel);
	else if (type == HID_EVENT_TYPE_GYRO && valid_gyro) ev = make_gyro_event(&cached_gyro);
	else if (type == HID_EVENT_TYPE_MAG && valid_mag) ev = make_mag_event(&cached_mag);
	else if (type == HID_EVENT_TYPE_ORIENTATION && valid_orientation) ev = make_orient_event(cached_orientation, cached_orientation_ts);
	else if (type == HID_EVENT_TYPE_ALS && valid_env && (cached_env.front.sample.source_flags & SENSOR_SRC_ALS_PUBLISH))
		ev = make_als_event(&cached_env.front.sample, cached_env.front.als_received_at);
	else if (type == HID_EVENT_TYPE_PROXIMITY && valid_env && cached_env.front.prox_received_at)
		ev = make_prox_event(cached_env.front.prox_received_at, cached_env.front.sample.prox_near != 0);
	pthread_mutex_unlock(&state_lock);
	return ev;
}

static const struct virtual_service_callbacks vcallbacks = {
	.version = 2,
	.notification = cb_notify,
	.setProperty = cb_set_prop,
	.copyProperty = cb_copy_prop,
	.copyEvent = cb_copy_event,
};

static uint64_t
get_reg_id(IOHIDServiceClientRef svc)
{
	CFTypeRef v = svc ? IOHIDServiceClientGetRegistryID(svc) : NULL;
	long long id = 0;
	if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &id);
	return (uint64_t)id;
}

static void
bind_spu_id(uint64_t id, const char *label)
{
	if (id == 0 || sensors_fd < 0) return;
	int r = ioctl(sensors_fd, ANNIBALE_SENSORS_SET_SPU_ID, &id);
	say("dada-sensors-service: SPU bind %s id=%llu rc=%d\n", label, (unsigned long long)id, r);
}

static IOHIDServiceClientRef
create_sensor_service(IOHIDEventSystemClientRef client, const char *product, int page, int usage, uint32_t ev_type, uint16_t spu_u)
{
	struct service *srv = calloc(1, sizeof(*srv));
	CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFStringRef pname = CFStringCreateWithCString(NULL, product, kCFStringEncodingUTF8);
	CFNumberRef pnum = cf_int(page), unum = cf_int(usage), zero = cf_int(0);
	CFArrayRef pairs;

	CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), pnum);
	CFDictionarySetValue(pair, CFSTR("DeviceUsage"), unum);
	pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
	CFDictionarySetValue(props, CFSTR("PrimaryUsagePage"), pnum);
	CFDictionarySetValue(props, CFSTR("PrimaryUsage"), unum);
	CFDictionarySetValue(props, CFSTR("DeviceUsagePage"), pnum);
	CFDictionarySetValue(props, CFSTR("DeviceUsage"), unum);
	CFDictionarySetValue(props, CFSTR("DeviceUsagePairs"), pairs);
	CFDictionarySetValue(props, CFSTR("Built-In"), kCFBooleanTrue);
	CFDictionarySetValue(props, CFSTR("Manufacturer"), CFSTR("dada"));
	CFDictionarySetValue(props, CFSTR("Product"), pname);
	CFDictionarySetValue(props, CFSTR("VendorID"), zero);
	CFDictionarySetValue(props, CFSTR("ProductID"), zero);

	if (page == HID_PAGE_SPU_MOTION ||
	    (page == HID_PAGE_APPLE_VENDOR && (usage == HID_USAGE_APPLE_ACCEL || usage == HID_USAGE_APPLE_GYRO)) ||
	    (page == HID_PAGE_SENSOR && usage == HID_USAGE_DEVICE_ORIENTATION)) {
		CFMutableDictionaryRef plugins = CFDictionaryCreateMutable(NULL, 3,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		if (plugins) {
			CFDictionarySetValue(plugins, CFSTR("7ACF5332-1A35-4893-87CB-BA64E1887FAE"),
			    CFSTR("/redwood/lib/AppleSPULib.plugin"));
			CFDictionarySetValue(plugins, CFSTR("3BC5CC87-845E-48AB-A9C2-9436001BA68A"),
			    CFSTR("/redwood/lib/AppleSPULib.plugin"));
			CFDictionarySetValue(plugins, CFSTR("0B842ADD-C395-4352-95F6-6585EB515623"),
			    CFSTR("/redwood/lib/IOHIDLib.plugin"));
			CFDictionarySetValue(props, CFSTR("IOCFPlugInTypes"), plugins);
			CFRelease(plugins);
		}
		CFDictionarySetValue(props, CFSTR("Transport"), CFSTR("SPU"));
	} else {
		CFDictionarySetValue(props, CFSTR("Transport"), CFSTR("SPI"));
	}
	if (page == HID_PAGE_APPLE_VENDOR && usage == HID_USAGE_APPLE_PROXIMITY) {
		CFNumberRef top = cf_int(1);
		if (top) {
			CFDictionarySetValue(props, CFSTR("Placement"), top);
			CFRelease(top);
		}
	}

	srv->properties = props;
	srv->dynamic_properties = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	srv->sensor_event_type = ev_type;
	srv->spu_usage = spu_u;

	IOHIDServiceClientRef svc = IOHIDVirtualServiceClientCreateWithCallbacks(client, props, &vcallbacks, NULL, srv);
	if (!svc) {
		say("dada-sensors-service: FAILED to create HID service '%s' (page=%#x usage=%#x)\n", product, page, usage);
	}
	CFRelease(pair); CFRelease(pairs); CFRelease(pname); CFRelease(pnum); CFRelease(unum); CFRelease(zero);
	return svc;
}

static bool
dispatch_due(int idx)
{
	int64_t iv = atomic_load(&report_interval_us[idx]);
	if (iv == 0) return false;
	if (iv < 0) return true;
	uint64_t now = now_us();
	if (now - last_dispatch_us[idx] < (uint64_t)iv) return false;
	last_dispatch_us[idx] = now;
	return true;
}

static int
orientation_from_accel(const struct annibale_motion_snapshot_v2 *s, int prev)
{
	int x = s->sample.sensor_xyz_milli[0], y = s->sample.sensor_xyz_milli[1], z = s->sample.sensor_xyz_milli[2];
	int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, az = z < 0 ? -z : z;
	if (az > 7800 && az > ax + 1200 && az > ay + 1200) return z > 0 ? 5 : 6;
	if (ax > ay + 1200 && ax > 4000) return x > 0 ? 3 : 4;
	if (ay > ax + 1200 && ay > 4000) return y >= 0 ? 1 : 2;
	return prev ? prev : (y >= 0 ? 1 : 2);
}

static void
dispatch_spu6(void)
{
	IOHIDServiceClientRef svc = aux_svcs[7];
	if (!svc || spu6_fusion.sequence == 0 || spu6_fusion.sequence == spu6_dispatched_seq) return;
	int64_t iv = atomic_load(&spu6_report_interval_us);
	if (iv == 0) return;
	if (iv > 0) {
		uint64_t now = now_us();
		if (spu6_last_dispatch_us && now - spu6_last_dispatch_us < (uint64_t)iv) return;
		spu6_last_dispatch_us = now;
	}
	IOHIDEventRef ev = IOHIDEventCreateVendorDefinedEvent(NULL, spu6_report_ts,
	    HID_PAGE_SPU_MOTION, 5, 0, spu6_report.bytes, 52, 0);
	if (!ev) return;
	IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);

	CFDataRef ser = IOHIDEventCreateData(NULL, ev);
	if (ser && sensors_fd >= 0 && spu6_registry_id != 0) {
		CFIndex len = CFDataGetLength(ser);
		if (len > 0 && len <= (CFIndex)sizeof(((struct annibale_spu_event *)0)->data)) {
			struct annibale_spu_event post;
			post.registry_id = spu6_registry_id;
			post.length = (uint32_t)len;
			memcpy(post.data, CFDataGetBytePtr(ser), (size_t)len);
			(void)ioctl(sensors_fd, ANNIBALE_SENSORS_SPU_EVENT, &post);
		}
	}
	if (ser) CFRelease(ser);
	(void)IOHIDVirtualServiceClientDispatchEvent(svc, ev);
	CFRelease(ev);
	spu6_dispatched_seq = spu6_fusion.sequence;
	if (spu6_dispatch_count++ == 0) {
		say("dada-sensors-service: spu6 first report dispatched (seq=%llu)\n", (unsigned long long)spu6_dispatched_seq);
	}
}

static void
dispatch_spu9(void)
{
	IOHIDServiceClientRef svc = aux_svcs[0];
	if (!svc || spu9_fusion.sequence == 0 || spu9_fusion.sequence == spu9_dispatched_seq) return;
	int64_t iv = atomic_load(&spu9_report_interval_us);
	if (iv == 0) return;
	if (iv > 0) {
		uint64_t now = now_us();
		if (spu9_last_dispatch_us && now - spu9_last_dispatch_us < (uint64_t)iv) return;
		spu9_last_dispatch_us = now;
	}
	IOHIDEventRef ev = IOHIDEventCreateVendorDefinedEvent(NULL, spu9_report_ts,
	    HID_PAGE_SPU_MOTION, 4, 0, spu9_report.bytes, 100, 0);
	if (!ev) return;
	IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);

	CFDataRef ser = IOHIDEventCreateData(NULL, ev);
	CFIndex ser_len = 0;
	if (ser && sensors_fd >= 0 && spu9_registry_id != 0) {
		ser_len = CFDataGetLength(ser);
		if (ser_len > 0 && ser_len <= (CFIndex)sizeof(((struct annibale_spu_event *)0)->data)) {
			struct annibale_spu_event post;
			post.registry_id = spu9_registry_id;
			post.length = (uint32_t)ser_len;
			memcpy(post.data, CFDataGetBytePtr(ser), (size_t)ser_len);
			(void)ioctl(sensors_fd, ANNIBALE_SENSORS_SPU_EVENT, &post);
		}
	}
	if (ser) CFRelease(ser);
	(void)IOHIDVirtualServiceClientDispatchEvent(svc, ev);
	CFRelease(ev);
	spu9_dispatched_seq = spu9_fusion.sequence;
	if (spu9_dispatch_count++ == 0) {
		say("dada-sensors-service: spu9 first report dispatched (seq=%llu ser=%ld hdg=%.1f)\n",
		    (unsigned long long)spu9_dispatched_seq, (long)ser_len, (double)spu9_fusion.heading_deg);
	}
}

static void
ensure_sensor_store_dirs(void)
{
	static const char *const dirs[] = {
		"/private/var/dada",
		"/private/var/dada/persist",
		"/private/var/dada/persist/sensors",
		"/private/var/dada/persist/sensors/registry",
		"/private/var/dada/persist/sensors/registry/registry",
	};
	for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		(void)mkdir(dirs[i], 0755);
	}
}

int
main(void)
{
	ensure_sensor_store_dirs();
	char bootargs[1024] = { 0 };
	size_t blen = sizeof(bootargs) - 1;
	if (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) == 0) {
		const char *p = strstr(bootargs, "dada_imu_orient=");
		if (p) dada_imu_orient_mode = atoi(p + 16);
	}
	say("dada-sensors-service: starting (dada_imu_orient=%d)\n", dada_imu_orient_mode);

	for (int i = 0; i < 120 && sensors_fd < 0; i++) {
		sensors_fd = open(ANNIBALE_SENSORS_DEVICE, O_RDONLY | O_NONBLOCK);
		if (sensors_fd < 0) usleep(250000);
	}
	if (sensors_fd < 0) {
		say("dada-sensors-service: %s unavailable: %s\n", ANNIBALE_SENSORS_DEVICE, strerror(errno));
		return 1;
	}

	dispatch_queue_attr_t qattr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
	    QOS_CLASS_USER_INTERACTIVE, 0);
	dispatch_queue_t q = dispatch_queue_create("com.redwood.sensors.hid", qattr);
	wait_for_hid_service_reset();
	IOHIDEventSystemClientRef client = NULL;
	for (int attempt = 0; attempt < 400 && client == NULL; attempt++) {
		client = IOHIDEventSystemClientCreateWithType(NULL, HID_CLIENT_SIMPLE, NULL);
		if (client) {
			IOHIDEventSystemClientScheduleWithDispatchQueue(client, q);
			prox_svc = create_sensor_service(client, "Dada proximity sensor", HID_PAGE_APPLE_VENDOR,
			    HID_USAGE_APPLE_PROXIMITY, HID_EVENT_TYPE_PROXIMITY, 0);
			if (!prox_svc) {
				IOHIDEventSystemClientUnscheduleFromDispatchQueue(client, q);
				CFRelease(client);
				client = NULL;
			}
		}
		if (!client) usleep(50000);
	}
	if (!client) {
		say("dada-sensors-service: HID event system did not answer\n");
		return 1;
	}

	input26_motion_fusion_reset(&spu6_fusion);
	dada_motion_fusion9_reset(&spu9_fusion);
	dada_motion_fusion9_load_bias(&spu9_fusion, mag_bias_path);
	uint64_t prox_id = get_reg_id(prox_svc);
	bind_spu_id(prox_id + 1, "accel predicted");
	accel_svc = create_sensor_service(client, "Dada accelerometer", HID_PAGE_APPLE_VENDOR, HID_USAGE_APPLE_ACCEL, HID_EVENT_TYPE_ACCEL, 0);
	uint64_t accel_id = get_reg_id(accel_svc);
	if (accel_id && accel_id != prox_id + 1) bind_spu_id(accel_id, "accel actual");

	gyro_svc = create_sensor_service(client, "Dada gyroscope", HID_PAGE_APPLE_VENDOR, HID_USAGE_APPLE_GYRO, HID_EVENT_TYPE_GYRO, 0);
	uint64_t gyro_id = get_reg_id(gyro_svc);
	bind_spu_id(gyro_id + 1, "orientation predicted");
	orient_svc = create_sensor_service(client, "Dada orientation", HID_PAGE_SENSOR, HID_USAGE_DEVICE_ORIENTATION, HID_EVENT_TYPE_ORIENTATION, 0);
	uint64_t orient_id = get_reg_id(orient_svc);
	if (orient_id && orient_id != gyro_id + 1) bind_spu_id(orient_id, "orientation actual");

	static const uint16_t spu_usages[8] = { 4, 8, 26, 20, 1, 7, 3, 5 };
	uint64_t next_id = orient_id + 1;
	for (unsigned i = 0; i < 8u; i++) {
		char name[48];
		snprintf(name, sizeof(name), "Dada SPU motion %u", spu_usages[i]);
		bind_spu_id(next_id, name);
		aux_svcs[i] = create_sensor_service(client, name, HID_PAGE_SPU_MOTION, spu_usages[i], 0, spu_usages[i]);
		uint64_t aid = get_reg_id(aux_svcs[i]);
		if (aid && aid != next_id) bind_spu_id(aid, name);
		next_id = aid ? aid + 1 : next_id + 1;
	}
	spu9_registry_id = get_reg_id(aux_svcs[0]);
	spu6_registry_id = get_reg_id(aux_svcs[7]);
	mag_svc = create_sensor_service(client, "Dada magnetometer", HID_PAGE_APPLE_VENDOR, HID_USAGE_APPLE_MAG, HID_EVENT_TYPE_MAG, 0);
	io_service_t spu6_kobj = 0;
	if (spu6_registry_id != 0) {
		CFMutableDictionaryRef m = IORegistryEntryIDMatching(spu6_registry_id);
		if (m) spu6_kobj = IOServiceGetMatchingService(0, m);
	}
	say("dada-sensors-service: published prox=%p accel=%p gyro=%p orient=%p mag=%p spu9=%p(id=%llu) spu6=%p(id=%llu kobj=%u)\n",
	    (void *)prox_svc, (void *)accel_svc, (void *)gyro_svc, (void *)orient_svc, (void *)mag_svc,
	    (void *)aux_svcs[0], (unsigned long long)spu9_registry_id,
	    (void *)aux_svcs[7], (unsigned long long)spu6_registry_id, (unsigned)spu6_kobj);
	if (spu6_kobj) IOObjectRelease(spu6_kobj);
	if (!accel_svc || !gyro_svc || !orient_svc || !aux_svcs[7] || !mag_svc || spu6_registry_id == 0) {
		say("dada-sensors-service: incomplete HID registration; exiting for launchd retry\n");
		usleep(200000);
		_exit(1);
	}

	uint32_t last_a = 0, last_g = 0, last_m = 0, last_mc = 0, wait_seq = 0, last_als_lux = UINT32_MAX, last_prox = UINT32_MAX;
	uint32_t sent_a = 0, sent_g = 0, sent_m = 0, hb_tick = 0, last_cal_gen = 0;
	int last_raw_ori = 0, dispatched_ori = 0;
	uint64_t ori_stable_since_us = 0;
	bool said_a = false, said_g = false, said_m = false, said_o = false;
	for (;;) {
		struct annibale_motion_snapshot_v2 s = { 0 };
		if (ioctl(sensors_fd, ANNIBALE_SENSORS_GET_ACCEL_V2, &s) == 0 && s.sample.received_at && s.sample.sequence != last_a) {
			last_a = s.sample.sequence;
			dada_remap_imu(s.sample.sensor_xyz_milli);
			uint64_t now = now_us();
			pthread_mutex_lock(&state_lock);
			cached_accel = s; valid_accel = true;
			int ori = orientation_from_accel(&s, valid_orientation ? cached_orientation : 0);
			cached_orientation = ori; cached_orientation_ts = s.sample.received_at; valid_orientation = true;
			pthread_mutex_unlock(&state_lock);
			(void)input26_motion_fusion_feed_accel(&spu6_fusion, s.sample.sensor_xyz_milli);
			(void)dada_motion_fusion9_feed_accel(&spu9_fusion, s.sample.sensor_xyz_milli);
			if (ori != last_raw_ori) {
				last_raw_ori = ori;
				ori_stable_since_us = now;
			}
			if (orient_svc && ori != dispatched_ori &&
			    (dispatched_ori == 0 || now - ori_stable_since_us >= 150000ULL) &&
			    (last_orientation_dispatch_us == 0 || now - last_orientation_dispatch_us >= 250000ULL)) {
				last_orientation_dispatch_us = now;
				IOHIDEventRef ev = make_orient_event(ori, s.sample.received_at);
				if (ev) {
					Boolean ok = IOHIDVirtualServiceClientDispatchEvent(orient_svc, ev);
					CFRelease(ev);
					if (ok) dispatched_ori = ori;
					say("dada-sensors-service: orient=%d sent=%d xyz=%d,%d,%d\n",
					    ori, ok ? 1 : 0, s.sample.sensor_xyz_milli[0],
					    s.sample.sensor_xyz_milli[1], s.sample.sensor_xyz_milli[2]);
					(void)said_o;
					if (!ok) _exit(1);
				}
			}
			if (accel_svc && dispatch_due(0)) {
				IOHIDEventRef ev = make_accel_event(&s);
				if (ev) {
					Boolean ok = IOHIDVirtualServiceClientDispatchEvent(accel_svc, ev);
					CFRelease(ev);
					if (ok) sent_a++;
					if (!said_a || !ok) {
						say("dada-sensors-service: accel seq=%u xyz=%d,%d,%d sent=%d\n",
						    s.sample.sequence, s.sample.sensor_xyz_milli[0],
						    s.sample.sensor_xyz_milli[1], s.sample.sensor_xyz_milli[2], ok ? 1 : 0);
						said_a = true;
					}
					if (!ok) _exit(1);
				}
			}
			if ((++hb_tick % 250u) == 0u) {
				say("dada-sensors-service: hb ori=%d a=%u g=%u m=%u spu6=%u spu9=%u hdg=%.0f cal=%u(pts=%u R=%.0f) iv=(%lld,%lld,%lld,%lld,%lld)\n",
				    ori, sent_a, sent_g, sent_m, spu6_dispatch_count, spu9_dispatch_count,
				    (double)spu9_fusion.heading_deg,
				    spu9_fusion.online_calibrated ? 2u : (spu9_fusion.have_2d_cal ? 1u : 0u),
				    spu9_fusion.cal_pts_count, (double)spu9_fusion.est_radius,
				    (long long)atomic_load(&report_interval_us[0]),
				    (long long)atomic_load(&report_interval_us[1]),
				    (long long)atomic_load(&report_interval_us[2]),
				    (long long)atomic_load(&spu6_report_interval_us),
				    (long long)atomic_load(&spu9_report_interval_us));
			}
		}
		if (ioctl(sensors_fd, ANNIBALE_SENSORS_GET_GYRO_V2, &s) == 0 && s.sample.received_at && s.sample.sequence != last_g) {
			last_g = s.sample.sequence;
			dada_remap_imu(s.sample.sensor_xyz_milli);
			pthread_mutex_lock(&state_lock);
			cached_gyro = s; valid_gyro = true;
			pthread_mutex_unlock(&state_lock);
			struct input26_spu_motion_report rep;
			if (input26_motion_fusion_feed_gyro(&spu6_fusion, s.sample.sensor_xyz_milli,
			    ticks_to_ns(s.sample.received_at), &rep)) {
				spu6_report = rep;
				spu6_report_ts = s.sample.received_at;
			}
			struct dada_spu9_motion_report rep9;
			if (dada_motion_fusion9_step(&spu9_fusion, s.sample.sensor_xyz_milli,
			    ticks_to_ns(s.sample.received_at), &rep9)) {
				spu9_report = rep9;
				spu9_report_ts = s.sample.received_at;
			}
			if (gyro_svc && dispatch_due(1)) {
				IOHIDEventRef ev = make_gyro_event(&s);
				if (ev) {
					Boolean ok = IOHIDVirtualServiceClientDispatchEvent(gyro_svc, ev);
					CFRelease(ev);
					if (ok) sent_g++;
					if (!said_g || !ok) {
						say("dada-sensors-service: gyro seq=%u xyz=%d,%d,%d sent=%d\n",
						    s.sample.sequence, s.sample.sensor_xyz_milli[0],
						    s.sample.sensor_xyz_milli[1], s.sample.sensor_xyz_milli[2], ok ? 1 : 0);
						said_g = true;
					}
					if (!ok) _exit(1);
				}
			}
		}
		if (ioctl(sensors_fd, ANNIBALE_SENSORS_GET_MAG_CAL, &s) == 0 && s.sample.received_at && s.sample.sequence != last_mc) {
			last_mc = s.sample.sequence;
			dada_remap_mag(s.sample.sensor_xyz_milli);
			dada_motion_fusion9_set_adsp_bias(&spu9_fusion, s.sample.sensor_xyz_milli, s.sample.ssc_status);
			if (s.sample.ssc_status >= 2u) {
				dada_motion_fusion9_save_bias(&spu9_fusion, mag_bias_path);
			}
			say("dada-sensors-service: mag_cal seq=%u bias=%d,%d,%d status=%llu\n",
			    s.sample.sequence, s.sample.sensor_xyz_milli[0],
			    s.sample.sensor_xyz_milli[1], s.sample.sensor_xyz_milli[2],
			    (unsigned long long)s.sample.ssc_status);
		}
		if (ioctl(sensors_fd, ANNIBALE_SENSORS_GET_MAG_V2, &s) == 0 && s.sample.received_at && s.sample.sequence != last_m) {
			last_m = s.sample.sequence;
			dada_remap_mag(s.sample.sensor_xyz_milli);
			float cal_m[3] = { 0.0f, 0.0f, 0.0f };
			if (dada_motion_fusion9_feed_mag(&spu9_fusion, s.sample.sensor_xyz_milli, cal_m)) {
				if (spu9_fusion.online_calibrated && spu9_fusion.cal_generation != last_cal_gen) {
					last_cal_gen = spu9_fusion.cal_generation;
					dada_motion_fusion9_save_bias(&spu9_fusion, mag_bias_path);
					if (last_cal_gen <= 5u || (last_cal_gen % 10u) == 0u) {
						say("dada-sensors-service: online mag cal update (gen=%u pts=%u inl=%u) bias=(%.1f,%.1f,%.1f) R=%.1f Bv=%.1f med=%.1f\n",
						    last_cal_gen, spu9_fusion.cal_pts_count, spu9_fusion.est_inliers,
						    (double)spu9_fusion.mbias_x, (double)spu9_fusion.mbias_y,
						    (double)spu9_fusion.mbias_z, (double)spu9_fusion.est_radius,
						    (double)spu9_fusion.est_bv, (double)spu9_fusion.est_med_err);
					}
				}
				if (spu9_fusion.have_adsp_bias || spu9_fusion.online_calibrated || spu9_fusion.have_2d_cal) {
					s.sample.sensor_xyz_milli[0] = (int32_t)(cal_m[0] * 1000.0f);
					s.sample.sensor_xyz_milli[1] = (int32_t)(cal_m[1] * 1000.0f);
					s.sample.sensor_xyz_milli[2] = (int32_t)(cal_m[2] * 1000.0f);
				}
			}
			pthread_mutex_lock(&state_lock);
			cached_mag = s; valid_mag = true;
			pthread_mutex_unlock(&state_lock);
			if (mag_svc && dispatch_due(2)) {
				IOHIDEventRef ev = make_mag_event(&s);
				if (ev) {
					Boolean ok = IOHIDVirtualServiceClientDispatchEvent(mag_svc, ev);
					CFRelease(ev);
					if (ok) sent_m++;
					if (!said_m || !ok) {
						say("dada-sensors-service: mag seq=%u xyz=%d,%d,%d sent=%d\n",
						    s.sample.sequence, s.sample.sensor_xyz_milli[0],
						    s.sample.sensor_xyz_milli[1], s.sample.sensor_xyz_milli[2], ok ? 1 : 0);
						said_m = true;
					}
					if (!ok) _exit(1);
				}
			}
		}
		dispatch_spu6();
		dispatch_spu9();

		struct annibale_environment_snapshot_v2 env = { 0 };
		if (ioctl(sensors_fd, ANNIBALE_SENSORS_GET_ENVIRONMENT_V2, &env) == 0) {
			pthread_mutex_lock(&state_lock);
			cached_env = env; valid_env = true;
			pthread_mutex_unlock(&state_lock);
			if ((env.front.sample.source_flags & SENSOR_SRC_ALS_PUBLISH) && env.front.als_received_at &&
			    (env.front.sample.als_lux > 0 || env.front.sample.clear_raw > 0)) {
				if (!als_svc) {
					als_svc = create_sensor_service(client, "Dada ambient light sensor",
					    HID_PAGE_APPLE_VENDOR, HID_USAGE_APPLE_ALS, HID_EVENT_TYPE_ALS, 0);
				}
				if (als_svc && env.front.sample.als_lux != last_als_lux) {
					last_als_lux = env.front.sample.als_lux;
					IOHIDEventRef ev = make_als_event(&env.front.sample, env.front.als_received_at);
					if (ev) { (void)IOHIDVirtualServiceClientDispatchEvent(als_svc, ev); CFRelease(ev); }
				}
			}
			if (prox_svc && env.front.prox_received_at && env.front.sample.prox_near != last_prox) {
				last_prox = env.front.sample.prox_near;
				IOHIDEventRef ev = make_prox_event(env.front.prox_received_at, env.front.sample.prox_near != 0);
				if (ev) { (void)IOHIDVirtualServiceClientDispatchEvent(prox_svc, ev); CFRelease(ev); }
			}
		}

		/* Block in kernel until next sensor report (zero busy-wait!) */
		if (ioctl(sensors_fd, ANNIBALE_SENSORS_WAIT, &wait_seq) != 0) {
			usleep(50000);
		}
	}
}
