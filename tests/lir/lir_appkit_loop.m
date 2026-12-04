/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_appkit_loop.m - Observe hosted Xray updates to a drawing AppKit view
 */
#import <AppKit/AppKit.h>

#include "lir_appkit_loop.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { APPKIT_SAMPLE_LIMIT = 256 };

typedef struct AppKitObservation {
    uint64_t updated, drawn;
} AppKitObservation;

@interface LirAppKitLabel : NSTextField
@property(nonatomic) unsigned sample;
@property(nonatomic) uint64_t drawn;
@end

@implementation LirAppKitLabel
- (void)drawRect:(NSRect)rect {
    [super drawRect:rect];
    if (self.sample != 0 && !self.drawn) self.drawn = xr_time_monotonic_ns();
}
@end

@interface LirAppKitObserver : NSObject {
@public
    AppKitObservation rows[APPKIT_SAMPLE_LIMIT];
}
@property(nonatomic, strong) NSWindow *window;
@property(nonatomic, strong) LirAppKitLabel *label;
@property(nonatomic, strong) NSBitmapImageRep *drawing;
@property(nonatomic, strong) NSTimer *finalPaint;
@property(nonatomic) CFRunLoopSourceRef source;
@property(nonatomic) uint64_t mainThread;
@property(nonatomic) unsigned expected;
@property(nonatomic) unsigned observed;
@property(nonatomic) unsigned turns;
@property(nonatomic) unsigned nextSample;
@property(nonatomic) bool hasDigit;
@property(nonatomic) bool bitmapMode;
@property(nonatomic) bool quit;
@property(nonatomic) int input;
@property(nonatomic) int originalOutput;
@end

@implementation LirAppKitObserver
@end

static void require(bool condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "AppKit loop: %s\n", message);
    exit(2);
}

static unsigned expected_samples(void) {
    const char *setting = getenv("XRAY_APPKIT_SAMPLES");
    if (!setting) return APPKIT_SAMPLE_LIMIT;
    char *end = NULL;
    long count = strtol(setting, &end, 10);
    require(end != setting && !*end && count > 0 && count <= APPKIT_SAMPLE_LIMIT, "invalid sample count");
    return (unsigned)count;
}

static void stop_loop(LirAppKitObserver *observer) {
    require([NSThread isMainThread], "only the application thread may stop the loop");
    observer.quit = true;
    [NSApp stop:nil];
    // NSApplication finishes the current event after it is told to stop.
    NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
        modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0];
    [NSApp postEvent:wake atStart:YES];
}

static void collect_passive_paint(LirAppKitObserver *observer) {
    if (!observer.observed) return;
    AppKitObservation *row = &observer->rows[observer.observed - 1];
    uint64_t painted = observer.label.drawn;
    if (painted >= row->updated) row->drawn = painted;
}

static void observe_update(LirAppKitObserver *observer) {
    unsigned sample = observer.nextSample;
    require(observer.hasDigit && sample == observer.observed + 1 && sample <= observer.expected,
        "guest updates must arrive once in sample order");
    require(xr_thread_current_id() == observer.mainThread && observer.window.isVisible,
        "updates must reach the visible window on the process main thread");

    if (!observer.bitmapMode) collect_passive_paint(observer);
    LirAppKitLabel *label = observer.label;
    NSString *value = [NSString stringWithFormat:@"%u", sample];
    label.sample = sample;
    label.stringValue = value;
    require([label.stringValue isEqualToString:value], "AppKit did not retain the new label value");
    uint64_t updated = xr_time_monotonic_ns();
    require(updated != 0, "cannot read the AppKit update timestamp");
    label.drawn = 0;
    uint64_t drawn = 0;
    if (observer.bitmapMode) {
        if (!observer.drawing) {
            observer.drawing = [label bitmapImageRepForCachingDisplayInRect:label.bounds];
            require(observer.drawing != nil, "cannot request an AppKit drawing surface");
        }
        [label cacheDisplayInRect:label.bounds toBitmapImageRep:observer.drawing];
        drawn = label.drawn;
        require(drawn >= updated, "AppKit did not draw the updated control");
    }
    [label setNeedsDisplay:YES];
    observer->rows[observer.observed++] = (AppKitObservation){updated, drawn};
    observer.nextSample = 0;
    observer.hasDigit = false;
}

static void collect_updates(LirAppKitObserver *observer) {
    // Each guest update writes one small integer from the main task. Reading
    // after the drain returns keeps AppKit calls outside the scheduler lease.
    char bytes[128];
    for (;;) {
        ssize_t count = read(observer.input, bytes, sizeof(bytes));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 && errno == EAGAIN) break;
        require(count > 0, "cannot read the guest update pipe");
        for (ssize_t i = 0; i < count; ++i) {
            unsigned char byte = (unsigned char)bytes[i];
            if (byte == '\n') observe_update(observer);
            else {
                require(byte >= '0' && byte <= '9' && observer.nextSample <= APPKIT_SAMPLE_LIMIT / 10,
                    "expected a guest sample number");
                observer.nextSample = observer.nextSample * 10 + (unsigned)(byte - '0');
                observer.hasDigit = true;
            }
        }
    }
}

