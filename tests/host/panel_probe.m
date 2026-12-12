/* Opens the real approval panel (src/mac/backend.m, cu_panel_open) in this
   process and answers it in-process, for tests/panel-live.sh. No events are
   posted and no other app is touched: the panel's own buttons are pressed
   with performClick:, and its close box with performClose:.

   Rounds, each on the main loop (cu_run_main_loop):
   1. TextEdit (full) and Terminal (click, the commands warning), with a
      flag: "Deny" after 0.5 s. done runs once, with NULL (nothing allowed);
      while open, the panel's window is on screen, its text names the
      client, the apps, their tiers, the warning and the hidden apps, and
      the frontmost app is the one from before.
   2. The same, with Terminal's checkbox cleared, then "Allow for this
      session": done runs once with TextEdit, not Terminal, and the flag.
   3. One app, closed by its close box: done runs once, with NULL.
   4. One app, withdrawn by cu_panel_close: done never runs.
   After each, the panel is off screen and the activation policy is back
   to Prohibited.
   5. A quit Apple event (kAEQuitApplication, as a logout sends), sent to
      this process itself, must not exit the process from inside AppKit:
      it must take the engine's stop path, a SIGTERM to itself. The probe
      watches SIGTERM with a main-queue source, as loop_gcd.m does, and only
      that source prints PASS and exits.

   Prints "ok: ..." per check and "PASS" last, exiting 0, or "FAIL: ..."
   and exits 1. An exit with no PASS (AppKit's own exit) is a failure too.
   Exits 77 when this process has no window server session. */

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/backend.h"
#include "../../src/sys.h"

/* The parts of sys.h and the core that the backend calls. */
double sys_now(void) { return 0; }
void sys_sleep(double seconds) { (void)seconds; }
bool sys_stopping(void) { return false; }
void sys_log(const char *fmt, ...) { (void)fmt; }
void cu_error_set(cu_error *err, const char *fmt, ...)
{
    va_list ap;
    if (!err) return;
    va_start(ap, fmt);
    vsnprintf(err->text, sizeof err->text, fmt, ap);
    va_end(ap);
}

static int g_round, g_calls;
static bool g_null, g_allow[8];
static size_t g_nallow;
static pid_t g_front;

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("FAIL: ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
    exit(1);
}

static void done(const bool *allow, void *ctx)
{
    size_t i;
    if ((intptr_t)ctx != g_round) fail("round %d's done ran with round %ld's ctx", g_round, (long)(intptr_t)ctx);
    if (![NSThread isMainThread]) fail("done ran off the main thread");
    g_calls++;
    g_null = allow == NULL;
    for (i = 0; allow && i < g_nallow; i++) g_allow[i] = allow[i];
}

static pid_t front_pid(void)
{
    NSRunningApplication *a = [[NSWorkspace sharedWorkspace] frontmostApplication];
    return a ? [a processIdentifier] : -1;
}

/* Our one visible panel, or nil. */
static NSPanel *the_panel(void)
{
    NSPanel *found = nil;
    for (NSWindow *w in [NSApp windows])
        if ([w isKindOfClass:[NSPanel class]] && [w isVisible]) {
            if (found) fail("more than one panel is visible");
            found = (NSPanel *)w;
        }
    return found;
}

static bool on_screen(NSInteger number)
{
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    bool seen = false;
    CFIndex i;
    if (!list) return false;
    for (i = 0; i < CFArrayGetCount(list); i++) {
        NSDictionary *info = (NSDictionary *)CFArrayGetValueAtIndex(list, i);
        if ([[info objectForKey:(NSString *)kCGWindowNumber] integerValue] == number) seen = true;
    }
    CFRelease(list);
    return seen;
}

static void collect(NSView *v, NSMutableArray *buttons, NSMutableString *text)
{
    if ([v isKindOfClass:[NSButton class]]) {
        [buttons addObject:v];
        [text appendFormat:@"%@\n", [(NSButton *)v title]];
    } else if ([v isKindOfClass:[NSTextField class]]) {
        [text appendFormat:@"%@\n", [(NSTextField *)v stringValue]];
    }
    for (NSView *sub in [v subviews]) collect(sub, buttons, text);
}

