#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <dlfcn.h>
#import <mach/mach_time.h>
#import <objc/runtime.h>
#import <signal.h>
#import <stdbool.h>
#import <stdint.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/resource.h>
#import <sys/stat.h>
#import <time.h>
#import <unistd.h>

@interface IFImage : NSObject
@property (readonly) CGImageRef CGImage;
@end

@interface ISImageDescriptor : NSObject
+ (instancetype)imageDescriptorNamed:(NSString *)descriptorName;
- (instancetype)initWithSize:(CGSize)iconSize scale:(CGFloat)scaleFactor;
@property (nonatomic) CGSize size;
@property (nonatomic) CGFloat scale;
@property (nonatomic) BOOL ignoreCache;
@property (nonatomic) NSInteger appearance;
@end

@interface ISIcon : NSObject
- (instancetype)initWithURL:(NSURL *)bundleURL;
- (void)prepareImagesForImageDescriptors:(NSArray *)descriptors;
- (IFImage *)imageForDescriptor:(ISImageDescriptor *)descriptor;
@end

static void handleTerminationSignal(int signalNumber) {
    (void)signalNumber;
    _exit(0);
}

static void installSignalHandlers(void) {
    struct sigaction termAction;
    memset(&termAction, 0, sizeof(termAction));
    termAction.sa_handler = handleTerminationSignal;
    sigemptyset(&termAction.sa_mask);
    termAction.sa_flags = 0;
    sigaction(SIGTERM, &termAction, NULL);
    sigaction(SIGINT, &termAction, NULL);
}

static double monotonicMilliseconds(void) {
    static mach_timebase_info_data_t timebaseInfo;
    if (timebaseInfo.denom == 0) {
        mach_timebase_info(&timebaseInfo);
    }
    uint64_t nowTicks = mach_absolute_time();
    return ((double)nowTicks * (double)timebaseInfo.numer / (double)timebaseInfo.denom) / 1000000.0;
}

static void formatLocalTimestamp(char *outputBuffer, size_t bufferSize) {
    time_t epochNow = time(NULL);
    struct tm localTime;
    memset(&localTime, 0, sizeof(localTime));
    localtime_r(&epochNow, &localTime);
    strftime(outputBuffer, bufferSize, "%Y-%m-%d %H:%M:%S", &localTime);
}

static void sleepSeconds(unsigned int totalSeconds) {
    unsigned int remainingSeconds = totalSeconds;
    while (remainingSeconds > 0) {
        remainingSeconds = sleep(remainingSeconds);
    }
}

static NSString *resolveStoreIndexPath(void) {
    char cacheDirBuffer[PATH_MAX];
    memset(cacheDirBuffer, 0, sizeof(cacheDirBuffer));
    size_t writtenLen = confstr(_CS_DARWIN_USER_CACHE_DIR, cacheDirBuffer, sizeof(cacheDirBuffer));
    if (writtenLen == 0 || writtenLen >= sizeof(cacheDirBuffer)) {
        return nil;
    }
    NSString *cacheDir = [NSString stringWithUTF8String:cacheDirBuffer];
    if (cacheDir.length == 0) {
        return nil;
    }
    return [[cacheDir stringByAppendingPathComponent:@"com.apple.iconservices"]
        stringByAppendingPathComponent:@"store.index"];
}

static void waitForStoreIndexStable(NSString *storeIndexPath, unsigned int maxWaitSeconds) {
    if (storeIndexPath.length == 0) {
        return;
    }
    const char *storePathCString = [storeIndexPath fileSystemRepresentation];
    ino_t previousInode = 0;
    off_t previousSize = -1;
    time_t previousMtime = 0;
    BOOL hasPreviousSample = NO;
    unsigned int consecutiveStableSeconds = 0;

    for (unsigned int waitedSec = 0; waitedSec <= maxWaitSeconds; waitedSec++) {
        struct stat fileStat;
        if (stat(storePathCString, &fileStat) == 0 && S_ISREG(fileStat.st_mode)) {
            time_t currentEpoch = time(NULL);
            time_t modifiedSec = fileStat.st_mtimespec.tv_sec;
            if (currentEpoch >= modifiedSec && (currentEpoch - modifiedSec) >= 3) {
                return;
            }
            if (hasPreviousSample &&
                fileStat.st_ino == previousInode &&
                fileStat.st_size == previousSize &&
                modifiedSec == previousMtime) {
                consecutiveStableSeconds++;
                if (consecutiveStableSeconds >= 3) {
                    return;
                }
            } else {
                previousInode = fileStat.st_ino;
                previousSize = fileStat.st_size;
                previousMtime = modifiedSec;
                hasPreviousSample = YES;
                consecutiveStableSeconds = 0;
            }
        } else {
            hasPreviousSample = NO;
            consecutiveStableSeconds = 0;
        }
        if (waitedSec < maxWaitSeconds) {
            sleep(1);
        }
    }
}