static void appkit_drain(void *context) {
    LirAppKitObserver *observer = (__bridge LirAppKitObserver *)context;
    if (observer.quit) return;
    ++observer.turns;
    (void)xrt_main_drain(0);
    collect_updates(observer);
    if (observer.quit || observer.observed != observer.expected) return;
    if (observer.bitmapMode) {
        stop_loop(observer);
    } else if (!observer.finalPaint) {
        // Wait across a display interval so the final normal repaint can be
        // observed before the harness closes the window.
        observer.finalPaint = [NSTimer scheduledTimerWithTimeInterval:0.050 repeats:NO block:^(NSTimer *timer) {
            (void)timer;
            collect_passive_paint(observer);
            stop_loop(observer);
        }];
    }
}

static void appkit_post(void *context) {
    LirAppKitObserver *observer = (__bridge LirAppKitObserver *)context;
    CFRunLoopSourceSignal(observer.source);
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

static void appkit_quit(void *context) {
    stop_loop((__bridge LirAppKitObserver *)context);
}

static void open_output_pipe(LirAppKitObserver *observer) {
    int ends[2];
    require(pipe(ends) == 0, "cannot create the guest update pipe");
    observer.input = ends[0];
    observer.originalOutput = dup(STDOUT_FILENO);
    require(observer.originalOutput >= 0 && fcntl(ends[0], F_SETFL, O_NONBLOCK) == 0 &&
        dup2(ends[1], STDOUT_FILENO) >= 0 && close(ends[1]) == 0, "cannot route guest stdout");
}

XR_FUNC XrtHostLoop host_loop_fixture(LirHostLoopFixture *fixture) {
    @autoreleasepool {
        require([NSThread isMainThread], "AppKit requires the process main thread");
        NSApplication *app = [NSApplication sharedApplication];
        require([app setActivationPolicy:NSApplicationActivationPolicyAccessory], "cannot attach to AppKit");

        LirAppKitObserver *observer = [LirAppKitObserver new];
        observer.mainThread = xr_thread_current_id();
        observer.expected = expected_samples();
        const char *mode = getenv("XRAY_APPKIT_MODE");
        if (mode) {
            require(!strcmp(mode, "idle") || !strcmp(mode, "bitmap"), "invalid AppKit observation mode");
            observer.bitmapMode = strcmp(mode, "bitmap") == 0;
        }
        NSRect frame = NSMakeRect(32, 32, 240, 72);
        observer.window = [[NSWindow alloc] initWithContentRect:frame
            styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        observer.window.releasedWhenClosed = NO;
        observer.window.title = @"Xray AppKit latency";
        observer.label = [[LirAppKitLabel alloc] initWithFrame:NSMakeRect(16, 24, 200, 24)];
        observer.label.editable = NO;
        observer.label.stringValue = @"Waiting for Xray";
        [observer.window.contentView addSubview:observer.label];
        [observer.window orderFrontRegardless];

        fixture->observer = (__bridge_retained void *)observer;
        CFRunLoopSourceContext source = {.info = fixture->observer, .perform = appkit_drain};
        observer.source = CFRunLoopSourceCreate(kCFAllocatorDefault, 0, &source);
        require(observer.source != NULL, "cannot create the AppKit run-loop source");
        CFRunLoopAddSource(CFRunLoopGetMain(), observer.source, kCFRunLoopCommonModes);
        open_output_pipe(observer);
        return (XrtHostLoop){appkit_post, appkit_quit, fixture->observer};
    }
}

XR_FUNC void host_loop_run(void *fixture_context) {
    LirHostLoopFixture *fixture = fixture_context;
    LirAppKitObserver *observer = (__bridge LirAppKitObserver *)fixture->observer;
    @autoreleasepool {
        NSTimer *deadline = [NSTimer scheduledTimerWithTimeInterval:10.0 repeats:NO block:^(NSTimer *timer) {
            (void)timer;
            stop_loop(observer);
        }];
        [NSApp run];
        [deadline invalidate];
        [observer.finalPaint invalidate];
        observer.finalPaint = nil;
    }
}

XR_FUNC void host_loop_destroy(LirHostLoopFixture *fixture) {
    @autoreleasepool {
        LirAppKitObserver *observer = (__bridge_transfer LirAppKitObserver *)fixture->observer;
        fixture->observer = NULL;
        CFRunLoopSourceInvalidate(observer.source);
        CFRelease(observer.source);
        [observer.window orderOut:nil];
        require(dup2(observer.originalOutput, STDOUT_FILENO) >= 0 &&
            close(observer.originalOutput) == 0 && close(observer.input) == 0, "cannot restore stdout");
        require(!observer.hasDigit && observer.observed == observer.expected && observer.turns > observer.observed,
            "AppKit loop did not receive one initial dispatch followed by every update");
        for (unsigned i = 0; i < observer.observed; ++i) {
            AppKitObservation row = observer->rows[i];
            printf("appkit update %u %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                i + 1, row.updated, row.drawn, observer.mainThread);
        }
        printf("appkit turns %u\n", observer.turns);
    }
}
