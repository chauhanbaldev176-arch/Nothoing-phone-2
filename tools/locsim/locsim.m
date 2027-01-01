/* SPDX-License-Identifier: MIT */
/*
 * locsim: feeds real satellite fixes from kern.pong_gnss into iOS's CoreLocation simulation provider
 * (CLSimulationManager -> locationd). Adapted from melvincarroz/ios-hyper's components/location/locsim.m.
 *
 * Background: on iOS 27.2.1 (24B156), locationd rejects gpsd's @ClxGpsVendor fixes (Fix, 0) even when
 * the modem produces real satellite positions. locsim reads those same real fixes passively from
 * kern.pong_gnss and submits each new one once (locationRepeatBehavior = 2, no 1 Hz wake loop).
 *
 * No coordinates are ever printed or logged (the console goes to PC logs).
 *
 *   locsim gps                     real satellite fixes from kern.pong_gnss only
 *   locsim stop                    stop simulation and clear simulated locations
 */
#include <CoreLocation/CoreLocation.h>
#import <Foundation/Foundation.h>
#include <errno.h>
#include <math.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

/* Must match struct PongGnssFix in drivers/PongModem/PongGnss.h (64 bytes, version 2). */
enum {
	PongGnssAlt = 1,
	PongGnssVacc = 2,
	PongGnssSpeed = 4,
	PongGnssCourse = 8,
	PongGnssUtc = 16,
};

struct PongGnssFix {
	uint32_t version, valid;
	uint64_t lat, lon;
	uint32_t alt, hacc, vacc, speed, course;
	uint32_t has;
	int64_t utc_ms;
	uint32_t satellites, status;
};
_Static_assert(sizeof(struct PongGnssFix) == 64, "PongGnssFix must be 64 bytes");

@interface CLSimulationManager : NSObject
@property (nonatomic) unsigned char locationDeliveryBehavior;
@property (nonatomic) unsigned char locationRepeatBehavior;
- (void)clearSimulatedLocations;
- (void)appendSimulatedLocation:(CLLocation *)location;
- (void)startLocationSimulation;
- (void)stopLocationSimulation;
- (void)flush;
@end

static CLSimulationManager *manager;
static os_log_t locsim_log;
static BOOL have_sent;
static unsigned sent_count, poll_count, sysctl_err_count, invalid_count;
static int64_t last_utc_ms;
static uint64_t last_lat_bits, last_lon_bits;