static CGFloat detectBackingScaleFactor(void) {
    CGFloat detectedScale = 2.0;
    CGDirectDisplayID mainDisplayId = CGMainDisplayID();
    if (mainDisplayId != kCGNullDirectDisplay) {
        CGDisplayModeRef displayMode = CGDisplayCopyDisplayMode(mainDisplayId);
        if (displayMode != NULL) {
            size_t modeWidth = CGDisplayModeGetWidth(displayMode);
            size_t pixelWidth = CGDisplayModeGetPixelWidth(displayMode);
            CGDisplayModeRelease(displayMode);
            if (modeWidth > 0 && pixelWidth > 0) {
                CGFloat computedScale = (CGFloat)pixelWidth / (CGFloat)modeWidth;
                if (computedScale >= 1.0 && computedScale <= 4.0) {
                    detectedScale = computedScale;
                }
            }
        }
    }
    return detectedScale;
}

static BOOL preferenceObjectIndicatesDarkIcons(id preferenceObject) {
    if ([preferenceObject isKindOfClass:[NSString class]]) {
        NSString *themeString = (NSString *)preferenceObject;
        return [themeString rangeOfString:@"Dark" options:NSCaseInsensitiveSearch].location != NSNotFound;
    }
    if ([preferenceObject isKindOfClass:[NSNumber class]]) {
        return [(NSNumber *)preferenceObject integerValue] == 1;
    }
    if ([preferenceObject isKindOfClass:[NSDictionary class]]) {
        NSDictionary *themeDict = (NSDictionary *)preferenceObject;
        NSArray<NSString *> *candidateKeys = @[@"appearance", @"style", @"theme", @"AppleIconAppearanceTheme"];
        for (NSString *candidateKey in candidateKeys) {
            id nestedValue = themeDict[candidateKey];
            if (nestedValue != nil && preferenceObjectIndicatesDarkIcons(nestedValue)) {
                return YES;
            }
        }
    }
    return NO;
}

static NSInteger detectIconAppearance(void) {
    CFStringRef iconPreferenceKeys[] = {
        CFSTR("AppleIconAppearanceTheme"),
        CFSTR("AppleIconAppearance")
    };
    size_t keyCount = sizeof(iconPreferenceKeys) / sizeof(iconPreferenceKeys[0]);
    for (size_t keyIndex = 0; keyIndex < keyCount; keyIndex++) {
        CFPropertyListRef prefValue = CFPreferencesCopyAppValue(
            iconPreferenceKeys[keyIndex],
            kCFPreferencesAnyApplication
        );
        if (prefValue != NULL) {
            id bridgedValue = (__bridge id)prefValue;
            BOOL isDarkIcons = preferenceObjectIndicatesDarkIcons(bridgedValue);
            CFRelease(prefValue);
            if (isDarkIcons) {
                return 1;
            }
        }
    }
    return 0;
}

static BOOL bundleHasIconMetadata(NSString *bundlePath, NSDictionary *infoDict, NSFileManager *fileManager) {
    if (infoDict[@"CFBundleIconName"] != nil ||
        infoDict[@"CFBundleIconFile"] != nil ||
        infoDict[@"CFBundleIcons"] != nil) {
        return YES;
    }
    NSString *assetsCarPath = [[bundlePath stringByAppendingPathComponent:@"Contents/Resources"]
        stringByAppendingPathComponent:@"Assets.car"];
    return [fileManager fileExistsAtPath:assetsCarPath];
}

