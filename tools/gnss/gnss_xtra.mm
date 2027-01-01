// SPDX-License-Identifier: MIT
/*
 * XTRA predicted-orbit fetcher for libponggnss (adapted from HackiOS-darwin's darwin/userland/xtra_fetch.m).
 * Runs on a background queue inside gpsd; reads/writes through kern.pong_gnss_hint (no new signed binary, no XNU change).
 * Logs counts/status/byte lengths only (no URLs or positions).
 */
#import <Foundation/Foundation.h>
#include <errno.h>
#include <fcntl.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define XTRA_SERVERS 3
#define XTRA_URL 128

struct PongXtraInfo {
	uint32_t version;
	int32_t validity_status;
	uint64_t valid_from;
	uint32_t valid_hours;
	uint32_t max_file;
	uint32_t max_part;
	uint32_t servers;
	char server[XTRA_SERVERS][XTRA_URL];
	uint32_t requests;
	int32_t part_status;
	uint32_t part_number;
	uint32_t parts_taken;
	uint32_t refused;
	int32_t refused_error;
};

struct PongXtraHeader {
	uint32_t version;
	uint32_t kind;
	uint32_t bytes;
};

static NSString *const kFallbackUrls[] = {
	@"https://path1.xtracloud.net/xtra3Mgrbeji.bin",
	@"https://path2.xtracloud.net/xtra3Mgrbeji.bin",
	@"https://path3.xtracloud.net/xtra3Mgrbeji.bin",
	@"https://path1.xtracloud.net/xtra3grcej.bin",
	@"https://path2.xtracloud.net/xtra3grcej.bin",
};

static int readInfo(struct PongXtraInfo *x)
{
	size_t n = sizeof(*x);
	if (sysctlbyname("kern.pong_gnss_hint", x, &n, nullptr, 0) != 0)
		return errno;
	return n == sizeof(*x) && x->version == 1 ? 0 : EINVAL;
}

static long long validLeft(const struct PongXtraInfo *x)
{
	if (x->validity_status != 0 || x->valid_from == 0 || x->valid_hours == 0)
		return 0;
	return (long long)x->valid_from + (long long)x->valid_hours * 3600LL - (long long)time(nullptr);
}

static void xtraLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void xtraLog(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	va_end(ap);
	if (n <= 0) return;
	if ((size_t)n >= sizeof(buf) - 1) n = (int)sizeof(buf) - 2;
	buf[n] = '\n';
	buf[n + 1] = '\0';
	int fd = open("/private/var/tmp/xtra.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (fd >= 0) {
		(void)write(fd, buf, (size_t)(n + 1));
		close(fd);
	}
}

static NSData *fetchUrl(NSString *url, unsigned idx)
{
	__block NSData *got = nil;
	NSURL *where = [NSURL URLWithString:url];
	if (!where) return nil;
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
	cfg.timeoutIntervalForRequest = 20;
	cfg.timeoutIntervalForResource = 45;
	NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg];
	[[session dataTaskWithURL:where completionHandler:^(NSData *body, NSURLResponse *resp, NSError *err) {
		NSInteger code = [resp isKindOfClass:[NSHTTPURLResponse class]] ? [(NSHTTPURLResponse *)resp statusCode] : 0;
		if (!err && code == 200 && body.length > 0 && body.length <= 409600) {
			got = body;
		} else {
			os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,fetch,%u,fail,code=%ld,bytes=%lu,err=%ld",
			    idx, (long)code, (unsigned long)body.length, (long)(err ? err.code : 0));
			xtraLog("fetch idx=%u fail code=%ld bytes=%lu err=%ld",
			    idx, (long)code, (unsigned long)body.length, (long)(err ? err.code : 0));
		}
		dispatch_semaphore_signal(done);
	}] resume];
	dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC));
	[session invalidateAndCancel];
	return got;
}