static NSButton *button(NSArray *buttons, NSString *prefix)
{
    for (NSButton *b in buttons)
        if ([[b title] hasPrefix:prefix]) return b;
    fail("no button titled \"%s...\"", [prefix UTF8String]);
    return nil;
}

static void expect_text(NSString *text, NSString *want)
{
    if ([text rangeOfString:want].location == NSNotFound)
        fail("the panel does not say \"%s\"; it says:\n%s", [want UTF8String], [text UTF8String]);
}

static void open_panel(const cu_ask_app *apps, size_t napps, const char *const *flags, size_t nflags)
{
    cu_ask ask;
    cu_error err;
    g_round++;
    g_calls = 0;
    g_nallow = napps + nflags;
    ask.client = "Panel Probe";
    ask.reason = "to check the panel";
    ask.apps = apps;
    ask.napps = napps;
    ask.flags = flags;
    ask.nflags = nflags;
    ask.hide_count = 3;
    if (!cu_panel_open(&ask, done, (void *)(intptr_t)g_round, &err)) fail("round %d: cu_panel_open: %s", g_round, err.text);
    if (g_calls) fail("round %d: done ran inside cu_panel_open", g_round);
}

/* Checks the open panel; its buttons and text into the arrays given. */
static NSPanel *check_open(NSMutableArray *buttons, NSMutableString *text)
{
    NSPanel *p = the_panel();
    if (!p) fail("round %d: no panel is visible", g_round);
    if (!on_screen([p windowNumber])) fail("round %d: the panel's window is not on screen", g_round);
    if (front_pid() != g_front) fail("round %d: the frontmost app changed when the panel opened", g_round);
    if ([NSApp isActive]) fail("round %d: the panel activated this process", g_round);
    if ([NSApp activationPolicy] != NSApplicationActivationPolicyAccessory)
        fail("round %d: the activation policy is not Accessory while the panel shows", g_round);
    /* On every space, and beside a full-screen app (10.7+). */
    if (([p collectionBehavior] & (NSWindowCollectionBehaviorCanJoinAllSpaces |
                                   NSWindowCollectionBehaviorFullScreenAuxiliary)) !=
        (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary))
        fail("round %d: the panel does not join every space and full-screen apps", g_round);
    collect([p contentView], buttons, text);
    printf("ok: round %d: the panel is on screen (window %ld) and the frontmost app is unchanged\n", g_round,
           (long)[p windowNumber]);
    return p;
}

static void check_closed(int calls)
{
    if (g_calls != calls) fail("round %d: done ran %d times, not %d", g_round, g_calls, calls);
    if (the_panel()) fail("round %d: the panel is still visible", g_round);
    if ([NSApp activationPolicy] != NSApplicationActivationPolicyProhibited)
        fail("round %d: the activation policy is not back to Prohibited", g_round);
    if (front_pid() != g_front) fail("round %d: the frontmost app changed", g_round);
}

static const cu_ask_app TWO[] = {
    { "com.apple.TextEdit", "TextEdit", CU_TIER_FULL, 0 },
    { "com.apple.Terminal", "Terminal", CU_TIER_CLICK, CU_WARN_COMMANDS },
};
static const char *const FLAG[] = { "clipboardRead" };

static void after(double seconds, dispatch_function_t f)
{
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)), dispatch_get_main_queue(),
                     NULL, f);
}

static void on_sigterm(int sig) { (void)sig; }

static void stopped(void *unused)
{
    (void)unused;
    printf("ok: round 5: a quit request took the stop path (SIGTERM), not AppKit's exit\n");
    printf("PASS\n");
    exit(0);
}

/* A quit Apple event to this process. */
static void send_quit(void)
{
    ProcessSerialNumber self = { 0, kCurrentProcess };
    AEAddressDesc target;
    AppleEvent event;
    OSStatus st;
    if (AECreateDesc(typeProcessSerialNumber, &self, sizeof self, &target) != noErr)
        fail("round 5: cannot address this process");
    if (AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target, kAutoGenerateReturnID, kAnyTransactionID,
                           &event) != noErr)
        fail("round 5: cannot make a quit event");
    st = AESendMessage(&event, NULL, kAENoReply, kAEDefaultTimeout);
    if (st != noErr) fail("round 5: sending the quit event failed (%d)", (int)st);
    AEDisposeDesc(&event);
    AEDisposeDesc(&target);
}