static BOOL isSettingsAppExtension(NSString *bundlePath, NSString *entryName, NSFileManager *fileManager) {
    NSString *infoPlistPath = [bundlePath stringByAppendingPathComponent:@"Contents/Info.plist"];
    NSDictionary *infoDict = [NSDictionary dictionaryWithContentsOfFile:infoPlistPath];
    if (infoDict == nil) {
        return NO;
    }
    NSString *extensionPoint = nil;
    id extensionAttrs = infoDict[@"EXAppExtensionAttributes"];
    if ([extensionAttrs isKindOfClass:[NSDictionary class]]) {
        id pointObj = ((NSDictionary *)extensionAttrs)[@"EXExtensionPointIdentifier"];
        if ([pointObj isKindOfClass:[NSString class]]) {
            extensionPoint = (NSString *)pointObj;
        }
    }
    if (extensionPoint == nil) {
        id legacyExtension = infoDict[@"NSExtension"];
        if ([legacyExtension isKindOfClass:[NSDictionary class]]) {
            id pointObj = ((NSDictionary *)legacyExtension)[@"NSExtensionPointIdentifier"];
            if ([pointObj isKindOfClass:[NSString class]]) {
                extensionPoint = (NSString *)pointObj;
            }
        }
    }
    if (extensionPoint != nil) {
        if ([extensionPoint rangeOfString:@"settings" options:NSCaseInsensitiveSearch].location != NSNotFound ||
            [extensionPoint rangeOfString:@"preference" options:NSCaseInsensitiveSearch].location != NSNotFound) {
            return YES;
        }
    }
    if (!bundleHasIconMetadata(bundlePath, infoDict, fileManager)) {
        return NO;
    }
    return [entryName rangeOfString:@"Settings" options:NSCaseInsensitiveSearch].location != NSNotFound ||
           [entryName rangeOfString:@"Preference" options:NSCaseInsensitiveSearch].location != NSNotFound;
}

