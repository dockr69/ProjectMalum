#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include "mc_window.h"

void *mc_window_open(int width, int height, int fullscreen) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    const NSRect screen = NSScreen.mainScreen.frame;
    const CGFloat scale = NSScreen.mainScreen.backingScaleFactor;
    const NSRect frame = fullscreen ? screen : NSMakeRect(40, 40, width / scale, height / scale);
    NSWindow *window = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:fullscreen ? NSWindowStyleMaskBorderless : NSWindowStyleMaskTitled
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (fullscreen) window.level = NSMainMenuWindowLevel + 1;
    window.title = @"mc_bench";
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.contentsScale = scale;
    window.contentView.wantsLayer = YES;
    window.contentView.layer = layer;
    [window makeKeyAndOrderFront:nil];
    [NSApp finishLaunching];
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
