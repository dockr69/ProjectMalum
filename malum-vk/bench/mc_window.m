#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <stdio.h>
#include "mc_window.h"

static NSWindow *window_;

void *mc_window_open(int width, int height, int fullscreen) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if (!NSScreen.mainScreen) {
        fprintf(stderr, "no screen: is this process in the user's graphical session?\n");
        return NULL;
    }
    const NSRect screen = NSScreen.mainScreen.frame;
    const CGFloat scale = NSScreen.mainScreen.backingScaleFactor;
    const NSRect frame = fullscreen ? screen : NSMakeRect(40, 40, width / scale, height / scale);
    NSWindow *window = window_ = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:fullscreen ? NSWindowStyleMaskBorderless : NSWindowStyleMaskTitled
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (fullscreen) window.level = NSMainMenuWindowLevel + 1;
    window.title = @"mc_bench";
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.contentsScale = scale;
    window.contentView.layer = layer; /* before wantsLayer: the view hosts it */
    window.contentView.wantsLayer = YES;
    [NSApp finishLaunching];
    [window makeKeyAndOrderFront:nil];
    [window orderFrontRegardless]; /* a tool started from a shell is not the active application */
    [NSApp activateIgnoringOtherApps:YES];
    mc_window_events();
    return (__bridge_retained void *)layer;
}

void mc_window_events(void) {
    @autoreleasepool {
        for (NSEvent *event; (event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                         untilDate:nil
                                                            inMode:NSDefaultRunLoopMode
                                                           dequeue:YES]);)
            [NSApp sendEvent:event];
        [CATransaction flush];
    }
}

void mc_window_hide(void) {
    [window_ orderOut:nil];
    mc_window_events();
}

/* CGWindowListCreateImage is gone from the SDK but not from the system; its replacement needs the permission even
 * for the process's own window. */
typedef CGImageRef (*list_image_fn)(CGRect, uint32_t, uint32_t, uint32_t);

static NSDictionary *window_info(void) {
    NSArray *all = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow,
                                                                (CGWindowID)window_.windowNumber));
    return all.count ? all[0] : nil;
}

int mc_window_describe(void) {
    @autoreleasepool {
        NSDictionary *w = window_info();
        CGRect r = CGRectZero;
        if (w) CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r);
        printf("screen: window %s, on screen %s, not covered %s, level %d, %.0fx%.0f at %.0f,%.0f; layer %.0fx%.0f\n",
               w ? "listed" : "NOT LISTED", [w[(id)kCGWindowIsOnscreen] boolValue] ? "yes" : "NO",
               window_.occlusionState & NSWindowOcclusionStateVisible ? "yes" : "NO",
               [w[(id)kCGWindowLayer] intValue], r.size.width, r.size.height, r.origin.x, r.origin.y,
               window_.contentView.layer.bounds.size.width, window_.contentView.layer.bounds.size.height);
        NSDictionary *s = CFBridgingRelease(CGSessionCopyCurrentDictionary());
        printf("screen: session %s, on the console %s, locked %s; %lu display(s), main one asleep %s\n",
               s ? "graphical" : "NONE", [s[@"kCGSSessionOnConsoleKey"] boolValue] ? "yes" : "NO",
               [s[@"CGSSessionScreenIsLocked"] boolValue] ? "YES" : "no", (unsigned long)NSScreen.screens.count,
               CGDisplayIsAsleep(CGMainDisplayID()) ? "YES" : "no");
        return [w[(id)kCGWindowIsOnscreen] boolValue];
    }
}

int mc_window_shows(int display, int colour) {
    @autoreleasepool {
        const list_image_fn list_image = (list_image_fn)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
        if (!list_image || (display && !CGPreflightScreenCaptureAccess())) return -1;
        CGImageRef image = NULL;
        if (display) {
            CGRect r = CGRectZero;
            NSDictionary *w = window_info();
            if (!w || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r))
                return -1;
            /* a small piece in the middle: nothing else of the screen is read */
            r = CGRectMake(CGRectGetMidX(r) - 8, CGRectGetMidY(r) - 8, 16, 16);
            image = list_image(r, kCGWindowListOptionOnScreenOnly, kCGNullWindowID, 0);
        } else {
            image = list_image(CGRectNull, kCGWindowListOptionIncludingWindow, (uint32_t)window_.windowNumber,
                               kCGWindowImageBoundsIgnoreFraming);
        }
        if (!image) return -1;
        uint8_t p[4] = {0};
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef one = CGBitmapContextCreate(p, 1, 1, 8, 4, srgb, (uint32_t)kCGImageAlphaPremultipliedLast);
        const size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image);
        CGImageRef middle = CGImageCreateWithImageInRect(image, CGRectMake(width / 2, height / 2, 1, 1));
        if (one && middle) CGContextDrawImage(one, CGRectMake(0, 0, 1, 1), middle);
        CGImageRelease(middle);
        CGContextRelease(one);
        CGColorSpaceRelease(srgb);
        CGImageRelease(image);
        return colour ? p[1] > 180 && p[0] < 160 && p[2] < 150 : p[0] > 180 && p[2] > 180 && p[1] < 100;
    }
}