static NSArray<NSString *> *collectSettingsBundlePaths(NSFileManager *fileManager) {
    NSMutableArray<NSString *> *collectedPaths = [NSMutableArray array];
    NSMutableSet<NSString *> *seenPaths = [NSMutableSet set];

    NSArray<NSString *> *extensionDirs = @[
        @"/System/Applications/System Settings.app/Contents/PlugIns",
        @"/System/Library/ExtensionKit/Extensions"
    ];
    for (NSString *dirPath in extensionDirs) {
        NSArray<NSString *> *entries = [[fileManager contentsOfDirectoryAtPath:dirPath error:nil]
            sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
        for (NSString *entryName in entries) {
            if (![entryName hasSuffix:@".appex"]) {
                continue;
            }
            NSString *fullPath = [[dirPath stringByAppendingPathComponent:entryName] stringByStandardizingPath];
            if ([seenPaths containsObject:fullPath]) {
                continue;
            }
            if (isSettingsAppExtension(fullPath, entryName, fileManager)) {
                [seenPaths addObject:fullPath];
                [collectedPaths addObject:fullPath];
            }
        }
    }

    NSString *userPrefPanesDir = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/PreferencePanes"];
    NSArray<NSString *> *prefPaneDirs = @[
        @"/System/Library/PreferencePanes",
        @"/Library/PreferencePanes",
        userPrefPanesDir
    ];
    for (NSString *prefPanesDir in prefPaneDirs) {
        NSArray<NSString *> *prefEntries = [[fileManager contentsOfDirectoryAtPath:prefPanesDir error:nil]
            sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
        for (NSString *entryName in prefEntries) {
            if (![entryName hasSuffix:@".prefPane"]) {
                continue;
            }
            NSString *fullPath = [[prefPanesDir stringByAppendingPathComponent:entryName] stringByStandardizingPath];
            if (![seenPaths containsObject:fullPath]) {
                [seenPaths addObject:fullPath];
                [collectedPaths addObject:fullPath];
            }
        }
    }

    NSString *coreServicesDir = @"/System/Library/CoreServices";
    NSArray<NSString *> *coreServiceEntries = [[fileManager contentsOfDirectoryAtPath:coreServicesDir error:nil]
        sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
    for (NSString *entryName in coreServiceEntries) {
        if (![entryName hasSuffix:@".app"]) {
            continue;
        }
        NSString *fullPath = [[coreServicesDir stringByAppendingPathComponent:entryName] stringByStandardizingPath];
        if ([seenPaths containsObject:fullPath]) {
            continue;
        }
        NSString *infoPlistPath = [fullPath stringByAppendingPathComponent:@"Contents/Info.plist"];
        NSDictionary *infoDict = [NSDictionary dictionaryWithContentsOfFile:infoPlistPath];
        if (infoDict != nil && bundleHasIconMetadata(fullPath, infoDict, fileManager)) {
            [seenPaths addObject:fullPath];
            [collectedPaths addObject:fullPath];
        }
    }

    NSArray<NSString *> *sidebarAppPaths = @[
        @"/System/Applications/Passwords.app",
        @"/System/Applications/System Settings.app"
    ];
    for (NSString *sidebarAppPath in sidebarAppPaths) {
        NSString *standardizedPath = [sidebarAppPath stringByStandardizingPath];
        if (![seenPaths containsObject:standardizedPath] && [fileManager fileExistsAtPath:standardizedPath]) {
            [seenPaths addObject:standardizedPath];
            [collectedPaths addObject:standardizedPath];
        }
    }

    return collectedPaths;
}

static NSArray<NSString *> *collectApplicationBundlePaths(NSFileManager *fileManager, NSUInteger maxEntries) {
    NSMutableArray<NSString *> *collectedPaths = [NSMutableArray array];
    NSMutableSet<NSString *> *seenPaths = [NSMutableSet set];

    NSString *userAppsDir = [NSHomeDirectory() stringByAppendingPathComponent:@"Applications"];
    NSArray<NSString *> *appDirs = @[
        @"/Applications",
        @"/System/Applications",
        @"/System/Applications/Utilities",
        userAppsDir
    ];

    for (NSString *dirPath in appDirs) {
        NSArray<NSString *> *entries = [[fileManager contentsOfDirectoryAtPath:dirPath error:nil]
            sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
        for (NSString *entryName in entries) {
            if (![entryName hasSuffix:@".app"]) {
                continue;
            }
            NSString *fullPath = [[dirPath stringByAppendingPathComponent:entryName] stringByStandardizingPath];
            if ([seenPaths containsObject:fullPath]) {
                continue;
            }
            [seenPaths addObject:fullPath];
            [collectedPaths addObject:fullPath];
            if (collectedPaths.count >= maxEntries) {
                return collectedPaths;
            }
        }
    }

    return collectedPaths;
}

static ISImageDescriptor *buildSizedDescriptor(Class descriptorClass, CGFloat pointSize, CGFloat scaleFactor, NSInteger appearanceValue) {
    ISImageDescriptor *descriptorObj = nil;
    @try {
        descriptorObj = [[descriptorClass alloc]
            initWithSize:CGSizeMake(pointSize, pointSize)
            scale:scaleFactor];
        if (descriptorObj != nil) {
            if ([descriptorObj respondsToSelector:@selector(setIgnoreCache:)]) {
                descriptorObj.ignoreCache = NO;
            }
            if ([descriptorObj respondsToSelector:@selector(setAppearance:)]) {
                descriptorObj.appearance = appearanceValue;
            }
        }
    } @catch (NSException *caughtException) {
        (void)caughtException;
        descriptorObj = nil;
    }
    return descriptorObj;
}

static ISImageDescriptor *buildTableUIDescriptor(void *iconServicesHandle, Class descriptorClass, CGFloat scaleFactor, NSInteger appearanceValue) {
    ISImageDescriptor *descriptorObj = nil;
    @try {
        if (iconServicesHandle != NULL && [descriptorClass respondsToSelector:@selector(imageDescriptorNamed:)]) {
            void *symbolPtr = dlsym(iconServicesHandle, "kISImageDescriptorTableUIName");
            if (symbolPtr != NULL) {
                NSString *tableUIName = *(__unsafe_unretained NSString **)symbolPtr;
                if ([tableUIName isKindOfClass:[NSString class]] && tableUIName.length > 0) {
                    descriptorObj = [descriptorClass imageDescriptorNamed:tableUIName];
                }
            }
        }
        if (descriptorObj == nil) {
            descriptorObj = [[descriptorClass alloc] initWithSize:CGSizeMake(28.0, 28.0) scale:scaleFactor];
        } else if ([descriptorObj respondsToSelector:@selector(setScale:)]) {
            descriptorObj.scale = scaleFactor;
        }
        if (descriptorObj != nil) {
            if ([descriptorObj respondsToSelector:@selector(setIgnoreCache:)]) {
                descriptorObj.ignoreCache = NO;
            }
            if ([descriptorObj respondsToSelector:@selector(setAppearance:)]) {
                descriptorObj.appearance = appearanceValue;
            }
        }
    } @catch (NSException *caughtException) {
        (void)caughtException;
        descriptorObj = nil;
    }
    return descriptorObj;
}

static void warmupBundleList(
    Class iconClass,
    NSArray<NSString *> *bundlePaths,
    NSArray<ISImageDescriptor *> *descriptors,
    NSUInteger *processedEntriesPtr,
    NSUInteger *preparedCountPtr,
    NSUInteger *skippedCountPtr
) {
    for (NSString *bundlePath in bundlePaths) {
        @autoreleasepool {
            NSUInteger handledInBundle = 0;
            @try {
                NSURL *bundleURL = [NSURL fileURLWithPath:bundlePath];
                ISIcon *iconObj = [[iconClass alloc] initWithURL:bundleURL];
                if (iconObj == nil) {
                    *skippedCountPtr += descriptors.count;
                    handledInBundle = descriptors.count;
                } else {
                    if ([iconObj respondsToSelector:@selector(prepareImagesForImageDescriptors:)]) {
                        [iconObj prepareImagesForImageDescriptors:descriptors];
                    }
                    for (ISImageDescriptor *descriptorObj in descriptors) {
                        IFImage *imageObj = nil;
                        if ([iconObj respondsToSelector:@selector(imageForDescriptor:)]) {
                            imageObj = [iconObj imageForDescriptor:descriptorObj];
                        }
                        if (imageObj != nil &&
                            [imageObj respondsToSelector:@selector(CGImage)] &&
                            [imageObj CGImage] != NULL) {
                            (*preparedCountPtr)++;
                        } else {
                            (*skippedCountPtr)++;
                        }
                        handledInBundle++;
                    }
                }
            } @catch (NSException *caughtException) {
                (void)caughtException;
                if (descriptors.count > handledInBundle) {
                    *skippedCountPtr += (descriptors.count - handledInBundle);
                }
            }
        }
        (*processedEntriesPtr)++;
        if (((*processedEntriesPtr) % 8) == 0) {
            usleep(4000);
        }
    }
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        unsigned int delaySeconds = 0;
        NSInteger forcedAppearance = -1;
        for (int argIndex = 1; argIndex < argc; argIndex++) {
            if (strcmp(argv[argIndex], "--delay") == 0) {
                if (argIndex + 1 >= argc) {
                    fprintf(stderr, "icon_warmup: missing value for --delay\n");
                    return 2;
                }
                char *parseEnd = NULL;
                long parsedValue = strtol(argv[argIndex + 1], &parseEnd, 10);
                if (parseEnd == argv[argIndex + 1] || *parseEnd != '\0' || parsedValue < 0 || parsedValue > 600) {
                    fprintf(stderr, "icon_warmup: invalid --delay value: %s\n", argv[argIndex + 1]);
                    return 2;
                }
                delaySeconds = (unsigned int)parsedValue;
                argIndex++;
            } else if (strcmp(argv[argIndex], "--appearance") == 0) {
                if (argIndex + 1 >= argc) {
                    fprintf(stderr, "icon_warmup: missing value for --appearance\n");
                    return 2;
                }
                const char *appearanceArg = argv[argIndex + 1];
                if (strcmp(appearanceArg, "0") == 0) {
                    forcedAppearance = 0;
                } else if (strcmp(appearanceArg, "1") == 0) {
                    forcedAppearance = 1;
                } else if (strcmp(appearanceArg, "auto") == 0) {
                    forcedAppearance = -1;
                } else {
                    fprintf(stderr, "icon_warmup: invalid --appearance value: %s\n", appearanceArg);
                    return 2;
                }
                argIndex++;
            } else if (strcmp(argv[argIndex], "--help") == 0) {
                printf("Usage: icon_warmup [--delay <seconds>] [--appearance <0|1|auto>]\n");
                return 0;
            } else {
                fprintf(stderr, "icon_warmup: unknown argument: %s\n", argv[argIndex]);
                return 2;
            }
        }

        setpriority(PRIO_PROCESS, 0, 15);
        setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_THROTTLE);
        installSignalHandlers();

        if (delaySeconds > 0) {
            alarm(delaySeconds + 90);
            sleepSeconds(delaySeconds);
        } else {
            alarm(60);
        }

        NSString *storeIndexPath = resolveStoreIndexPath();
        waitForStoreIndexStable(storeIndexPath, 20);

        alarm(90);
        double warmupStartMs = monotonicMilliseconds();

        dlopen("/System/Library/PrivateFrameworks/IconFoundation.framework/IconFoundation", RTLD_NOW);
        void *iconServicesHandle = dlopen("/System/Library/PrivateFrameworks/IconServices.framework/IconServices", RTLD_NOW);
        Class iconClass = objc_getClass("ISIcon");
        Class descriptorClass = objc_getClass("ISImageDescriptor");
        if (iconServicesHandle == NULL || iconClass == Nil || descriptorClass == Nil) {
            fprintf(stderr, "icon_warmup: failed to load IconServices classes\n");
            return 1;
        }

        CGFloat scaleFactor = detectBackingScaleFactor();
        NSInteger appearanceValue = (forcedAppearance >= 0) ? forcedAppearance : detectIconAppearance();

        NSMutableArray<ISImageDescriptor *> *settingsDescriptors = [NSMutableArray array];
        ISImageDescriptor *desc32 = buildSizedDescriptor(descriptorClass, 32.0, scaleFactor, appearanceValue);
        ISImageDescriptor *desc24 = buildSizedDescriptor(descriptorClass, 24.0, scaleFactor, appearanceValue);
        ISImageDescriptor *descTable = buildTableUIDescriptor(iconServicesHandle, descriptorClass, scaleFactor, appearanceValue);
        if (desc32 != nil) {
            [settingsDescriptors addObject:desc32];
        }
        if (desc24 != nil) {
            [settingsDescriptors addObject:desc24];
        }
        if (descTable != nil) {
            [settingsDescriptors addObject:descTable];
        }

        NSMutableArray<ISImageDescriptor *> *appDescriptors = [NSMutableArray array];
        ISImageDescriptor *desc128 = buildSizedDescriptor(descriptorClass, 128.0, scaleFactor, appearanceValue);
        ISImageDescriptor *desc64 = buildSizedDescriptor(descriptorClass, 64.0, scaleFactor, appearanceValue);
        if (desc128 != nil) {
            [appDescriptors addObject:desc128];
        }
        if (desc64 != nil) {
            [appDescriptors addObject:desc64];
        }

        NSFileManager *fileManager = [NSFileManager defaultManager];
        NSArray<NSString *> *settingsPaths = collectSettingsBundlePaths(fileManager);
        NSArray<NSString *> *appPaths = collectApplicationBundlePaths(fileManager, 300);

        NSUInteger processedEntries = 0;
        NSUInteger preparedCount = 0;
        NSUInteger skippedCount = 0;

        warmupBundleList(iconClass, appPaths, appDescriptors, &processedEntries, &preparedCount, &skippedCount);
        warmupBundleList(iconClass, settingsPaths, settingsDescriptors, &processedEntries, &preparedCount, &skippedCount);

        double warmupElapsedMs = monotonicMilliseconds() - warmupStartMs;
        char finishTimeBuf[32];
        formatLocalTimestamp(finishTimeBuf, sizeof(finishTimeBuf));
        NSUInteger totalScanned = settingsPaths.count + appPaths.count;

        printf("%s icon_warmup status=ok scanned=%lu settings=%lu apps=%lu prepared=%lu skipped=%lu elapsed_ms=%.1f appearance=%ld scale=%.1f\n",
               finishTimeBuf,
               (unsigned long)totalScanned,
               (unsigned long)settingsPaths.count,
               (unsigned long)appPaths.count,
               (unsigned long)preparedCount,
               (unsigned long)skippedCount,
               warmupElapsedMs,
               (long)appearanceValue,
               (double)scaleFactor);
        fflush(stdout);
        return 0;
    }
}
