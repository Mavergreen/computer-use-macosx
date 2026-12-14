/* An app with no bundle id, like a Tk or Java window started from a
   terminal: one red window at the floating level, until killed. */
#import <AppKit/AppKit.h>

int main(void)
{
    @autoreleasepool {
        NSWindow *w;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, 300, 200)
                                        styleMask:NSBorderlessWindowMask
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
        [w setBackgroundColor:[NSColor redColor]];
        [w setLevel:NSFloatingWindowLevel];
        [w orderFrontRegardless];
        [NSApp run];
    }
    return 0;
}
