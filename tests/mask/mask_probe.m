/* Captures the main display with cu_screenshot, masked with nothing kept
   and unmasked, and reports the colour at the centre of the red window of
   the pid it is given (tests/mask-live.sh). Exit 77 when the screen is
   locked, as a masked capture then is not one. */
#import <AppKit/AppKit.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/backend.h"

void core_shutdown(void) {}
bool loop_stopping(void) { return false; }

/* The centre of the pid's first on-screen window, in global points. */
static bool window_centre(pid_t pid, CGPoint *c)
{
    CFArrayRef raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    CFIndex i, n = raw ? CFArrayGetCount(raw) : 0;
    bool found = false;
    for (i = 0; i < n && !found; i++) {
        CFDictionaryRef w = CFArrayGetValueAtIndex(raw, i);
        int owner = 0;
        CGRect r;
        CFNumberGetValue(CFDictionaryGetValue(w, kCGWindowOwnerPID), kCFNumberIntType, &owner);
        if (owner != pid) continue;
        if (!CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(w, kCGWindowBounds), &r)) continue;
        c->x = CGRectGetMidX(r);
        c->y = CGRectGetMidY(r);
        found = true;
    }
    if (raw) CFRelease(raw);
    return found;
}

/* "R G B" at the point of a capture, from its JPEG. */
static bool colour_at(const cu_shot *s, CGPoint p, int rgb[3])
{
    NSData *jpeg = [[[NSData alloc] initWithBase64EncodedString:[NSString stringWithUTF8String:s->base64]
                                                        options:0] autorelease];
    NSBitmapImageRep *rep = jpeg ? [NSBitmapImageRep imageRepWithData:jpeg] : nil;
    CGRect b = CGDisplayBounds(s->display_id);
    NSColor *c;
    NSInteger x = (NSInteger)((p.x - b.origin.x) * s->width / b.size.width);
    NSInteger y = (NSInteger)((p.y - b.origin.y) * s->height / b.size.height);
    if (!rep) return false;
    c = [[rep colorAtX:x y:y] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
    if (!c) return false;
    rgb[0] = (int)([c redComponent] * 255 + 0.5);
    rgb[1] = (int)([c greenComponent] * 255 + 0.5);
    rgb[2] = (int)([c blueComponent] * 255 + 0.5);
    return true;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        cu_mask none = { NULL, 0, false };
        cu_shot shot;
        cu_error err;
        CGPoint centre;
        int rgb[3];
        CFDictionaryRef session = CGSessionCopyCurrentDictionary();
        CFTypeRef locked = session ? CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked")) : NULL;
        if (argc != 2) return 2;
        if (locked && CFBooleanGetValue((CFBooleanRef)locked)) {
            printf("locked: yes\n");
            return 77;
        }
        cu_backend_init();
        if (!window_centre(atoi(argv[1]), &centre)) {
            printf("window: not found\n");
            return 1;
        }
        if (!cu_screenshot(NULL, 0.9, 0, NULL, &shot, &err) || !colour_at(&shot, centre, rgb)) return 1;
        printf("unmasked: %d %d %d, masked windows %lu\n", rgb[0], rgb[1], rgb[2], (unsigned long)shot.masked);
        free(shot.base64);
        if (!cu_screenshot(NULL, 0.9, 0, &none, &shot, &err) || !colour_at(&shot, centre, rgb)) return 1;
        printf("masked: %d %d %d, masked windows %lu\n", rgb[0], rgb[1], rgb[2], (unsigned long)shot.masked);
        free(shot.base64);
        return 0;
    }
}
