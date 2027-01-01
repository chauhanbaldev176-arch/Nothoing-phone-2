// SPDX-License-Identifier: GPL-3.0-or-later
// Installs apps the user chose, through InstallCoordination as iOS 27 itself does: LSApplicationWorkspace's old install call only answers -4 there.
// Everything else follows UniXNU's scripts/appsync/appinst.m (after AppSync Unified).
// usage: pong-appinst [-BUNDLE_ID]... [URL SHA256 BUNDLE_ID]... : remove the first once, fetch and install the others once, then install every .ipa the user moves into
// "On My iPhone/Install" in Files. The file is then renamed .installed or .failed, so it is tried once and never deleted.
#import <CommonCrypto/CommonDigest.h>
#import <Foundation/Foundation.h>
#import <dlfcn.h>
#import <fcntl.h>
#import <objc/runtime.h>
#import <sys/stat.h>

@interface NSObject (PongApps)
+ (id)defaultWorkspace;
+ (BOOL)uninstallAppWithBundleID:(NSString *)bundle error:(NSError **)error;
+ (void)installApplication:(NSURL *)url consumeSource:(BOOL)consume options:(id)options completion:(void (^)(id record, NSError *error))done;
- (instancetype)initWithLegacyOptionsDictionary:(NSDictionary *)options;
- (BOOL)applicationIsInstalled:(NSString *)bundle;
+ (id)sharedConnection;
- (int)effectiveBoolValueForSetting:(NSString *)setting;
- (void)setBoolValue:(BOOL)value forSetting:(NSString *)setting;
@end

static void note(NSString *text) {
    NSLog(@"PongApps: %@", text);
    FILE *f = fopen("/private/var/tmp/pong-appinst.log", "a");
    if (f) { fprintf(f, "%s %s\n", NSDate.date.description.UTF8String, text.UTF8String); fclose(f); }
}

static id workspace(void) {
    Class c = objc_getClass("LSApplicationWorkspace");
    return [c respondsToSelector:@selector(defaultWorkspace)] ? [c defaultWorkspace] : nil;
}

static BOOL install(NSString *path, NSString *name) {
    NSFileManager *files = NSFileManager.defaultManager;
    NSString *dir = [@"/private/var/tmp" stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    NSString *copy = [dir stringByAppendingPathComponent:@"app.ipa"];
    __block NSError *error = nil;
    __block BOOL ok = NO;
    @try {
        // The installer may consume its input: give it a copy.
        if ([files createDirectoryAtPath:dir withIntermediateDirectories:NO attributes:@{NSFilePosixPermissions: @0755} error:&error] &&
            [files copyItemAtPath:path toPath:copy error:&error]) {
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            id options = [[objc_getClass("MIInstallOptions") alloc] initWithLegacyOptionsDictionary:@{@"ApplicationType": @"User"}];
            [objc_getClass("IXAppInstallCoordinator") installApplication:[NSURL fileURLWithPath:copy] consumeSource:NO options:options
                completion:^(id record, NSError *e) { ok = record != nil && e == nil; error = e; dispatch_semaphore_signal(done); }];
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 600 * NSEC_PER_SEC))) note([name stringByAppendingString:@": no answer in 10 minutes"]);
        }
    } @catch (NSException *e) {
        note([NSString stringWithFormat:@"%@ stopped: %@", name, e.reason]);
    }
    [files removeItemAtPath:dir error:NULL];
    note([NSString stringWithFormat:@"%@ %@ %@", name, ok ? @"installed" : @"NOT installed", ok ? @"" : error]);
    return ok;
}

static BOOL sameHash(NSString *path, NSString *want) {
    NSData *data = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedAlways error:NULL];
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    if (!data || data.length > UINT32_MAX) return NO;
    CC_SHA256(data.bytes, (CC_LONG)data.length, hash);
    NSMutableString *text = [NSMutableString string];
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) [text appendFormat:@"%02x", hash[i]];
    return [text isEqual:want];
}

// One try each start until it worked: then the mark file, so an app the user deleted stays deleted. Only the mark counts:
// iOS also calls the grey leftover of a failed install "installed" (Feather, calls-109).
static void first(NSString *url, NSString *hash, NSString *bundle) {
    NSString *mark = [@"/private/var/ngpu" stringByAppendingPathComponent:[@"app-done-" stringByAppendingString:bundle]];
    if ([NSFileManager.defaultManager fileExistsAtPath:mark]) return;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    NSURLSessionConfiguration *c = NSURLSessionConfiguration.ephemeralSessionConfiguration;
    c.waitsForConnectivity = YES;
    c.allowsCellularAccess = NO;
    c.timeoutIntervalForResource = 1800;
    [[[NSURLSession sessionWithConfiguration:c] downloadTaskWithURL:[NSURL URLWithString:url]
        completionHandler:^(NSURL *file, NSURLResponse *response, NSError *error) {
            (void)response;
            if (!file) note([NSString stringWithFormat:@"%@ not fetched: %@", bundle, error.localizedDescription]);
            else if (!sameHash(file.path, hash)) note([bundle stringByAppendingString:@" refused: another file than expected"]);
            else if (install(file.path, bundle)) [NSData.data writeToFile:mark atomically:YES];
            dispatch_semaphore_signal(done);
        }] resume];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
}