static void quit_lost(void *unused)
{
    (void)unused;
    fail("round 5: the quit request neither took the stop path nor ended the process");
}

static void round5(void *unused)
{
    static dispatch_source_t source;
    (void)unused;
    signal(SIGTERM, on_sigterm);
    source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler_f(source, stopped);
    dispatch_resume(source);
    send_quit();
    after(2, quit_lost);
}

static void round4_check(void *unused)
{
    (void)unused;
    check_closed(0);
    printf("ok: round 4: cu_panel_close withdrew the panel without calling done\n");
    after(0.1, round5);
}

static void round4(void *unused)
{
    NSMutableArray *buttons = [NSMutableArray array];
    NSMutableString *text = [NSMutableString string];
    (void)unused;
    open_panel(TWO, 1, NULL, 0);
    check_open(buttons, text);
    cu_panel_close();
    cu_panel_close();   /* a second withdrawal does nothing */
    after(0.2, round4_check);
}

static void round3_check(void *unused)
{
    (void)unused;
    check_closed(1);
    if (!g_null) fail("round 3: the close box did not deny");
    printf("ok: round 3: the close box denied, once\n");
    after(0.1, round4);
}

static void round3(void *unused)
{
    NSMutableArray *buttons = [NSMutableArray array];
    NSMutableString *text = [NSMutableString string];
    NSPanel *p;
    (void)unused;
    open_panel(TWO, 1, NULL, 0);
    p = check_open(buttons, text);
    [p performClose:nil];
    after(0.2, round3_check);
}

static void round2_check(void *unused)
{
    (void)unused;
    check_closed(1);
    if (g_null || !g_allow[0] || g_allow[1] || !g_allow[2])
        fail("round 2: expected TextEdit and the flag allowed, Terminal not");
    printf("ok: round 2: \"Allow for this session\" sent the checkboxes, once\n");
    after(0.1, round3);
}

static void round2(void *unused)
{
    NSMutableArray *buttons = [NSMutableArray array];
    NSMutableString *text = [NSMutableString string];
    NSButton *allow;
    (void)unused;
    open_panel(TWO, 2, FLAG, 1);
    check_open(buttons, text);
    if ([button(buttons, @"TextEdit") state] != NSOnState || [button(buttons, @"Terminal") state] != NSOnState)
        fail("round 2: the apps' checkboxes do not start checked");
    [button(buttons, @"Terminal") performClick:nil];
    allow = button(buttons, @"Allow for this session");
    [allow performClick:nil];
    [allow performClick:nil];   /* a second press after the answer does nothing */
    after(0.2, round2_check);
}

static void round1_check(void *unused)
{
    (void)unused;
    check_closed(1);
    if (!g_null) fail("round 1: \"Deny\" did not deny");
    printf("ok: round 1: \"Deny\" denied, once\n");
    after(0.1, round2);
}

static void round1_deny(void *unused)
{
    NSMutableArray *buttons = [NSMutableArray array];
    NSMutableString *text = [NSMutableString string];
    (void)unused;
    check_open(buttons, text);
    expect_text(text, @"Panel Probe");
    expect_text(text, @"TextEdit");
    expect_text(text, @"full access");
    expect_text(text, @"Terminal");
    expect_text(text, @"click only");
    expect_text(text, @"can run commands on your computer");
    expect_text(text, @"to check the panel");
    expect_text(text, @"3 other apps will be hidden while Panel Probe works");
    printf("ok: round 1: the panel names the client, apps, tiers, warning, reason and hidden apps\n");
    [button(buttons, @"Deny") performClick:nil];
    after(0.2, round1_check);
}

static void round1(void *unused)
{
    (void)unused;
    open_panel(TWO, 2, FLAG, 1);
    after(0.5, round1_deny);
}

static void timeout(void *unused)
{
    (void)unused;
    fail("the probe did not finish within 10 s");
}

int main(void)
{
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (!session) {
        fprintf(stderr, "panel_probe: no window server session\n");
        return 77;
    }
    CFRelease(session);
    setvbuf(stdout, NULL, _IONBF, 0);
    cu_backend_init();
    g_front = front_pid();
    dispatch_async_f(dispatch_get_main_queue(), NULL, round1);
    after(10, timeout);
    cu_run_main_loop();
    fail("cu_run_main_loop returned");
    return 1;
}
