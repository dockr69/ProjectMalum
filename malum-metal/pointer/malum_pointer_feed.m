// malum_pointer_feed [FILE] - tells the plug-in where the pointer is and what it looks like (pointer_file.h), for a
// screen whose compositor draws none. It opens no window, so a movement costs no desktop frame. Run it in the user's
// session. Build: xcrun clang -fobjc-arc -O2 -Wall -framework Cocoa malum_pointer_feed.m -o malum_pointer_feed
#import <Cocoa/Cocoa.h>
#include <fcntl.h>
#include <unistd.h>
#include "../pointer_file.h"

static int gFile = -1;
static MalumPointer gHead = {.magic = MALUM_POINTER_MAGIC, .visible = 1};
static uint32_t gImage[MALUM_POINTER_SIDE * MALUM_POINTER_SIDE];

// odd while the pixels and the rest are not all there
static void publish(bool image) {
    gHead.seq += 1;
    pwrite(gFile, &gHead, sizeof gHead, 0);
    if (image) pwrite(gFile, gImage, 4ull * gHead.width * gHead.height, sizeof gHead);
    gHead.seq += 1;
    pwrite(gFile, &gHead, sizeof gHead, 0);
}

// true: another picture than before
static bool picture(CGFloat desktop) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    NSCursor *c = NSCursor.currentSystemCursor ?: NSCursor.arrowCursor;
#pragma clang diagnostic pop
    const NSSize size = c.image.size;
    const uint32_t scale = MAX(size.width, size.height) * desktop * 2 <= MALUM_POINTER_SIDE ? 2 : 1;
    const uint32_t width = MIN((uint32_t)ceil(size.width * desktop * scale), MALUM_POINTER_SIDE);
    const uint32_t height = MIN((uint32_t)ceil(size.height * desktop * scale), MALUM_POINTER_SIDE);
    static uint32_t now[MALUM_POINTER_SIDE * MALUM_POINTER_SIDE];
    if (!width || !height) return false;
    memset(now, 0, sizeof now);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context =
        CGBitmapContextCreate(now, width, height, 8, 4 * width, space,
                              (uint32_t)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (!context) return false;
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:context flipped:NO];
    [c.image drawInRect:NSMakeRect(0, 0, width, height)];
    [NSGraphicsContext restoreGraphicsState];
    CGContextRelease(context);
    const int32_t hotX = (int32_t)lround(c.hotSpot.x * desktop * scale);
    const int32_t hotY = (int32_t)lround(c.hotSpot.y * desktop * scale);
    if (width == gHead.width && height == gHead.height && scale == gHead.scale && hotX == gHead.hot_x &&
        hotY == gHead.hot_y && !memcmp(now, gImage, 4ull * width * height))
        return false;
    gHead.width = width, gHead.height = height, gHead.scale = scale, gHead.hot_x = hotX, gHead.hot_y = hotY;
    memcpy(gImage, now, sizeof now);
    return true;
}

static void step(void) {
    static unsigned tick;
    static CGFloat desktop = 1, top;
    NSScreen *screen = NSScreen.screens.firstObject;
    if (screen) desktop = screen.backingScaleFactor, top = NSMaxY(screen.frame);
    const bool image = (tick % 12 == 0 || !gHead.width) && picture(desktop);
    const NSPoint p = NSEvent.mouseLocation; // points, from the bottom left
    const int32_t x = (int32_t)lround(p.x * desktop), y = (int32_t)lround((top - p.y) * desktop);
    const bool moved = x != gHead.x || y != gHead.y;
    gHead.x = x, gHead.y = y;
    if (gHead.width && (image || moved || tick % 120 == 0)) publish(image); // once a second in any case
    ++tick;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *path = argc > 1 ? argv[1] : MALUM_POINTER_PATH;
        unlink(path);
        gFile = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (gFile < 0) {
            perror(path);
            return 1;
        }
        NSApplication *app = NSApplication.sharedApplication;
        [app setActivationPolicy:NSApplicationActivationPolicyProhibited];
        NSTimer *timer = [NSTimer timerWithTimeInterval:1.0 / 120
                                                repeats:YES
                                                  block:^(NSTimer *_) {
                                                    @autoreleasepool {
                                                        step();
                                                    }
                                                  }];
        timer.tolerance = 0.001;
        [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
        [app run];
    }
    return 0;
}