static int injectXtra(NSData *body, const struct PongXtraInfo *before)
{
	uint32_t part = before->max_part && before->max_part < 1024 ? before->max_part : 1024;
	uint32_t parts = (uint32_t)((body.length + part - 1) / part);
	NSMutableData *packet = [NSMutableData dataWithLength:sizeof(PongXtraHeader) + body.length];
	struct PongXtraHeader hdr = {1, 3, (uint32_t)body.length};
	memcpy(packet.mutableBytes, &hdr, sizeof(hdr));
	memcpy((uint8_t *)packet.mutableBytes + sizeof(hdr), body.bytes, body.length);
	if (sysctlbyname("kern.pong_gnss_hint", nullptr, nullptr, packet.mutableBytes, packet.length) != 0) {
		os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,write,fail,errno=%d", errno);
		return -1;
	}
	struct PongXtraInfo x;
	for (int waited = 0; waited < 120; ++waited) {
		sleep(1);
		if (readInfo(&x) != 0) continue;
		if (x.parts_taken >= before->parts_taken + parts) return 0;
		if (x.part_status > 0 && x.parts_taken < before->parts_taken + parts) return x.part_status;
		if (x.refused > before->refused) return 1000 + x.refused_error;
	}
	return -1;
}

extern "C" void pong_gnss_xtra_start_once(void)
{
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		dispatch_queue_t q = dispatch_queue_create("pong.gnss.xtra", DISPATCH_QUEUE_SERIAL);
		dispatch_async(q, ^{
			unsigned asked = 0;
			unsigned fails = 0;
			static const unsigned kRetryBackoff[] = {15, 30, 60, 120, 600};
			for (;;) {
				@autoreleasepool {
					struct PongXtraInfo x;
					int err = readInfo(&x);
					if (err == ENOENT || err == EPERM || err == EINVAL) {
						os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,disabled,errno=%d", err);
						xtraLog("disabled errno=%d", err);
						return;
					}
					if (err != 0) {
						sleep(15);
						continue;
					}
					if (x.validity_status < 0 && asked++ < 12) {
						sleep(2);
						continue;
					}
					long long remains = validLeft(&x);
					if (remains > 24 * 3600) {
						os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,valid,hours=%lld", remains / 3600);
						xtraLog("valid hours=%lld", remains / 3600);
						fails = 0;
						sleep((unsigned)MIN(remains - 24 * 3600, 6 * 3600));
						continue;
					}
					NSMutableArray<NSString *> *urls = [NSMutableArray array];
					for (unsigned i = 0; i < x.servers && i < XTRA_SERVERS; ++i) {
						NSString *u = [NSString stringWithUTF8String:x.server[i]];
						if (u.length && ![urls containsObject:u]) [urls addObject:u];
					}
					for (unsigned i = 0; i < sizeof(kFallbackUrls) / sizeof(kFallbackUrls[0]); ++i) {
						if (![urls containsObject:kFallbackUrls[i]]) [urls addObject:kFallbackUrls[i]];
					}
					os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,need,servers=%lu,left_h=%lld",
					    (unsigned long)urls.count, remains / 3600);
					xtraLog("need servers=%lu left_h=%lld fails=%u",
					    (unsigned long)urls.count, remains / 3600, fails);
					bool given = false;
					for (unsigned i = 0; i < urls.count; ++i) {
						NSData *body = fetchUrl(urls[i], i);
						if (!body) continue;
						if (x.max_file && body.length > x.max_file) {
							os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,toobig,%lu,max=%u",
							    (unsigned long)body.length, x.max_file);
							xtraLog("toobig idx=%u bytes=%lu max=%u",
							    i, (unsigned long)body.length, x.max_file);
							continue;
						}
						int st = injectXtra(body, &x);
						if (st == 0) {
							struct PongXtraInfo now;
							sleep(3);
							if (readInfo(&now) == 0) x = now;
							os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,ok,bytes=%lu,hours=%lld",
							    (unsigned long)body.length, validLeft(&x) / 3600);
							xtraLog("ok bytes=%lu hours=%lld",
							    (unsigned long)body.length, validLeft(&x) / 3600);
							given = true;
							break;
						}
						os_log(OS_LOG_DEFAULT, "#pong_gnss,xtra,refused,idx=%u,status=%d", i, st);
						xtraLog("refused idx=%u status=%d", i, st);
						if (readInfo(&x) != 0) break;
					}
					if (given) {
						fails = 0;
						sleep(6 * 3600);
					} else {
						unsigned idx = fails < 4 ? fails : 4;
						fails++;
						sleep(kRetryBackoff[idx]);
					}
				}
			}
		});
	});
}