// Removed once, as deleting it on the home screen does (its data too): one the user installs again later stays.
static void gone(NSString *bundle) {
    NSString *mark = [@"/private/var/ngpu" stringByAppendingPathComponent:[@"app-gone-" stringByAppendingString:bundle]];
    if ([NSFileManager.defaultManager fileExistsAtPath:mark]) return;
    NSError *error = nil;
    BOOL there = [workspace() applicationIsInstalled:bundle], ok = !there;
    if (there) ok = [objc_getClass("IXAppInstallCoordinator") uninstallAppWithBundleID:bundle error:&error];
    note([NSString stringWithFormat:@"%@ %@ %@", bundle, !there ? @"was not there" : ok ? @"removed" : @"NOT removed", error ?: @""]);
    if (ok) [NSData.data writeToFile:mark atomically:YES];
}

static NSString *folder(void) {   // what Files shows as "On My iPhone"
    NSFileManager *files = NSFileManager.defaultManager;
    NSString *groups = @"/private/var/mobile/Containers/Shared/AppGroup";
    for (NSString *group in [files contentsOfDirectoryAtPath:groups error:NULL]) {
        NSString *root = [NSString stringWithFormat:@"%@/%@/File Provider Storage", groups, group];
        if (![files fileExistsAtPath:root]) continue;
        NSString *own = [root stringByAppendingPathComponent:@"Install"];
        [files createDirectoryAtPath:own withIntermediateDirectories:NO
            attributes:@{NSFilePosixPermissions: @0755, NSFileOwnerAccountID: @501, NSFileGroupOwnerAccountID: @501} error:NULL];
        return own;
    }
    return nil;
}

static void look(NSString *dir) {
    NSFileManager *files = NSFileManager.defaultManager;
    for (NSString *name in [files contentsOfDirectoryAtPath:dir error:NULL]) {
        struct stat a, b;
        NSString *path = [dir stringByAppendingPathComponent:name];
        if (![name.pathExtension.lowercaseString isEqual:@"ipa"]) continue;
        do {   // still being copied?
            if (lstat(path.fileSystemRepresentation, &a)) break;
            sleep(2);
        } while (!lstat(path.fileSystemRepresentation, &b) && a.st_size != b.st_size);
        if (lstat(path.fileSystemRepresentation, &a) || !S_ISREG(a.st_mode)) continue;
        NSString *end = install(path, name) ? @".installed" : @".failed";
        if (rename(path.fileSystemRepresentation, [path stringByAppendingString:end].fileSystemRepresentation)) {
            note([name stringByAppendingString:@" could not be renamed"]);
            return;
        }
    }
}

// The widget page left of the home screen is heavy and the user does not want it: iOS's own setting, as Settings changes the lock screen's.
static void leftPageOff(void) {
    dlopen("/System/Library/PrivateFrameworks/ManagedConfiguration.framework/ManagedConfiguration", RTLD_NOW);
    Class c = objc_getClass("MCProfileConnection");
    if (![c respondsToSelector:@selector(sharedConnection)] || ![c instancesRespondToSelector:@selector(setBoolValue:forSetting:)] ||
        ![c instancesRespondToSelector:@selector(effectiveBoolValueForSetting:)]) { note(@"no left page setting"); return; }
    if ([[c sharedConnection] effectiveBoolValueForSetting:@"allowTodayView"] == 2) return;   // 1 yes, 2 no
    [[c sharedConnection] setBoolValue:NO forSetting:@"allowTodayView"];
    note([NSString stringWithFormat:@"left page setting is now %d", [[c sharedConnection] effectiveBoolValueForSetting:@"allowTodayView"]]);
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        leftPageOff();
        dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
        dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
        dlopen("/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination", RTLD_NOW);
        if (![objc_getClass("IXAppInstallCoordinator") respondsToSelector:@selector(installApplication:consumeSource:options:completion:)] ||
            ![objc_getClass("IXAppInstallCoordinator") respondsToSelector:@selector(uninstallAppWithBundleID:error:)] ||
            ![objc_getClass("MIInstallOptions") instancesRespondToSelector:@selector(initWithLegacyOptionsDictionary:)]) {
            note(@"this iOS has no install call");
            return 0;
        }
        dispatch_queue_t queue = dispatch_queue_create("apps", NULL);
        NSString *dir;
        while (!(dir = folder())) sleep(30);   // made when Files is first opened
        int fd = open(dir.fileSystemRepresentation, O_EVTONLY);
        if (fd < 0) { note(@"Install folder cannot be watched"); return 1; }
        dispatch_source_t watch = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, DISPATCH_VNODE_WRITE, queue);
        dispatch_source_set_event_handler(watch, ^{ @autoreleasepool { look(dir); } });
        dispatch_resume(watch);
        dispatch_async(queue, ^{ @autoreleasepool {
            look(dir);
            int i = 1;
            for (; i < argc && argv[i][0] == '-'; i++) gone(@(argv[i] + 1));
            for (; i + 2 < argc; i += 3) first(@(argv[i]), @(argv[i + 1]), @(argv[i + 2]));
        } });
        dispatch_main();
    }
}