/* Logs diagnostic counts and error codes only — never coordinates. */
static void
diag(const char *fmt, ...)
{
	char msg[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	if (locsim_log) {
		os_log(locsim_log, "%{public}s", msg);
	}
	printf("%s\n", msg);
	fflush(stdout);
	FILE *f = fopen("/private/var/tmp/locsim.log", "a");
	if (f) {
		fprintf(f, "[%ld] %s\n", (long)time(NULL), msg);
		fclose(f);
	}
}

static double
bits_f64(uint64_t b)
{
	double v = 0;
	memcpy(&v, &b, sizeof v);
	return v;
}

static float
bits_f32(uint32_t b)
{
	float v = 0;
	memcpy(&v, &b, sizeof v);
	return v;
}

static void
clear_sim(void)
{
	[manager stopLocationSimulation];
	[manager clearSimulatedLocations];
	[manager flush];
}

static void
send_fix(double lat, double lon, double alt, double hacc, double vacc, double speed, double course, NSDate *when)
{
	CLLocation *here = [[CLLocation alloc] initWithCoordinate:CLLocationCoordinate2DMake(lat, lon)
	                                                 altitude:alt
	                                       horizontalAccuracy:hacc
	                                         verticalAccuracy:vacc
	                                                   course:course
	                                                    speed:speed
	                                                timestamp:when];
	[manager stopLocationSimulation];
	[manager clearSimulatedLocations];
	/* Each position is delivered once; clearing resets repeat behavior back to repeat. */
	if ([manager respondsToSelector:@selector(setLocationRepeatBehavior:)]) {
		manager.locationRepeatBehavior = 2;
	}
	[manager appendSimulatedLocation:here];
	[manager flush];
	[manager startLocationSimulation];
}

static void
poll_gnss(void)
{
	poll_count++;
	struct PongGnssFix fix = {};
	size_t n = sizeof fix;
	errno = 0;
	if (sysctlbyname("kern.pong_gnss", &fix, &n, NULL, 0) != 0 || n != sizeof fix || fix.version != 2) {
		if (sysctl_err_count++ < 3 || sysctl_err_count % 30 == 0) {
			diag("locsim: sysctl kern.pong_gnss err=%d len=%zu ver=%u", errno, n, fix.version);
		}
		return;
	}
	if (!fix.valid) {
		if (invalid_count++ == 0 || invalid_count % 30 == 0) {
			diag("locsim: waiting valid=0 status=%u sats=%u polls=%u sent=%u", fix.status, fix.satellites, poll_count, sent_count);
		}
		return;
	}
	if (have_sent && fix.utc_ms == last_utc_ms && fix.lat == last_lat_bits && fix.lon == last_lon_bits) {
		return;
	}
	double lat = bits_f64(fix.lat);
	double lon = bits_f64(fix.lon);
	float hacc_raw = bits_f32(fix.hacc);
	if (!isfinite(lat) || !isfinite(lon) || fabs(lat) > 90.0 || fabs(lon) > 180.0 || (lat == 0.0 && lon == 0.0)) {
		static unsigned rejected;
		if (rejected++ < 5 || rejected % 300 == 0) {
			diag("locsim: fix rejected (invalid or 0,0; sats=%u)", fix.satellites);
		}
		return;
	}
	double hacc = isfinite(hacc_raw) && hacc_raw > 0.0f && hacc_raw < 100000.0f ? (double)hacc_raw : 50.0;
	double alt = (fix.has & PongGnssAlt) ? (double)bits_f32(fix.alt) : 0.0;
	if (!isfinite(alt) || fabs(alt) >= 20000.0) alt = 0.0;
	double vacc = (fix.has & PongGnssVacc) ? (double)bits_f32(fix.vacc) : hacc * 1.5;
	if (!isfinite(vacc) || vacc <= 0.0 || vacc >= 100000.0) vacc = hacc * 1.5;
	double speed = (fix.has & PongGnssSpeed) ? (double)bits_f32(fix.speed) : -1.0;
	if (!isfinite(speed) || speed < 0.0 || speed > 500.0) speed = -1.0;
	double course = (fix.has & PongGnssCourse) ? (double)bits_f32(fix.course) : -1.0;
	if (!isfinite(course) || course < 0.0 || course >= 360.0) course = -1.0;
	NSDate *when = ((fix.has & PongGnssUtc) && fix.utc_ms > 1600000000000ll && fix.utc_ms < 4100000000000ll)
	    ? [NSDate dateWithTimeIntervalSince1970:fix.utc_ms / 1000.0]
	    : [NSDate date];

	send_fix(lat, lon, alt, hacc, vacc, speed, course, when);
	last_utc_ms = fix.utc_ms;
	last_lat_bits = fix.lat;
	last_lon_bits = fix.lon;
	have_sent = YES;
	sent_count++;
	if (sent_count <= 3 || sent_count % 30 == 0) {
		/* Never print coordinates. */
		diag("locsim: fix #%u sent (hacc %.0f m, sats %u, repeat=%d)", sent_count, hacc, fix.satellites,
		     [manager respondsToSelector:@selector(setLocationRepeatBehavior:)] ? 2 : -1);
	}
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		locsim_log = os_log_create("com.pong.locsim", "gps");
		Class cls = NSClassFromString(@"CLSimulationManager");
		if (cls == Nil) {
			diag("locsim: no CLSimulationManager");
			return 1;
		}
		manager = [cls new];
		if (argc == 2 && strcmp(argv[1], "stop") == 0) {
			clear_sim();
			diag("locsim: simulation stopped");
			return 0;
		}
		if (argc != 2 || strcmp(argv[1], "gps") != 0) {
			diag("locsim: usage gps | stop");
			return 2;
		}
		clear_sim();
		diag("locsim: started (manager=%d, repeatSel=%d), waiting for kern.pong_gnss",
		     manager != nil, [manager respondsToSelector:@selector(setLocationRepeatBehavior:)]);
		dispatch_source_t tick = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
		dispatch_source_set_timer(tick, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), 2 * NSEC_PER_SEC, NSEC_PER_SEC / 2);
		dispatch_source_set_event_handler(tick, ^{
			poll_gnss();
		});
		dispatch_resume(tick);
		dispatch_main();
	}
}
