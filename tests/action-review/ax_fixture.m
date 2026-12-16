#import <AppKit/AppKit.h>

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 400, 200)
                                                     styleMask:NSTitledWindowMask
                                                       backing:NSBackingStoreBuffered
                                                         defer:NO];
        [window setTitle:@"Temporary Accessibility test"];
        [window setAnimationBehavior:NSWindowAnimationBehaviorNone];
        NSButton *button = [[NSButton alloc] initWithFrame:NSMakeRect(100, 80, 200, 40)];
        [button setTitle:@"Show preview"];
        [[window contentView] addSubview:button];
        [window center];
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];

        NSRect rect = [window convertRectToScreen:[button frame]];
        NSScreen *primary = [[NSScreen screens] objectAtIndex:0];
        printf("Expected Show preview at [%.0f,%.0f]\n",
               NSMidX(rect), NSMaxY([primary frame]) - NSMidY(rect));
        fflush(stdout);
        [NSApp performSelector:@selector(terminate:) withObject:nil afterDelay:180];
        [NSApp run];
        [button release];
        [window release];
    }
    return 0;
}
