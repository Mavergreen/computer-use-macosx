/* The Mac backend (src/backend.h): Quartz events and display captures,
   AppKit's workspace and pasteboard, in Objective-C with manual reference
   counting (-fno-objc-arc). Every entry point runs inside its own
   autorelease pool. Text crosses the interface as UTF-8 with a length;
   inside, it becomes UTF-16 for NSString and Quartz. Timed pauses (wait,
   a held key, the drag's steps, typing's gaps) go through sys_sleep, which
   a stop signal (sys_stopping) cuts short, and the call then ends; so
   SIGTERM during a wait or a held key ends the session promptly. The other
   waits run the run loop (pump) for at most 0.1 s at a time, and
   open_application checks sys_stopping around each of them.

   Written for the compat guard's strict Objective-C analyzer, which must
   know every receiver's class: a value whose class the binary does not show
   (an argument, a collection element, the id that +alloc, -init... or
   +imageRepWithData: is declared to return) is first checked with
   isKindOfClass:, which the analyzer reads as a downcast when the value is a
   send's result or a function's argument; so a collection element is handed
   to a helper first. Strings are split and stripped in C, on UTF-8, and
   read out of NSString and CFString through CFStringGetCharacters.

   Why the strict guard passes (Drydock 0.12, src/objc/classify.c and
   macho-reader.c), and what keeps it passing:
   - -Os (CMakeLists.txt). The reader follows an isKindOfClass: answer only
     through optimized code's register tests, not -O0's stack spills.
   - The downcast's class operand is objc_getClass("Name") (CLASS below), a
     class literal the reader recognizes; [Name class] is a send's result and
     does not count.
   - OUT_OF_LINE helpers keep each checked object an incoming argument, and
     keep clang from hoisting a loop's selector loads into spilled registers
     ("selector not recovered"). Each loop body that sends calls one.
   - Switch shapes: AppleClang places a wide switch's jump table inside
     __text, which the reader decodes as a possible selector reference and
     then cannot measure. Tables are looked up with loops and if chains for
     that reason; the remaining switches are small enough to compile to
     branches.
   - A value from two sources (a merge) is never sent to: each path sends to
     its own value, or hands it to a helper as an argument.
   - No for-in loops: an array is walked with items_count and item_at,
     since the guard (shipyard v1.0.1122) could not follow the value a
     for-in loop sends countByEnumeratingWithState:objects:count: to.
   If a later compiler or edit breaks this, the documented alternatives are
   schema-2 build evidence (MAVERGREEN_OBJC_BUILD_EVIDENCE with
   MAVERGREEN_OBJC_SOURCE_ROOT), whose reviewed R2 type rows hold while the
   source files they cite keep their hashes, rather than for one revision;
   and MAVERGREEN_OBJC_DSYM, through which the analyzer resolves sends the
   build inlined (it matches C and Objective-C functions only out of line).
   An INGREDIENTS.md objc-api deviation is the last resort: Drydock matches
   its record against the artifact's own SHA-256 and the send's site address
   (src/objc/main.c, load_exception and apply_exceptions), so every rebuild
   that changes the binary needs new records. */

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Foundation/Foundation.h>

#include <errno.h>
#include <libproc.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <objc/runtime.h>

#include "../backend.h"
#include "../sys.h"
#include "host_mac.h"
#include "keys.h"

/* The class named NAME, looked up by objc_getClass("NAME"): the form of
   class operand the analyzer reads an isKindOfClass: downcast from. */
#define CLASS(name) ((Class)objc_getClass(#name))

/* Keeps a function out of line, so that its object argument stays an
   argument (inlined into a loop, it is an element the analyzer cannot
   follow). */
#define OUT_OF_LINE __attribute__((noinline))

#define STOPPED "a stop signal arrived"

static bool g_initialized;

/* Allocation failure ends the process, as it does in the core. */
static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}

static char *xstrdup(const char *s)
{
    char *d = xmalloc(strlen(s) + 1);
    strcpy(d, s);
    return d;
}

/* ---- Text ------------------------------------------------------------------ */

/* The code point at s[*i], moving *i past it. The core sends valid UTF-8;
   a byte that does not start a valid sequence reads as U+FFFD. */
static uint32_t next_char(const char *s, size_t n, size_t *i)
{
    const unsigned char *u = (const unsigned char *)s + *i;
    size_t left = n - *i, len, k;
    uint32_t c;
    if (u[0] < 0x80) {
        (*i)++;
        return u[0];
    }
    if (u[0] >= 0xC2 && u[0] <= 0xDF) { len = 2; c = u[0] & 0x1F; }
    else if (u[0] >= 0xE0 && u[0] <= 0xEF) { len = 3; c = u[0] & 0x0F; }
    else if (u[0] >= 0xF0 && u[0] <= 0xF4) { len = 4; c = u[0] & 0x07; }
    else { (*i)++; return 0xFFFD; }
    if (len > left) {
        (*i)++;
        return 0xFFFD;
    }
    for (k = 1; k < len; k++) {
        if ((u[k] & 0xC0) != 0x80) {
            (*i)++;
            return 0xFFFD;
        }
        c = (c << 6) | (u[k] & 0x3F);
    }
    if ((len == 3 && c < 0x800) || (len == 4 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c <= 0xDFFF)) {
        (*i)++;
        return 0xFFFD;
    }
    *i += len;
    return c;
}

/* UTF-8 as UTF-16 units: malloc'd, *count of them. */
static unichar *units_of(const char *s, size_t n, size_t *count)
{
    unichar *u = xmalloc(n * sizeof *u);   /* never more units than bytes */
    size_t i = 0, k = 0;
    uint32_t c;
    while (i < n) {
        c = next_char(s, n, &i);
        if (c >= 0x10000) {
            c -= 0x10000;
            u[k++] = (unichar)(0xD800 + (c >> 10));
            u[k++] = (unichar)(0xDC00 + (c & 0x3FF));
        } else {
            u[k++] = (unichar)c;
        }
    }
    *count = k;
    return u;
}

/* UTF-16 units as UTF-8, malloc'd and NUL-terminated, *len bytes (len may
   be NULL). A lone surrogate becomes U+FFFD. */
static char *utf8_of_units(const unichar *u, size_t n, size_t *len)
{
    char *s = xmalloc(n * 3 + 1);
    size_t i, k = 0;
    uint32_t c;
    for (i = 0; i < n; i++) {
        c = u[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00u);
            i++;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (c < 0x80) {
            s[k++] = (char)c;
        } else if (c < 0x800) {
            s[k++] = (char)(0xC0 | (c >> 6));
            s[k++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            s[k++] = (char)(0xE0 | (c >> 12));
            s[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            s[k++] = (char)(0x80 | (c & 0x3F));
        } else {
            s[k++] = (char)(0xF0 | (c >> 18));
            s[k++] = (char)(0x80 | ((c >> 12) & 0x3F));
            s[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            s[k++] = (char)(0x80 | (c & 0x3F));
        }
    }
    s[k] = 0;
    if (len) *len = k;
    return s;
}

/* A CFString's text as malloc'd UTF-8; "" for NULL or anything else. */
static char *text_of_cf(CFTypeRef v, size_t *len)
{
    CFIndex n;
    unichar *u;
    char *s;
    if (!v || CFGetTypeID(v) != CFStringGetTypeID()) {
        if (len) *len = 0;
        return xstrdup("");
    }
    n = CFStringGetLength((CFStringRef)v);
    u = xmalloc((size_t)n * sizeof *u);
    CFStringGetCharacters((CFStringRef)v, CFRangeMake(0, n), u);
    s = utf8_of_units(u, (size_t)n, len);
    free(u);
    return s;
}

/* An array's count and its i-th element, or 0 and nil for anything else.
   Loops go through these rather than for-in: the strict guard cannot
   always follow the value a for-in loop sends
   countByEnumeratingWithState:objects:count: to, and here the array stays
   an incoming argument. */
OUT_OF_LINE static NSUInteger items_count(id arr)
{
    return [arr isKindOfClass:CLASS(NSArray)] ? [arr count] : 0;
}

OUT_OF_LINE static id item_at(id arr, NSUInteger i)
{
    return [arr isKindOfClass:CLASS(NSArray)] ? [arr objectAtIndex:i] : nil;
}

/* An NSString's text as malloc'd UTF-8; "" for nil or anything else. */
OUT_OF_LINE static char *text_of(id s, size_t *len)
{
    if (![s isKindOfClass:CLASS(NSString)]) return text_of_cf(NULL, len);
    return text_of_cf((CFTypeRef)s, len);
}

/* UTF-8 as an autoreleased NSString. */
static NSString *ns_of(const char *s, size_t n)
{
    size_t count;
    unichar *u;
    NSString *ns;
    if (n == 0) return @"";
    u = units_of(s, n, &count);
    ns = [NSString stringWithCharacters:u length:count];
    free(u);
    return ns;
}

/* Lowercased, as NSString's lowercaseString does it: malloc'd UTF-8. (Not
   through ns_of, whose result merges two values.) */
OUT_OF_LINE static char *lowered(const char *s, size_t n, size_t *len)
{
    size_t count;
    unichar *u;
    NSString *ns;
    if (n == 0) return text_of_cf(NULL, len);
    u = units_of(s, n, &count);
    ns = [NSString stringWithCharacters:u length:count];
    free(u);
    return text_of([ns lowercaseString], len);
}

static bool same_text(const char *a, size_t an, const char *b, size_t bn)
{
    return an == bn && memcmp(a, b, an) == 0;
}

/* True, with err set, once a stop signal has arrived. */
static bool stopped(cu_error *err)
{
    if (!sys_stopping()) return false;
    cu_error_set(err, STOPPED);
    return true;
}

/* ---- The hosts ---------------------------------------------------------------
   The GUI apps this session runs in (backend.h's cu_hosts). Found at start-up,
   from CU_MAVERICKS_HOST or by the walk (src/host_walk.h), then walked again
   at each cu_hosts unless CU_MAVERICKS_HOST named them; the core asks once
   per tool call. Everything here runs on the main thread, as the rest of the
   backend does (src/mac/loop_gcd.m). */

static host_found g_hosts;      /* sticky: see host_merge */
static bool g_hosts_fixed;      /* CU_MAVERICKS_HOST named them */
static bool g_hosts_logged;     /* the start-up line is written */
static char *g_hosts_why;       /* the last incomplete walk's reason, logged */
/* An app instance cu_hide_apps hid; fresh: hidden by the call in hand. */
typedef struct {
    char *bundle_id;
    pid_t pid;
    bool fresh;
} hidden_app;
static hidden_app *g_hidden;    /* the instances cu_hide_apps hid */
static size_t g_nhidden;

/* The hosts' bundle ids joined with ", ", for the log; malloc'd. */
static char *hosts_text(void)
{
    size_t i, len = 1;
    char *t;
    for (i = 0; i < g_hosts.n; i++) len += strlen(g_hosts.bundles[i]) + 2;
    t = xmalloc(len);
    t[0] = 0;
    for (i = 0; i < g_hosts.n; i++) {
        if (i) strcat(t, ", ");
        strcat(t, g_hosts.bundles[i]);
    }
    return t;
}

static const char *hosts_reason(void)
{
    return g_hosts.reason && *g_hosts.reason ? g_hosts.reason : "the walk gave no reason";
}

/* One line: the hosts, prefixed by what found them, or why there are none. */
static void log_hosts(const char *found_by)
{
    char *t;
    if (!g_hosts.n) {
        sys_log("No host app was found (%s), so the app running this session is not hidden or guarded.",
                hosts_reason());
        return;
    }
    t = hosts_text();
    sys_log("%s: %s", found_by, t);
    free(t);
}

static void hosts_find(void)
{
    if (host_from_override(getenv("CU_MAVERICKS_HOST"), &g_hosts)) {
        g_hosts_fixed = true;
        return;
    }
    host_find(host_mac_os(), (int)getpid(), &g_hosts);
}

/* A walk merged into the hosts: one that completed replaces them, any other
   only adds (host_merge). The hosts are logged when they change, and an
   incomplete walk's reason when it is new. */
static void hosts_walk_again(void)
{
    host_found fresh;
    char *was, *now;
    memset(&fresh, 0, sizeof fresh);
    host_find(host_mac_os(), (int)getpid(), &fresh);
    if (fresh.complete) {
        free(g_hosts_why);
        g_hosts_why = NULL;
    } else if (fresh.reason && (!g_hosts_why || strcmp(g_hosts_why, fresh.reason) != 0)) {
        sys_log("finding the host apps: %s; %s", fresh.reason,
                g_hosts.n ? "the hosts found before are kept"
                          : "no host was found before, so there is none to keep");
        free(g_hosts_why);
        g_hosts_why = xstrdup(fresh.reason);
    }
    was = hosts_text();
    host_merge(&g_hosts, &fresh);
    host_found_free(&fresh);
    now = hosts_text();
    if (strcmp(was, now) != 0) log_hosts("the hosts are now");
    free(was);
    free(now);
}

bool cu_hosts(const char *const **bundles, size_t *n, const char **reason, cu_error *err)
{
    @autoreleasepool {
        (void)err;
        if (!g_hosts_logged) {
            /* cu_backend_init found them, before the log was open. */
            g_hosts_logged = true;
            log_hosts(g_hosts_fixed ? "the hosts, from CU_MAVERICKS_HOST" : "the hosts");
        } else if (!g_hosts_fixed) {
            hosts_walk_again();
        }
        *bundles = (const char *const *)g_hosts.bundles;
        *n = g_hosts.n;
        *reason = g_hosts.n ? NULL : hosts_reason();
        return true;
    }
}

/* ---- Start-up --------------------------------------------------------------- */

/* An exception's name and reason in the log, with where it was caught. */
OUT_OF_LINE static void log_exception(const char *where, id e)
{
    char *name, *reason;
    if (![e isKindOfClass:CLASS(NSException)]) {
        sys_log("%s: an exception that is not an NSException", where);
        return;
    }
    name = text_of([e name], NULL);
    reason = text_of([e reason], NULL);
    sys_log("%s: %s: %s", where, name, reason);
    fprintf(stderr, "computer-use-macosx: %s: %s: %s\n", where, name, reason);
    free(name);
    free(reason);
}

/* One that nothing caught, before the process aborts. */
static void log_uncaught(NSException *e) { log_exception("uncaught exception", e); }

/* A quit takes the stop path.

   Under AppKit's event loop the process handles Apple events, and AppKit's
   own handler for a quit request (kAEQuitApplication, as a logout sends)
   calls -terminate:, which, with no delegate, ends the process with exit()
   from inside AppKit: the core would neither unhide what it hid nor
   withdraw a pending approval. So this process's NSApplication is a
   CUApplication, whose -terminate: sends the process a SIGTERM instead,
   the stop path every other way out takes (loop_shared.c's handler, then
   loop_gcd.m's signal source and finish), whoever calls it: AppKit's quit
   handler, or code injected into the process that calls it directly. A
   signal to itself keeps the backend free of the loop's internals, and
   gives a quit exactly a SIGTERM's behaviour, during a tool too
   (sys_stopping). CUQuitHandler also takes AppKit's place as the quit
   request's handler, so that the request goes straight to the stop path:
   when -run's -finishLaunching announces that it will finish launching
   (AppKit's handlers are in place by then, and no event has been taken),
   and again when it has. CUApplication's -reportException: logs what
   AppKit catches in the event loop, and prints it as AppKit would, which
   it otherwise only prints and swallows.

   There is no application delegate, on purpose: code that other software
   injects into every app (such as "Goodbye", which quits an app when its
   last window closes) hooks the delegate's
   applicationShouldTerminateAfterLastWindowClosed:, and with a delegate
   would quit the engine each time the panel closed. The notifications
   come to an observer, which is not a delegate. Nothing here sends to
   super, which the compat guard cannot follow. */
@interface CUQuitHandler : NSObject
- (void)quit:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply;
- (void)launching:(NSNotification *)note;
@end

static id g_quit_handler;       /* kept for good: the manager does not retain it */

/* Puts the handler in place of AppKit's. */
static void take_quit_requests(void)
{
    if (!g_quit_handler) return;
    [[NSAppleEventManager sharedAppleEventManager] setEventHandler:g_quit_handler
                                                       andSelector:@selector(quit:reply:)
                                                     forEventClass:kCoreEventClass
                                                        andEventID:kAEQuitApplication];
}

@implementation CUQuitHandler
- (void)quit:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply
{
    (void)event;
    (void)reply;
    kill(getpid(), SIGTERM);
}
- (void)launching:(NSNotification *)note
{
    (void)note;
    take_quit_requests();
}
@end

@interface CUApplication : NSApplication
@end

@implementation CUApplication
- (void)terminate:(id)sender
{
    (void)sender;
    sys_log("-terminate: was called; taking the stop path");
    kill(getpid(), SIGTERM);
}
- (void)reportException:(NSException *)exception
{
    log_exception("AppKit caught an exception", exception);
}
@end

/* Makes the quit handler, and has it called as the event loop starts. */
static void watch_for_launch(void)
{
    id h = [CUQuitHandler alloc];
    if (![h isKindOfClass:CLASS(CUQuitHandler)]) return;
    h = [(CUQuitHandler *)h init];
    if (![h isKindOfClass:CLASS(CUQuitHandler)]) return;
    g_quit_handler = h;
    [[NSNotificationCenter defaultCenter] addObserver:g_quit_handler
                                             selector:@selector(launching:)
                                                 name:NSApplicationWillFinishLaunchingNotification
                                               object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:g_quit_handler
                                             selector:@selector(launching:)
                                                 name:NSApplicationDidFinishLaunchingNotification
                                               object:nil];
}

/* A process that may post events and read the pasteboard, without a Dock
   icon or a menu bar, and the hosts as they are at start-up. Nothing may
   ask for the shared application before this: the first to ask makes it,
   and it must be a CUApplication. */
void cu_backend_init(void)
{
    @autoreleasepool {
        if (g_initialized) return;
        g_initialized = true;
        NSSetUncaughtExceptionHandler(log_uncaught);
        (void)[CUApplication sharedApplication];
        /* A tool that is not bundled already has the Prohibited policy on
           10.9, and setActivationPolicy: answers NO when nothing changes
           (observed on 10.9.5): ask only when it is not, and complain only
           if it still is not. */
        if ([[NSApplication sharedApplication] activationPolicy] != NSApplicationActivationPolicyProhibited
            && ![[NSApplication sharedApplication] setActivationPolicy:NSApplicationActivationPolicyProhibited]
            && [[NSApplication sharedApplication] activationPolicy] != NSApplicationActivationPolicyProhibited)
            /* The log is not open yet (main.c opens it after this), so
               stderr, which the client keeps, says it. */
            fprintf(stderr, "computer-use-macosx: AppKit refused the Prohibited activation policy at start-up\n");
        watch_for_launch();
        hosts_find();
    }
}

/* AppKit's event loop, which also drains the main queue. Nothing calls
   -stop:, so it does not return. */
void cu_run_main_loop(void)
{
    [[NSApplication sharedApplication] run];
}

/* Runs the run loop for a while, so that AppKit's cached views of the
   workspace catch up. */
OUT_OF_LINE static void pump(double seconds)
{
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

/* ---- Displays --------------------------------------------------------------- */

#define MAX_DISPLAYS 16

static uint32_t displays(cu_display out[MAX_DISPLAYS])
{
    CGDirectDisplayID ids[MAX_DISPLAYS];
    uint32_t count = 0, i;
    CGDirectDisplayID main_id;
    CGGetActiveDisplayList(MAX_DISPLAYS, ids, &count);
    main_id = CGMainDisplayID();
    for (i = 0; i < count; i++) {
        CGRect b = CGDisplayBounds(ids[i]);
        out[i].id = ids[i];
        out[i].is_main = ids[i] == main_id;
        out[i].origin_x = (int64_t)b.origin.x;
        out[i].origin_y = (int64_t)b.origin.y;
        out[i].width = (int64_t)b.size.width;
        out[i].height = (int64_t)b.size.height;
        out[i].pixels_wide = (int64_t)CGDisplayPixelsWide(ids[i]);
        out[i].pixels_high = (int64_t)CGDisplayPixelsHigh(ids[i]);
    }
    return count;
}

bool cu_list_displays(cu_display **out, size_t *count, cu_error *err)
{
    @autoreleasepool {
        cu_display d[MAX_DISPLAYS];
        uint32_t n = displays(d);
        (void)err;
        *out = xmalloc(n * sizeof **out);
        memcpy(*out, d, n * sizeof **out);
        *count = n;
        return true;
    }
}

/* ---- Captures --------------------------------------------------------------- */

/* The representation as JPEG at the quality given, base64-encoded:
   malloc'd, or NULL when AppKit cannot encode it. */
OUT_OF_LINE static char *jpeg_base64(id rep, double quality)
{
    NSDictionary *props = [NSDictionary dictionaryWithObject:[NSNumber numberWithDouble:quality]
                                                      forKey:NSImageCompressionFactor];
    if (![rep isKindOfClass:CLASS(NSBitmapImageRep)]) return NULL;
    NSData *data = [(NSBitmapImageRep *)rep representationUsingType:NSJPEGFileType properties:props];
    if (![data isKindOfClass:CLASS(NSData)]) return NULL;
    NSString *b64 = [data base64EncodedStringWithOptions:0];
    if (![b64 isKindOfClass:CLASS(NSString)]) return NULL;
    return text_of_cf((CFTypeRef)b64, NULL);
}

/* A bitmap of the image, autoreleased; nil if AppKit gives back something
   else. */
static id rep_of_image(CGImageRef img)
{
    id rep = [NSBitmapImageRep alloc];
    if (![rep isKindOfClass:CLASS(NSBitmapImageRep)]) return nil;
    rep = [(NSBitmapImageRep *)rep initWithCGImage:img];
    return [rep autorelease];
}

/* rep's src rectangle drawn into dst of a new image of the given size, as a
   bitmap. */
OUT_OF_LINE static id redrawn(id rep, NSSize size, NSRect dst, NSRect src)
{
    id image = [NSImage alloc];
    NSData *tiff;
    if (![image isKindOfClass:CLASS(NSImage)]) return nil;
    image = [(NSImage *)image initWithSize:size];
    if (![image isKindOfClass:CLASS(NSImage)]) return nil;
    [image autorelease];
    [image lockFocus];
    if ([rep isKindOfClass:CLASS(NSBitmapImageRep)])
        [(NSBitmapImageRep *)rep drawInRect:dst fromRect:src operation:NSCompositeCopy fraction:1.0 respectFlipped:YES hints:nil];
    [image unlockFocus];
    tiff = [image TIFFRepresentation];
    return [NSBitmapImageRep imageRepWithData:tiff];
}

static CGImageRef display_image(CGDirectDisplayID did, const cu_mask *mask, size_t *masked);

static bool screen_locked(void);
static void screenshot_buttons(const cu_mask *mask, cu_shot *shot);

#if CU_AX_DIAGNOSTIC
static void report_capture(const cu_shot *shot, bool trusted, bool locked, bool buttons, bool eligible)
{
    fprintf(stderr, "AX_CAPTURE {\"trusted\":%s,\"locked\":%s,\"buttons\":%s,"
            "\"eligible\":%s,\"masked\":%s,\"width\":%lld,\"height\":%lld,"
            "\"display_id\":%u,\"origin_x\":%lld,\"origin_y\":%lld,"
            "\"display_width\":%lld,\"display_height\":%lld}\n",
            trusted ? "true" : "false", locked ? "true" : "false", buttons ? "true" : "false",
            eligible ? "true" : "false", shot->masked ? "true" : "false",
            (long long)shot->width, (long long)shot->height, (unsigned)shot->display_id,
            (long long)shot->origin_x, (long long)shot->origin_y,
            (long long)shot->display_width, (long long)shot->display_height);
}
#endif

OUT_OF_LINE static bool bitmap_matches(id rep, const cu_shot *shot)
{
    if (![rep isKindOfClass:CLASS(NSBitmapImageRep)]) return false;
    return [(NSBitmapImageRep *)rep pixelsWide] == shot->width &&
           [(NSBitmapImageRep *)rep pixelsHigh] == shot->height;
}

bool cu_screenshot(const uint32_t *display_id, double jpeg_quality, int max_dim, const cu_mask *mask,
                   cu_shot *out, cu_error *err)
{
    @autoreleasepool {
        CGDirectDisplayID did = display_id ? *display_id : CGMainDisplayID();
        size_t masked = 0;
        CGImageRef img = display_image(did, mask, &masked);
        int64_t w, h, out_w, out_h;
        CGRect bounds;
        char *b64;
        if (!img) {
            cu_error_set(err, "could not capture display %u", (unsigned)did);
            return false;
        }
        id rep = rep_of_image(img);
        CGImageRelease(img);
        w = (int64_t)CGDisplayPixelsWide(did);
        h = (int64_t)CGDisplayPixelsHigh(did);
        out_w = w;
        out_h = h;
        if (max_dim && (w > h ? w : h) > max_dim) {
            double scale = max_dim / (double)(w > h ? w : h);
            out_w = (int64_t)(w * scale);
            out_h = (int64_t)(h * scale);
            rep = redrawn(rep, NSMakeSize(out_w, out_h), NSMakeRect(0, 0, out_w, out_h), NSMakeRect(0, 0, w, h));
        }
        b64 = jpeg_base64(rep, jpeg_quality);
        if (!b64) {
            cu_error_set(err, "could not encode display %u as JPEG", (unsigned)did);
            return false;
        }
        bounds = CGDisplayBounds(did);
        out->base64 = b64;
        out->width = out_w;
        out->height = out_h;
        out->display_id = did;
        out->origin_x = (int64_t)bounds.origin.x;
        out->origin_y = (int64_t)bounds.origin.y;
        out->display_width = w;
        out->display_height = h;
        out->masked = masked;
        out->nbuttons = 0;
        /* Only describe frames that agree with to_screen's mapping. */
        bool buttons = mask && mask->buttons;
        bool candidate = buttons && mask->nkeep && !masked && bitmap_matches(rep, out) &&
                         !CGRectIsEmpty(bounds) && bounds.size.width == out->display_width &&
                         bounds.size.height == out->display_height && bounds.origin.x == out->origin_x &&
                         bounds.origin.y == out->origin_y;
#if CU_AX_DIAGNOSTIC
        /* Also sample the controls when the normal path would short-circuit. */
        bool locked = screen_locked();
        bool eligible = candidate && !locked;
        bool trusted = AXIsProcessTrusted();
#else
        bool eligible = candidate && !screen_locked();
        bool trusted = eligible && AXIsProcessTrusted();
#endif
        if (eligible && trusted) screenshot_buttons(mask, out);
#if CU_AX_DIAGNOSTIC
        report_capture(out, trusted, locked, buttons, eligible);
#endif
        return true;
    }
}

/* v truncated toward zero and clamped to [lo, hi]. */
static bool clamp_whole(double v, int64_t lo, int64_t hi, int64_t *out, cu_error *err)
{
    int64_t t;
    if (isnan(v) || isinf(v)) {
        cu_error_set(err, "the zoom region must be finite numbers");
        return false;
    }
    v = trunc(v);
    if (v >= 9223372036854775807.0) t = INT64_MAX;
    else if (v <= -9223372036854775808.0) t = INT64_MIN;
    else t = (int64_t)v;
    t = t < hi ? t : hi;
    *out = t > lo ? t : lo;
    return true;
}

bool cu_zoom_region(uint32_t display_id, double x, double y, double width, double height, const cu_mask *mask,
                    cu_image *out, cu_error *err)
{
    @autoreleasepool {
        size_t masked = 0;
        CGImageRef img = display_image(display_id, mask, &masked);
        int64_t full_w, full_h, rx, ry, rw, rh;
        char *b64;
        if (!img) {
            cu_error_set(err, "could not capture display %u", (unsigned)display_id);
            return false;
        }
        id rep = rep_of_image(img), zoomed;
        CGImageRelease(img);
        full_w = (int64_t)CGDisplayPixelsWide(display_id);
        full_h = (int64_t)CGDisplayPixelsHigh(display_id);
        if (!clamp_whole(x, 0, full_w - 1, &rx, err) || !clamp_whole(y, 0, full_h - 1, &ry, err) ||
            !clamp_whole(width, 1, full_w - rx, &rw, err) || !clamp_whole(height, 1, full_h - ry, &rh, err))
            return false;
        zoomed = redrawn(rep, NSMakeSize(rw, rh), NSMakeRect(0, 0, rw, rh), NSMakeRect(rx, full_h - ry - rh, rw, rh));
        b64 = jpeg_base64(zoomed, 0.85);
        if (!b64) {
            cu_error_set(err, "could not encode the zoomed region of display %u as JPEG", (unsigned)display_id);
            return false;
        }
        out->base64 = b64;
        out->width = rw;
        out->height = rh;
        return true;
    }
}

/* The base64 text decoded, autoreleased; nil when it is not base64. */
static id decoded(const char *base64)
{
    NSString *s = [NSString stringWithUTF8String:base64];
    id data;
    if (!s) return nil;
    data = [NSData alloc];
    if (![data isKindOfClass:CLASS(NSData)]) return nil;
    data = [(NSData *)data initWithBase64EncodedString:s options:0];
    return [data autorelease];
}

/* Writes all of data to fd: false, with errno set, when it cannot. */
OUT_OF_LINE static bool write_data(int fd, id data)
{
    const char *p;
    size_t left;
    ssize_t w;
    if (![data isKindOfClass:CLASS(NSData)]) {
        errno = EINVAL;
        return false;
    }
    p = [(NSData *)data bytes];
    left = [(NSData *)data length];
    while (left) {
        w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        left -= (size_t)w;
    }
    return true;
}

bool cu_write_jpeg_to_disk(const char *base64, char **path, cu_error *err)
{
    @autoreleasepool {
        char name[] = "/tmp/cu-mavericks-XXXXXX.jpg";
        id data = decoded(base64);
        int fd, saved;
        if (!data) {
            cu_error_set(err, "the image to save is not valid base64");
            return false;
        }
        fd = mkstemps(name, 4);
        if (fd < 0) {
            cu_error_set(err, "could not create %s: %s", name, strerror(errno));
            return false;
        }
        if (!write_data(fd, data)) {
            saved = errno;
            close(fd);
            unlink(name);
            cu_error_set(err, "could not write %s: %s", name, strerror(saved));
            return false;
        }
        close(fd);
        *path = xstrdup(name);
        return true;
    }
}

/* ---- Events ----------------------------------------------------------------- */

/* The one source of every event the backend makes: a private one, so that
   no event takes on the system's state, such as a modifier the user holds
   down or the mouse's non-coalescing bit (0x100). On 10.9 a private
   source's mouse and scroll events differ from a NULL source's only in
   that: location, click state, button, pressure and the scroll deltas are
   the same. Created once, on first use, and kept for the process's life. */
static CGEventSourceRef event_source(void)
{
    static CGEventSourceRef source;
    if (!source) source = CGEventSourceCreate(kCGEventSourceStatePrivate);
    return source;
}

#ifdef CU_BACKEND_RECORD_EVENTS
/* tests/backend/logic_test.c builds the backend with this defined, and
   records each event where it would be posted. */
void backend_record_event(CGEventRef ev);
static void post_event(CGEventRef ev) { backend_record_event(ev); }
#else
static void post_event(CGEventRef ev) { CGEventPost(kCGHIDEventTap, ev); }
#endif

/* The modifier bits of an event's flags that a keyboard owns: the
   device-independent ones (0x00ff0000) and the device-dependent ones, a
   bit for each physical modifier key (0x20ff). IOHIDFamily's
   KEYBOARD_FLAGSMASK, less the stateless Caps Lock bit. */
#define MODIFIER_BITS ((CGEventFlags)0x00ff20ff)

/* An event's flags, with its modifier bits replaced by held: what the
   event carries with those modifiers down. The other bits stay as
   CoreGraphics made them, among them 0x20000000, which it puts on every
   keyboard event. */
static void set_held(CGEventRef ev, CGEventFlags held)
{
    CGEventSetFlags(ev, (CGEventGetFlags(ev) & ~MODIFIER_BITS) | held);
}

typedef struct { CGKeyCode code; CGEventFlags flag, device; } modifier_key;

/* The modifier keys, each with its flag and its own device bit
   (IOLLEvent.h). A chord presses the first five, the left-hand keys, in
   this order: Command, Option, Control, Shift, Fn. Fn has no device bit. */
#define CHORD_MODIFIERS 5
static const modifier_key MODIFIER_KEYS[] = {
    { 55, kCGEventFlagMaskCommand, NX_DEVICELCMDKEYMASK },
    { 58, kCGEventFlagMaskAlternate, NX_DEVICELALTKEYMASK },
    { 59, kCGEventFlagMaskControl, NX_DEVICELCTLKEYMASK },
    { 56, kCGEventFlagMaskShift, NX_DEVICELSHIFTKEYMASK },
    { 63, kCGEventFlagMaskSecondaryFn, 0 },
    { 54, kCGEventFlagMaskCommand, NX_DEVICERCMDKEYMASK },
    { 61, kCGEventFlagMaskAlternate, NX_DEVICERALTKEYMASK },
    { 62, kCGEventFlagMaskControl, NX_DEVICERCTLKEYMASK },
    { 60, kCGEventFlagMaskShift, NX_DEVICERSHIFTKEYMASK },
};

/* The modifier key with keycode code, or NULL for any other key. */
static const modifier_key *modifier_key_of(CGKeyCode code)
{
    size_t i;
    for (i = 0; i < sizeof MODIFIER_KEYS / sizeof MODIFIER_KEYS[0]; i++)
        if (MODIFIER_KEYS[i].code == code) return &MODIFIER_KEYS[i];
    return NULL;
}

/* The flags a chord's modifiers mods hold: each one's flag and its
   left-hand key's device bit. */
static CGEventFlags held_flags(uint64_t mods)
{
    CGEventFlags held = 0;
    size_t i;
    for (i = 0; i < CHORD_MODIFIERS; i++)
        if (mods & MODIFIER_KEYS[i].flag) held |= MODIFIER_KEYS[i].flag | MODIFIER_KEYS[i].device;
    return held;
}

/* One keyboard event, carrying the modifiers held and, when units is
   given, the characters. On a modifier's keycode, CoreGraphics makes it a
   flags-changed event, as a keyboard sends a modifier going down or up. */
static void post_key(CGKeyCode code, bool down, CGEventFlags held, const UniChar *units, UniCharCount n)
{
    CGEventRef ev = CGEventCreateKeyboardEvent(event_source(), code, down);
    if (!ev) return;
    set_held(ev, held);
    if (units) CGEventKeyboardSetUnicodeString(ev, n, units);
    post_event(ev);
    CFRelease(ev);
}

/* Presses a chord's modifiers mods, one key at a time, the flags growing
   with each, as a keyboard does (CGEvent.h: "All keystrokes needed to
   generate a character must be entered"). */
static void modifiers_down(uint64_t mods)
{
    CGEventFlags held = 0;
    size_t i;
    for (i = 0; i < CHORD_MODIFIERS; i++) {
        if (!(mods & MODIFIER_KEYS[i].flag)) continue;
        held |= MODIFIER_KEYS[i].flag | MODIFIER_KEYS[i].device;
        post_key(MODIFIER_KEYS[i].code, true, held, NULL, 0);
    }
}

/* Releases what modifiers_down(mods) pressed, in reverse, the flags
   shrinking with each, so that none stays down. */
static void modifiers_up(uint64_t mods)
{
    CGEventFlags held = held_flags(mods);
    size_t i = CHORD_MODIFIERS;
    while (i-- > 0) {
        if (!(mods & MODIFIER_KEYS[i].flag)) continue;
        held &= ~(MODIFIER_KEYS[i].flag | MODIFIER_KEYS[i].device);
        post_key(MODIFIER_KEYS[i].code, false, held, NULL, 0);
    }
}

/* ---- Mouse ------------------------------------------------------------------ */

/* Where the cursor is, in whole points. */
static void cursor_point(double *x, double *y)
{
    CGEventRef ev = CGEventCreate(event_source());
    CGPoint p = CGEventGetLocation(ev);
    if (ev) CFRelease(ev);
    *x = (double)(int64_t)p.x;
    *y = (double)(int64_t)p.y;
}

bool cu_cursor_position(cu_point *out, cu_error *err)
{
    @autoreleasepool {
        (void)err;
        cursor_point(&out->x, &out->y);
        return true;
    }
}

/* One mouse event, carrying the modifiers held. */
static void post_mouse(CGEventType kind, double x, double y, CGMouseButton button, int64_t click_count,
                       CGEventFlags held)
{
    CGEventRef ev = CGEventCreateMouseEvent(event_source(), kind, CGPointMake(x, y), button);
    if (!ev) return;
    /* WebKit and many AppKit controls treat clickState=0 as "not really a
       click"; mouse-down/up always carry >= 1, moves don't carry the field. */
    if (kind != kCGEventMouseMoved)
        CGEventSetIntegerValueField(ev, kCGMouseEventClickState, click_count > 1 ? click_count : 1);
    set_held(ev, held);
    post_event(ev);
    CFRelease(ev);
}

bool cu_mouse_move(double x, double y, cu_error *err)
{
    @autoreleasepool {
        (void)err;
        post_mouse(kCGEventMouseMoved, x, y, kCGMouseButtonLeft, 1, 0);
        return true;
    }
}

/* clicks down-up pairs, each carrying its click count, so that the second
   and third make a double and a triple click. Modifiers go down before
   the first and up after the last. */
bool cu_click(cu_button button, int clicks, double x, double y, uint64_t mods, cu_error *err)
{
    @autoreleasepool {
        CGEventType down = kCGEventLeftMouseDown, up = kCGEventLeftMouseUp;
        CGMouseButton btn = kCGMouseButtonLeft;
        CGEventFlags held = held_flags(mods);
        int i;
        (void)err;
        if (button == CU_BUTTON_RIGHT) {
            down = kCGEventRightMouseDown;
            up = kCGEventRightMouseUp;
            btn = kCGMouseButtonRight;
        } else if (button == CU_BUTTON_MIDDLE) {
            down = kCGEventOtherMouseDown;
            up = kCGEventOtherMouseUp;
            btn = kCGMouseButtonCenter;
        }
        modifiers_down(mods);
        for (i = 1; i < clicks + 1; i++) {
            post_mouse(down, x, y, btn, i, held);
            post_mouse(up, x, y, btn, i, held);
        }
        modifiers_up(mods);
        return true;
    }
}

bool cu_left_mouse_down(cu_error *err)
{
    @autoreleasepool {
        double x, y;
        (void)err;
        cursor_point(&x, &y);
        post_mouse(kCGEventLeftMouseDown, x, y, kCGMouseButtonLeft, 1, 0);
        return true;
    }
}

bool cu_left_mouse_up(cu_error *err)
{
    @autoreleasepool {
        double x, y;
        (void)err;
        cursor_point(&x, &y);
        post_mouse(kCGEventLeftMouseUp, x, y, kCGMouseButtonLeft, 1, 0);
        return true;
    }
}

/* Down at the start, 20 drag steps 10 ms apart, then up at the end. A stop
   signal releases the button where the drag has got to. */
bool cu_left_click_drag(double end_x, double end_y, const cu_point *start, cu_error *err)
{
    @autoreleasepool {
        const int steps = 20;
        const double dwell = 0.01;
        double sx, sy, px, py;
        int i;
        if (start) {
            sx = start->x;
            sy = start->y;
        } else {
            cursor_point(&sx, &sy);
        }
        post_mouse(kCGEventLeftMouseDown, sx, sy, kCGMouseButtonLeft, 1, 0);
        for (i = 1; i < steps + 1; i++) {
            double t = i / (double)steps;
            px = sx + (end_x - sx) * t;
            py = sy + (end_y - sy) * t;
            post_mouse(kCGEventLeftMouseDragged, px, py, kCGMouseButtonLeft, 1, 0);
            sys_sleep(dwell);
            if (stopped(err)) {
                post_mouse(kCGEventLeftMouseUp, px, py, kCGMouseButtonLeft, 1, 0);
                return false;
            }
        }
        post_mouse(kCGEventLeftMouseUp, end_x, end_y, kCGMouseButtonLeft, 1, 0);
        return true;
    }
}

bool keys_scroll_deltas(cu_scroll_dir dir, int64_t amount, int32_t *dy, int32_t *dx, cu_error *err)
{
    bool negate = dir == CU_SCROLL_DOWN || dir == CU_SCROLL_RIGHT;
    int64_t v;
    if (dir != CU_SCROLL_UP && dir != CU_SCROLL_DOWN && dir != CU_SCROLL_LEFT && dir != CU_SCROLL_RIGHT) {
        cu_error_set(err, "unknown scroll direction %d", (int)dir);
        return false;
    }
    if (negate ? amount < -(int64_t)INT32_MAX || amount > (int64_t)INT32_MAX + 1
               : amount < INT32_MIN || amount > INT32_MAX) {
        cu_error_set(err, "scroll amount %lld is more lines than a scroll wheel event holds", (long long)amount);
        return false;
    }
    v = negate ? -amount : amount;
    *dy = dir == CU_SCROLL_UP || dir == CU_SCROLL_DOWN ? (int32_t)v : 0;
    *dx = dir == CU_SCROLL_LEFT || dir == CU_SCROLL_RIGHT ? (int32_t)v : 0;
    return true;
}

/* The pointer moves first, then one wheel event scrolls amount lines. */
bool cu_scroll(double x, double y, cu_scroll_dir dir, int64_t amount, cu_error *err)
{
    @autoreleasepool {
        int32_t dy, dx;
        CGEventRef ev;
        if (!cu_mouse_move(x, y, err)) return false;
        if (!keys_scroll_deltas(dir, amount, &dy, &dx, err)) return false;
        ev = CGEventCreateScrollWheelEvent(event_source(), kCGScrollEventUnitLine, 2, dy, dx);
        if (!ev) return true;
        post_event(ev);
        CFRelease(ev);
        return true;
    }
}

/* ---- Keyboard --------------------------------------------------------------- */

typedef struct { const char *name; int code; } keycode_entry;

/* Key names and their virtual keycodes on a US layout (Carbon's
   HIToolbox/Events.h). */
static const keycode_entry KEYCODES[] = {
    { "a", 0 }, { "s", 1 }, { "d", 2 }, { "f", 3 }, { "h", 4 }, { "g", 5 }, { "z", 6 }, { "x", 7 }, { "c", 8 }, { "v", 9 },
    { "b", 11 }, { "q", 12 }, { "w", 13 }, { "e", 14 }, { "r", 15 }, { "y", 16 }, { "t", 17 },
    { "1", 18 }, { "2", 19 }, { "3", 20 }, { "4", 21 }, { "6", 22 }, { "5", 23 }, { "=", 24 }, { "9", 25 }, { "7", 26 },
    { "-", 27 }, { "8", 28 }, { "0", 29 }, { "]", 30 }, { "o", 31 }, { "u", 32 }, { "[", 33 }, { "i", 34 }, { "p", 35 },
    { "l", 37 }, { "j", 38 }, { "'", 39 }, { "k", 40 }, { ";", 41 }, { "\\", 42 }, { ",", 43 }, { "/", 44 }, { "n", 45 },
    { "m", 46 }, { ".", 47 }, { "`", 50 },
    { "space", 49 }, { "return", 36 }, { "enter", 36 }, { "tab", 48 }, { "escape", 53 }, { "esc", 53 },
    { "delete", 51 }, { "backspace", 51 }, { "forwarddelete", 117 },
    { "up", 126 }, { "down", 125 }, { "left", 123 }, { "right", 124 },
    { "home", 115 }, { "end", 119 }, { "pageup", 116 }, { "pagedown", 121 },
    { "f1", 122 }, { "f2", 120 }, { "f3", 99 }, { "f4", 118 }, { "f5", 96 }, { "f6", 97 }, { "f7", 98 }, { "f8", 100 },
    { "f9", 101 }, { "f10", 109 }, { "f11", 103 }, { "f12", 111 },
    { "shift", 56 }, { "control", 59 }, { "ctrl", 59 }, { "option", 58 }, { "alt", 58 },
    { "command", 55 }, { "cmd", 55 }, { "meta", 55 }, { "fn", 63 },
};

/* backend.h's CU_MOD_* are Quartz's flags, which the core matches against
   (the system key combos). */
typedef char cu_mod_bits_are_quartz_flags[(CU_MOD_SHIFT == kCGEventFlagMaskShift &&
                                           CU_MOD_CONTROL == kCGEventFlagMaskControl &&
                                           CU_MOD_ALT == kCGEventFlagMaskAlternate &&
                                           CU_MOD_COMMAND == kCGEventFlagMaskCommand &&
                                           CU_MOD_FN == kCGEventFlagMaskSecondaryFn) ? 1 : -1];

typedef struct { const char *name; CGEventFlags flag; } modifier_entry;

static const modifier_entry MODIFIER_FLAGS[] = {
    { "shift", kCGEventFlagMaskShift },
    { "control", kCGEventFlagMaskControl },
    { "ctrl", kCGEventFlagMaskControl },
    { "option", kCGEventFlagMaskAlternate },
    { "alt", kCGEventFlagMaskAlternate },
    { "command", kCGEventFlagMaskCommand },
    { "cmd", kCGEventFlagMaskCommand },
    { "meta", kCGEventFlagMaskCommand },
    { "fn", kCGEventFlagMaskSecondaryFn },
};

typedef struct { char ch; int code; } char_entry;

/* The characters typed without shift, and their keys. */
static const char_entry CHAR_KEYS[] = {
    { 'a', 0 }, { 's', 1 }, { 'd', 2 }, { 'f', 3 }, { 'h', 4 }, { 'g', 5 }, { 'z', 6 }, { 'x', 7 }, { 'c', 8 }, { 'v', 9 },
    { 'b', 11 }, { 'q', 12 }, { 'w', 13 }, { 'e', 14 }, { 'r', 15 }, { 'y', 16 }, { 't', 17 },
    { '1', 18 }, { '2', 19 }, { '3', 20 }, { '4', 21 }, { '6', 22 }, { '5', 23 }, { '=', 24 }, { '9', 25 }, { '7', 26 },
    { '-', 27 }, { '8', 28 }, { '0', 29 }, { ']', 30 }, { 'o', 31 }, { 'u', 32 }, { '[', 33 }, { 'i', 34 }, { 'p', 35 },
    { 'l', 37 }, { 'j', 38 }, { '\'', 39 }, { 'k', 40 }, { ';', 41 }, { '\\', 42 }, { ',', 43 }, { '/', 44 }, { 'n', 45 },
    { 'm', 46 }, { '.', 47 }, { '`', 50 },
    { ' ', 49 }, { '\t', 48 }, { '\n', 36 }, { '\r', 36 },
};

typedef struct { char ch, base; } shift_entry;

/* The characters typed with shift, and the unshifted character on the same
   key. */
static const shift_entry SHIFTED_KEYS[] = {
    { 'A', 'a' }, { 'B', 'b' }, { 'C', 'c' }, { 'D', 'd' }, { 'E', 'e' }, { 'F', 'f' }, { 'G', 'g' }, { 'H', 'h' },
    { 'I', 'i' }, { 'J', 'j' }, { 'K', 'k' }, { 'L', 'l' }, { 'M', 'm' }, { 'N', 'n' }, { 'O', 'o' }, { 'P', 'p' },
    { 'Q', 'q' }, { 'R', 'r' }, { 'S', 's' }, { 'T', 't' }, { 'U', 'u' }, { 'V', 'v' }, { 'W', 'w' }, { 'X', 'x' },
    { 'Y', 'y' }, { 'Z', 'z' },
    { '!', '1' }, { '@', '2' }, { '#', '3' }, { '$', '4' }, { '%', '5' }, { '^', '6' }, { '&', '7' }, { '*', '8' },
    { '(', '9' }, { ')', '0' },
    { '_', '-' }, { '+', '=' }, { '{', '[' }, { '}', ']' }, { '|', '\\' }, { ':', ';' }, { '"', '\'' },
    { '<', ',' }, { '>', '.' }, { '?', '/' }, { '~', '`' },
};

static int g_char_code[128];
static CGEventFlags g_char_mods[128];
static bool g_char_loaded;

static void load_char_keys(void)
{
    size_t i;
    if (g_char_loaded) return;
    g_char_loaded = true;
    for (i = 0; i < 128; i++) g_char_code[i] = -1;
    for (i = 0; i < sizeof CHAR_KEYS / sizeof CHAR_KEYS[0]; i++) {
        g_char_code[(unsigned char)CHAR_KEYS[i].ch] = CHAR_KEYS[i].code;
        g_char_mods[(unsigned char)CHAR_KEYS[i].ch] = 0;
    }
    for (i = 0; i < sizeof SHIFTED_KEYS / sizeof SHIFTED_KEYS[0]; i++) {
        g_char_code[(unsigned char)SHIFTED_KEYS[i].ch] = g_char_code[(unsigned char)SHIFTED_KEYS[i].base];
        g_char_mods[(unsigned char)SHIFTED_KEYS[i].ch] = kCGEventFlagMaskShift;
    }
}

bool keys_char_to_key(uint32_t ch, int *code, uint64_t *mods)
{
    load_char_keys();
    if (ch >= 128 || g_char_code[ch] < 0) return false;
    *code = g_char_code[ch];
    *mods = g_char_mods[ch];
    return true;
}

static int keycode_of(const char *name, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof KEYCODES / sizeof KEYCODES[0]; i++)
        if (same_text(name, n, KEYCODES[i].name, strlen(KEYCODES[i].name))) return KEYCODES[i].code;
    return -1;
}

static bool modifier_of(const char *name, size_t n, uint64_t *flag)
{
    size_t i;
    for (i = 0; i < sizeof MODIFIER_FLAGS / sizeof MODIFIER_FLAGS[0]; i++) {
        if (same_text(name, n, MODIFIER_FLAGS[i].name, strlen(MODIFIER_FLAGS[i].name))) {
            *flag = MODIFIER_FLAGS[i].flag;
            return true;
        }
    }
    return false;
}

/* White space around a key name: Unicode 5.2's White_Space characters, and
   U+001C to U+001F. */
static bool is_space(uint32_t c)
{
    return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           c == 0x180E || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F ||
           c == 0x205F || c == 0x3000;
}

/* The "+"-separated parts of s that hold more than white space, each
   stripped and lowercased: a malloc'd array of *count malloc'd strings,
   with their lengths in *lens (malloc'd). */
static char **combo_parts(const char *s, size_t n, size_t **lens, size_t *count)
{
    char **parts = xmalloc((n + 1) * sizeof *parts);
    size_t i = 0, j, a, b, k, m;
    *lens = xmalloc((n + 1) * sizeof **lens);
    *count = 0;
    for (;;) {
        for (j = i; j < n && s[j] != '+'; j++)
            ;
        a = i;
        b = j;
        while (a < b) {
            k = a;
            if (!is_space(next_char(s, b, &k))) break;
            a = k;
        }
        while (b > a) {
            k = b - 1;
            while (k > a && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
            m = k;
            if (!is_space(next_char(s, b, &m))) break;
            b = k;
        }
        if (a < b) {
            parts[*count] = lowered(s + a, b - a, &(*lens)[*count]);
            (*count)++;
        }
        if (j >= n) break;
        i = j + 1;
    }
    return parts;
}

static void free_parts(char **parts, size_t *lens, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++) free(parts[i]);
    free(parts);
    free(lens);
}

/* Whether s is one character of the Basic Multilingual Plane. */
static bool one_bmp_char(const char *s, size_t n)
{
    size_t i = 0;
    uint32_t c;
    if (n == 0) return false;
    c = next_char(s, n, &i);
    return i == n && c <= 0xFFFF;
}

bool keys_parse_combo(const char *combo, size_t len, uint64_t *mods_out, int *code, char **fallback,
                      size_t *fallback_len, cu_error *err)
{
    @autoreleasepool {
        size_t *lens, count, i;
        char **parts = combo_parts(combo, len, &lens, &count);
        uint64_t mods = 0, flag;
        int kc;
        *fallback = NULL;
        *fallback_len = 0;
        if (count == 0) {
            free_parts(parts, lens, count);
            cu_error_set(err, "the key combo \"%.*s\" names no key", (int)len, combo);
            return false;
        }
        for (i = 0; i + 1 < count; i++) {
            if (!modifier_of(parts[i], lens[i], &flag)) {
                cu_error_set(err, "\"%.*s\" in the key combo \"%.*s\" is not a modifier key", (int)lens[i], parts[i],
                             (int)len, combo);
                free_parts(parts, lens, count);
                return false;
            }
            mods |= flag;
        }
        kc = keycode_of(parts[count - 1], lens[count - 1]);
        if (kc >= 0) {
            *code = kc;
        } else if (one_bmp_char(parts[count - 1], lens[count - 1])) {
            *code = -1;
            *fallback = parts[count - 1];
            *fallback_len = lens[count - 1];
            parts[count - 1] = NULL;
        } else {
            cu_error_set(err, "unknown key \"%.*s\"", (int)lens[count - 1], parts[count - 1]);
            free_parts(parts, lens, count);
            return false;
        }
        free_parts(parts, lens, count);
        *mods_out = mods;
        return true;
    }
}

bool cu_parse_modifiers(const char *text, size_t len, uint64_t *mods_out, cu_error *err)
{
    @autoreleasepool {
        size_t *lens, count, i;
        char **parts = combo_parts(text, len, &lens, &count);
        uint64_t mods = 0, flag;
        for (i = 0; i < count; i++) {
            if (!modifier_of(parts[i], lens[i], &flag)) {
                cu_error_set(err, "\"%.*s\" is not a modifier key", (int)lens[i], parts[i]);
                free_parts(parts, lens, count);
                return false;
            }
            mods |= flag;
        }
        free_parts(parts, lens, count);
        *mods_out = mods;
        return true;
    }
}

bool keys_repeat_count(int repeat, int *count, cu_error *err)
{
    if (repeat > KEYS_MAX_REPEAT) {
        cu_error_set(err, "repeat must be at most %d, not %d", KEYS_MAX_REPEAT, repeat);
        return false;
    }
    *count = repeat > 1 ? repeat : 1;
    return true;
}

/* A chord's key going down: the modifiers mods go down first (less the
   key's own, when it is a modifier key), then the key, carrying them and,
   when it is a modifier key, its own flag and device bit. */
static void chord_down(CGKeyCode code, uint64_t mods, const UniChar *units, UniCharCount n)
{
    const modifier_key *k = modifier_key_of(code);
    uint64_t others = k ? mods & ~k->flag : mods;
    CGEventFlags held = held_flags(others);
    modifiers_down(others);
    post_key(code, true, k ? held | k->flag | k->device : held, units, n);
}

/* The chord_down(code, mods, ...) key going up, then its modifiers, so
   that nothing it pressed stays down. */
static void chord_up(CGKeyCode code, uint64_t mods, const UniChar *units, UniCharCount n)
{
    const modifier_key *k = modifier_key_of(code);
    uint64_t others = k ? mods & ~k->flag : mods;
    post_key(code, false, held_flags(others), units, n);
    modifiers_up(others);
}

/* Each character as a key pair carrying it, 5 ms apart: on the key a US
   layout types it with, inside Shift going down and up when that takes
   Shift, or else on keycode 0, which the characters then override. */
static bool type_text(const char *text, size_t len, cu_error *err)
{
    const double inter_delay = 0.005;
    size_t i = 0;
    while (i < len) {
        UniChar units[2];
        UniCharCount n;
        uint32_t c = next_char(text, len, &i);
        int keycode = 0;
        uint64_t mods = 0;
        if (c >= 0x10000) {
            units[0] = (UniChar)(0xD800 + ((c - 0x10000) >> 10));
            units[1] = (UniChar)(0xDC00 + ((c - 0x10000) & 0x3FF));
            n = 2;
        } else {
            units[0] = (UniChar)c;
            n = 1;
            if (!keys_char_to_key(c, &keycode, &mods)) {
                keycode = 0;
                mods = 0;
            }
        }
        chord_down((CGKeyCode)keycode, mods, units, n);
        chord_up((CGKeyCode)keycode, mods, units, n);
        sys_sleep(inter_delay);
        if (stopped(err)) return false;
    }
    return true;
}

bool cu_type_text(const char *text, size_t len, cu_error *err)
{
    @autoreleasepool {
        return type_text(text, len, err);
    }
}

bool cu_key(const char *combo, size_t len, int repeat, cu_error *err)
{
    @autoreleasepool {
        uint64_t mods = 0;
        int code = 0, count, k;
        char *fallback;
        size_t fallback_len;
        bool ok = true;
        if (!keys_parse_combo(combo, len, &mods, &code, &fallback, &fallback_len, err)) return false;
        if (!keys_repeat_count(repeat, &count, err)) {
            free(fallback);
            return false;
        }
        for (k = 0; ok && k < count; k++) {
            if (stopped(err)) {
                ok = false;
            } else if (fallback) {
                ok = type_text(fallback, fallback_len, err);
            } else {
                chord_down((CGKeyCode)code, mods, NULL, 0);
                chord_up((CGKeyCode)code, mods, NULL, 0);
            }
        }
        free(fallback);
        return ok;
    }
}

/* Down, a sleep, up. A stop signal cuts the sleep short; the key and its
   modifiers are released all the same. */
bool cu_hold_key(const char *combo, size_t len, double seconds, cu_error *err)
{
    @autoreleasepool {
        uint64_t mods = 0;
        int code = 0;
        char *fallback;
        size_t fallback_len;
        if (!keys_parse_combo(combo, len, &mods, &code, &fallback, &fallback_len, err)) return false;
        if (fallback) {
            cu_error_set(err, "cannot hold \"%.*s\": it is not the name of a key", (int)len, combo);
            free(fallback);
            return false;
        }
        chord_down((CGKeyCode)code, mods, NULL, 0);
        sys_sleep(seconds > 0.0 ? seconds : 0.0);
        chord_up((CGKeyCode)code, mods, NULL, 0);
        return !stopped(err);
    }
}

/* ---- Applications ----------------------------------------------------------- */

/* A value's text lowercased, "" when it is not a string. */
OUT_OF_LINE static char *lowered_text(id x, size_t *len)
{
    size_t n;
    char *t = text_of(x, &n), *l = lowered(t, n, len);
    free(t);
    return l;
}

/* Whether the active application's bundle id or name, lowercased, is the
   target. */
OUT_OF_LINE static bool active_app_is(const char *target, size_t tlen)
{
    NSWorkspace *ws = [NSWorkspace sharedWorkspace];
    NSDictionary *d;
    char *bid, *name;
    size_t bn, nn;
    bool same;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    d = [ws activeApplication];
#pragma clang diagnostic pop
    bid = lowered_text([d objectForKey:@"NSApplicationBundleIdentifier"], &bn);
    name = lowered_text([d objectForKey:@"NSApplicationName"], &nn);
    same = same_text(target, tlen, bid, bn) || same_text(target, tlen, name, nn);
    free(bid);
    free(name);
    return same;
}

/* A name with a dot and no space is tried as a bundle id first, then as an
   application's name. Once launched, it has 3 seconds to come to the
   front. */
bool cu_open_application(const char *app, size_t len, cu_launch *out, cu_error *err)
{
    @autoreleasepool {
        const double wait_seconds = 3.0;
        bool bundle_like = memchr(app, '.', len) && !memchr(app, ' ', len);
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        NSString *name = ns_of(app, len);
        BOOL ok = NO;
        char *target;
        size_t tlen;
        double deadline;
        out->launched = false;
        out->activated = false;
        out->note = NULL;
        if (bundle_like)
            ok = [ws launchAppWithBundleIdentifier:name
                                           options:NSWorkspaceLaunchDefault
                    additionalEventParamDescriptor:nil
                                  launchIdentifier:NULL];
        if (!ok) ok = [ws launchApplication:name];
        if (!ok) return true;
        out->launched = true;
        target = lowered(app, len, &tlen);
        deadline = sys_now() + wait_seconds;
        while (sys_now() < deadline) {
            if (stopped(err)) {
                free(target);
                return false;
            }
            pump(0.1);
            out->activated = active_app_is(target, tlen);
            if (out->activated) break;
        }
        free(target);
        if (stopped(err)) return false;
        if (!out->activated)
            out->note = xstrdup("launched, but not confirmed frontmost within 3.0s; "
                                "verify focus with a screenshot before typing");
        return true;
    }
}

/* Whether a, a running application, has this bundle id. */
OUT_OF_LINE static bool app_has_bundle(id a, const char *bundle_id)
{
    char *bid;
    bool same;
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return false;
    bid = text_of([a bundleIdentifier], NULL);
    same = strcmp(bid, bundle_id) == 0;
    free(bid);
    return same;
}

/* The running application with this bundle id, or nil. runningApplications
   is run-loop-cached: pump first. */
OUT_OF_LINE static id running_with_bundle(const char *bundle_id)
{
    id apps = [[NSWorkspace sharedWorkspace] runningApplications];
    NSUInteger k, n = items_count(apps);
    for (k = 0; k < n; k++) {
        id a = item_at(apps, k);
        if (app_has_bundle(a, bundle_id)) return a;
    }
    return nil;
}

#ifdef CU_BACKEND_RECORD_EVENTS
/* tests/backend/logic_test.c builds the backend with this defined, and
   stands in for the running apps: the i-th running instance of a bundle
   id (its pid), whether that instance runs and is hidden, hiding or
   showing it, and the i-th app with a window on screen. */
bool backend_fake_instance(const char *bundle_id, size_t i, pid_t *pid);
bool backend_fake_app(pid_t pid, const char *bundle_id, bool *is_hidden);
bool backend_fake_hide(pid_t pid, const char *bundle_id, bool hide);
bool backend_fake_shown(size_t i, const char **bundle_id);
void backend_find_hosts(void);
static pid_t *app_instances(const char *bundle_id, size_t *n)
{
    pid_t *pids = xmalloc(sizeof *pids), pid;
    *n = 0;
    while (backend_fake_instance(bundle_id, *n, &pid)) {
        pids = realloc(pids, (*n + 1) * sizeof *pids);
        if (!pids) abort();
        pids[(*n)++] = pid;
    }
    return pids;
}
static bool inst_state(pid_t pid, const char *bundle_id, bool *is_hidden) { return backend_fake_app(pid, bundle_id, is_hidden); }
static void inst_hide(pid_t pid, const char *bundle_id) { (void)backend_fake_hide(pid, bundle_id, true); }
static bool inst_unhide(pid_t pid, const char *bundle_id) { return backend_fake_hide(pid, bundle_id, false); }
static char **shown_apps_now(size_t *n)
{
    char **out = xmalloc(0);
    const char *b;
    size_t i;
    *n = 0;
    for (i = 0; backend_fake_shown(i, &b); i++) {
        out = realloc(out, (*n + 1) * sizeof *out);
        if (!out) abort();
        out[(*n)++] = xstrdup(b);
    }
    return out;
}
/* The hosts as cu_backend_init finds them, without its NSApplication. */
void backend_find_hosts(void) { hosts_find(); }
#else
/* Whether a is a running application, and if so whether it is hidden. */
OUT_OF_LINE static bool app_state(id a, bool *is_hidden)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return false;
    *is_hidden = [a isHidden];
    return true;
}

/* a.hide(); false when a is not a running application. The BOOL is for
   the log only: -hide returns NO even when the app hides (observed on
   10.9.5), so a caller must not take NO for a refusal. Returns true when
   the hide was sent. */
OUT_OF_LINE static bool hide_app(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return false;
    (void)[a hide];
    return true;
}

/* a.unhide(); false when a is not a running application */
OUT_OF_LINE static bool unhide_app(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return false;
    [a unhide];
    return true;
}

/* Adds a's pid to *pids when a is a running application with this bundle
   id. */
OUT_OF_LINE static void add_instance(id a, const char *bundle_id, pid_t **pids, size_t *n)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)] || !app_has_bundle(a, bundle_id)) return;
    *pids = realloc(*pids, (*n + 1) * sizeof **pids);
    if (!*pids) abort();
    (*pids)[(*n)++] = [a processIdentifier];
}

/* The pids of every running instance of the app with this bundle id (an
   app can run more than once, as with open -n), malloc'd.
   runningApplications is run-loop-cached: pump first. */
OUT_OF_LINE static pid_t *app_instances(const char *bundle_id, size_t *n)
{
    pid_t *pids = xmalloc(sizeof *pids);
    *n = 0;
    id apps = [[NSWorkspace sharedWorkspace] runningApplications];
    NSUInteger k, count = items_count(apps);
    for (k = 0; k < count; k++) add_instance(item_at(apps, k), bundle_id, &pids, n);
    return pids;
}

/* The running application with this pid, if it has this bundle id (a pid
   can be reused), or nil. */
OUT_OF_LINE static id instance(pid_t pid, const char *bundle_id)
{
    id a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    return app_has_bundle(a, bundle_id) ? a : nil;
}

/* One instance of an app: whether it still runs and is hidden, and hiding
   or showing it; false when it no longer runs. */
static bool inst_state(pid_t pid, const char *bundle_id, bool *is_hidden) { return app_state(instance(pid, bundle_id), is_hidden); }
static void inst_hide(pid_t pid, const char *bundle_id) { (void)hide_app(instance(pid, bundle_id)); }
static bool inst_unhide(pid_t pid, const char *bundle_id) { return unhide_app(instance(pid, bundle_id)); }
static char **shown_apps_now(size_t *n);
#endif

/* a's name for people, "" when it has none or is not a running
   application */
OUT_OF_LINE static char *app_name(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return xstrdup("");
    return text_of([a localizedName], NULL);
}

/* a's bundle id, "" when it has none or is not a running application */
OUT_OF_LINE static char *app_bundle(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return xstrdup("");
    return text_of([a bundleIdentifier], NULL);
}

/* The record of the instance the engine hid, or NULL. */
static hidden_app *hidden_record(const char *bundle_id, pid_t pid)
{
    size_t i;
    for (i = 0; i < g_nhidden; i++)
        if (g_hidden[i].pid == pid && strcmp(g_hidden[i].bundle_id, bundle_id) == 0) return &g_hidden[i];
    return NULL;
}

/* Drops the i-th record. */
static void forget_hidden(size_t i)
{
    free(g_hidden[i].bundle_id);
    memmove(&g_hidden[i], &g_hidden[i + 1], (g_nhidden - i - 1) * sizeof *g_hidden);
    g_nhidden--;
}

static bool named_in(const char *bundle_id, const char *const *list, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (list[i] && strcmp(list[i], bundle_id) == 0) return true;
    return false;
}

static bool is_host(const char *bundle_id)
{
    return named_in(bundle_id, (const char *const *)g_hosts.bundles, g_hosts.n);
}

/* Hides every running instance of one app. Only an instance it hid
   itself is recorded, for cu_unhide_apps to show again, whatever -hide
   answered (it says NO on 10.9 though the app hides): one the user had
   hidden already stays theirs, and stays hidden after the idle unhide and
   at exit. One the engine hid before and the user showed again is hidden
   again, and is still the engine's. A hide this
   call made marks its record fresh: isHidden says so only once the run
   loop has run. */
static void hide_one(const char *b)
{
    size_t n, i;
    pid_t *pids = app_instances(b, &n);
    for (i = 0; i < n; i++) {
        bool already = false;
        hidden_app *h;
        if (!inst_state(pids[i], b, &already)) continue;
        if ((h = hidden_record(b, pids[i])) != NULL) {
            inst_hide(pids[i], b);
            h->fresh = true;
            continue;
        }
        if (already) continue;
        inst_hide(pids[i], b);
        g_hidden = realloc(g_hidden, (g_nhidden + 1) * sizeof *g_hidden);
        if (!g_hidden) abort();
        g_hidden[g_nhidden].bundle_id = xstrdup(b);
        g_hidden[g_nhidden].pid = pids[i];
        g_hidden[g_nhidden++].fresh = true;
    }
    free(pids);
}

/* Shows, and forgets, every instance the engine hid of an app keep now
   names that is not a host: granted since it was hidden. */
static void show_granted(const char *const *keep, size_t nkeep)
{
    size_t i = 0;
    while (i < g_nhidden) {
        if (!named_in(g_hidden[i].bundle_id, keep, nkeep) || is_host(g_hidden[i].bundle_id)) {
            i++;
            continue;
        }
        inst_unhide(g_hidden[i].pid, g_hidden[i].bundle_id);
        forget_hidden(i);
    }
}

/* Forgets the instances the engine hid that have quit since: there is
   nothing left to show, and their pid may come back as another app's. */
static void forget_quit(void)
{
    size_t i = 0;
    bool hidden;
    while (i < g_nhidden) {
        if (inst_state(g_hidden[i].pid, g_hidden[i].bundle_id, &hidden)) i++;
        else forget_hidden(i);
    }
}

/* The other apps the engine has hidden now, each once: an app, not a
   host, with an instance on record that is hidden, by isHidden or by a
   hide in this call (fresh). One the person showed again that shows no
   window, so that this call did not hide it again, is not. */
static size_t others_hidden(void)
{
    size_t i, k, count = 0;
    bool *counts = xmalloc((g_nhidden + 1) * sizeof *counts), hidden, seen;
    for (i = 0; i < g_nhidden; i++) {
        counts[i] = !is_host(g_hidden[i].bundle_id) &&
                    inst_state(g_hidden[i].pid, g_hidden[i].bundle_id, &hidden) && (hidden || g_hidden[i].fresh);
        if (!counts[i]) continue;
        seen = false;
        for (k = 0; k < i && !seen; k++) seen = counts[k] && strcmp(g_hidden[k].bundle_id, g_hidden[i].bundle_id) == 0;
        if (!seen) count++;
    }
    free(counts);
    return count;
}

/* The bundle ids, each once and malloc'd, of the apps with a hideable
   window among the windows given. */
static char **apps_of_windows(const cu_window *w, size_t nw, size_t *n)
{
    char **out = xmalloc((nw + 1) * sizeof *out);
    size_t i, k;
    bool dup;
    *n = 0;
    for (i = 0; i < nw; i++) {
        if (!w[i].hideable || !w[i].bundle_id) continue;
        dup = false;
        for (k = 0; k < *n && !dup; k++) dup = strcmp(out[k], w[i].bundle_id) == 0;
        if (!dup) out[(*n)++] = xstrdup(w[i].bundle_id);
    }
    return out;
}

/* The hosts first, whether or not keep names them, then, with others,
   every app showing a hideable window that keep does not name: among the
   windows given, or, with none, those on screen now (shown_apps_now
   leaves this process out). An app the user hid shows no window, so it
   is never among them. An app the engine hid that keep names now is shown
   again. */
bool cu_hide_apps(const char *const *keep, size_t nkeep, bool others, const cu_window *shown_windows,
                  size_t nshown, size_t *count, cu_error *err)
{
    @autoreleasepool {
        size_t i, n = 0;
        char **shown;
        (void)err;
        *count = 0;
        if (!g_hosts.n && !others) return true;
        pump(0.05);
        forget_quit();
        for (i = 0; i < g_nhidden; i++) g_hidden[i].fresh = false;
        for (i = 0; i < g_hosts.n; i++) hide_one(g_hosts.bundles[i]);
        *count = g_hosts.n;
        if (!others) return true;
        show_granted(keep, nkeep);
        shown = shown_windows ? apps_of_windows(shown_windows, nshown, &n) : shown_apps_now(&n);
        for (i = 0; i < n; i++) {
            if (!named_in(shown[i], keep, nkeep) && !is_host(shown[i])) hide_one(shown[i]);
            free(shown[i]);
        }
        free(shown);
        *count += others_hidden();
        return true;
    }
}

/* Every instance cu_hide_apps hid, host or not by now: a tmux client that
   has detached since still has its terminal hidden, and an app granted
   since is shown too. */
bool cu_unhide_apps(cu_error *err)
{
    @autoreleasepool {
        size_t i;
        (void)err;
        if (!g_nhidden) return true;
        pump(0.05);
        for (i = 0; i < g_nhidden; i++) {
            inst_unhide(g_hidden[i].pid, g_hidden[i].bundle_id);
            free(g_hidden[i].bundle_id);
        }
        free(g_hidden);
        g_hidden = NULL;
        g_nhidden = 0;
        return true;
    }
}

/* The names of the running hosts, joined: "A", "A and B", "A, B and C". */
bool cu_host_display_name(char **name, cu_error *err)
{
    @autoreleasepool {
        char **names;
        size_t i, k = 0, len = 1;
        (void)err;
        if (!g_hosts.n) {
            *name = xstrdup("");
            return true;
        }
        pump(0.05);
        names = xmalloc(g_hosts.n * sizeof *names);
        for (i = 0; i < g_hosts.n; i++) {
            names[k] = app_name(running_with_bundle(g_hosts.bundles[i]));
            if (*names[k]) len += strlen(names[k++]) + 5;
            else free(names[k]);
        }
        *name = xmalloc(len);
        (*name)[0] = 0;
        for (i = 0; i < k; i++) {
            if (i) strcat(*name, i + 1 == k ? " and " : ", ");
            strcat(*name, names[i]);
            free(names[i]);
        }
        free(names);
        return true;
    }
}

bool cu_frontmost_bundle(char **bundle_id, cu_error *err)
{
    @autoreleasepool {
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        NSDictionary *d;
        NSRunningApplication *a;
        (void)err;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        d = [ws activeApplication];
#pragma clang diagnostic pop
        if ([d count]) {
            *bundle_id = text_of([d objectForKey:@"NSApplicationBundleIdentifier"], NULL);
            if (**bundle_id) return true;
            free(*bundle_id);
        }
        pump(0.05);
        a = [ws frontmostApplication];
        *bundle_id = app_bundle(a);
        return true;
    }
}

/* A window-info dictionary's value for key, or NULL. */
static CFTypeRef info_get(CFTypeRef d, CFStringRef key)
{
    if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) return NULL;
    return CFDictionaryGetValue((CFDictionaryRef)d, key);
}

/* A window-info number, or dflt when it is missing. */
static double info_num(CFTypeRef d, CFStringRef key, double dflt)
{
    CFTypeRef v = info_get(d, key);
    double x;
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return dflt;
    CFNumberGetValue((CFNumberRef)v, kCFNumberDoubleType, &x);
    return x;
}

/* A number truncated toward zero, within int64 (NaN is 0). */
static int64_t whole(double v)
{
    if (isnan(v)) return 0;
    v = trunc(v);
    if (v >= 9223372036854775807.0) return INT64_MAX;
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)v;
}

/* x // y for y > 0 */
static int64_t floordiv(int64_t x, int64_t y)
{
    int64_t q = x / y;
    if ((x % y != 0) && ((x < 0) != (y < 0))) q--;
    return q;
}

typedef struct { pid_t pid; char *bundle_id; } pid_bundle;

/* The bundle id of the running application with this pid, "" when it has
   none, or NULL when no application has the pid. */
OUT_OF_LINE static char *bundle_of_pid(pid_t pid)
{
    @autoreleasepool {
        NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (!a) return NULL;
        return app_bundle(a);
    }
}

/* Whether a window belongs to the window server itself: its owner is named
   "Window Server" and the owner pid runs a WindowServer binary under
   /System (on 10.9, CoreGraphics.framework's), which a process that only
   names itself so cannot. */
static bool is_window_server(CFTypeRef name, pid_t pid)
{
    static const char dir[] = "/System/Library/", base[] = "/WindowServer";
    char path[PROC_PIDPATHINFO_MAXSIZE];
    size_t n;
    if (!name || CFGetTypeID(name) != CFStringGetTypeID() ||
        CFStringCompare((CFStringRef)name, CFSTR("Window Server"), 0) != kCFCompareEqualTo)
        return false;
    if (proc_pidpath(pid, path, sizeof path) <= 0) return false;
    n = strlen(path);
    return strncmp(path, dir, sizeof dir - 1) == 0 && n >= sizeof base - 1 &&
           strcmp(path + n - (sizeof base - 1), base) == 0;
}

/* Apps whose windows are the system's furniture, which cu_owner_at_point
   counts as the Finder's: the Dock (and its desktop picture), the menu
   extras, Spotlight and Notification Center. */
static const char *const FURNITURE[] = {
    "com.apple.dock", "com.apple.systemuiserver", "com.apple.Spotlight", "com.apple.notificationcenterui",
};

keys_owner keys_window_owner(int64_t layer, bool window_server, const char *owner_bundle, bool in_menu_bar)
{
    size_t k;
    if (window_server) {
        if (layer >= kCGMainMenuWindowLevel) return OWNER_FRONTMOST;
        return layer < kCGNormalWindowLevel ? OWNER_FINDER : OWNER_UNKNOWN;
    }
    if (!owner_bundle) return OWNER_UNKNOWN;
    for (k = 0; k < sizeof FURNITURE / sizeof *FURNITURE; k++)
        if (strcmp(owner_bundle, FURNITURE[k]) == 0) return OWNER_FINDER;
    if (layer == kCGStatusWindowLevel && in_menu_bar) return OWNER_FINDER;
    return OWNER_APP;
}

/* This process's panel is never hidden; an app without a bundle id cannot
   be named to hide; and the furniture is the system's. */
bool keys_window_hideable(int64_t layer, double alpha, bool own, const char *owner_bundle)
{
    size_t k;
    if (own || layer < kCGNormalWindowLevel || layer >= kCGMainMenuWindowLevel || alpha <= 0.01) return false;
    if (!owner_bundle || !*owner_bundle) return false;
    for (k = 0; k < sizeof FURNITURE / sizeof *FURNITURE; k++)
        if (strcmp(owner_bundle, FURNITURE[k]) == 0) return false;
    return true;
}

bool keys_window_masked(int64_t layer, double alpha, bool own, bool window_server, const char *owner_bundle,
                        const char *const *keep, size_t nkeep)
{
    size_t k;
    if (own || window_server || layer < kCGNormalWindowLevel || layer >= kCGMainMenuWindowLevel || alpha <= 0.01)
        return false;
    if (!owner_bundle || !*owner_bundle) return true;
    for (k = 0; k < sizeof FURNITURE / sizeof *FURNITURE; k++)
        if (strcmp(owner_bundle, FURNITURE[k]) == 0) return false;
    for (k = 0; k < nkeep; k++)
        if (strcmp(owner_bundle, keep[k]) == 0) return false;
    return true;
}

/* An on-screen window, for a masked capture. */
typedef struct {
    CGWindowID id;
    CGRect bounds;      /* global points */
    bool masked;
} shown_window;

/* The on-screen windows, front to back, desktop elements included, each
   marked by keys_window_masked when it overlaps bounds; malloc'd. Each pid's application is looked
   up once, and only for a window the cheap tests leave in doubt. */
static shown_window *shown_windows(const cu_mask *mask, CGRect bounds, size_t *n, size_t *masked)
{
    CFArrayRef raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    CFIndex i, total = raw ? CFArrayGetCount(raw) : 0;
    shown_window *out = xmalloc(((size_t)total + 1) * sizeof *out);
    pid_bundle *cache = xmalloc(((size_t)total + 1) * sizeof *cache);
    pid_t self = getpid();
    size_t ncache = 0, c;
    *n = *masked = 0;
    for (i = 0; i < total; i++) {
        CFTypeRef w = CFArrayGetValueAtIndex(raw, i), b;
        int64_t layer = whole(info_num(w, kCGWindowLayer, 0));
        double alpha = info_num(w, kCGWindowAlpha, 1.0);
        pid_t pid = (pid_t)info_num(w, kCGWindowOwnerPID, 0);
        bool server = is_window_server(info_get(w, kCGWindowOwnerName), pid), m;
        shown_window *sw = &out[(*n)++];
        sw->id = (CGWindowID)info_num(w, kCGWindowNumber, 0);
        b = info_get(w, kCGWindowBounds);
        sw->bounds = CGRectMake(info_num(b, CFSTR("X"), 0), info_num(b, CFSTR("Y"), 0),
                                info_num(b, CFSTR("Width"), 0), info_num(b, CFSTR("Height"), 0));
        /* With no owner, the rule says masked unless a cheap test spares it. */
        m = CGRectIntersectsRect(sw->bounds, bounds) &&
            keys_window_masked(layer, alpha, pid == self, server, NULL, mask->keep, mask->nkeep);
        if (m) {
            for (c = 0; c < ncache && cache[c].pid != pid; c++)
                ;
            if (c == ncache) {
                cache[ncache].pid = pid;
                cache[ncache].bundle_id = bundle_of_pid(pid);
                ncache++;
            }
            m = keys_window_masked(layer, alpha, false, false, cache[c].bundle_id, mask->keep, mask->nkeep);
        }
        sw->masked = m;
        if (m) (*masked)++;
    }
    for (c = 0; c < ncache; c++) free(cache[c].bundle_id);
    free(cache);
    if (raw) CFRelease(raw);
    return out;
}

/* The windows in front of the window, drawn over the whole context (which
   shows the display's bounds), clipped to clip: where none is, what the
   context holds shows through. */
static void draw_above(CGContextRef ctx, CGRect bounds, CGWindowID window, CGRect clip)
{
    CGImageRef img = CGWindowListCreateImage(bounds, kCGWindowListOptionOnScreenAboveWindow, window,
                                             kCGWindowImageDefault);
    if (!img) return;
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, clip);
    CGContextDrawImage(ctx, CGRectMake(0, 0, CGBitmapContextGetWidth(ctx), CGBitmapContextGetHeight(ctx)), img);
    CGContextRestoreGState(ctx);
    CGImageRelease(img);
}

/* Whether the console session's screen is locked. Then a capture of some
   windows (CGWindowListCreateImage of the windows above one, or
   CGWindowListCreateImageFromArray) never returns on 10.9 (seen
   2026-12-14), and the display shows only the lock screen. */
static bool screen_locked(void)
{
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    CFTypeRef v = session ? CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked")) : NULL;
    bool locked = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)v);
    if (session) CFRelease(session);
    return locked;
}

/* Optional screenshot context. Only examine the focused window's direct
   children, never field values or the rest of the accessibility tree. */
static CFTypeRef ax_attribute(AXUIElementRef element, CFStringRef key, CFTypeID type)
{
    CFTypeRef value = NULL;
    if (AXUIElementCopyAttributeValue(element, key, &value) != kAXErrorSuccess || !value) return NULL;
    if (CFGetTypeID(value) == type) return value;
    CFRelease(value);
    return NULL;
}

static bool ax_geometry(AXUIElementRef element, CFStringRef key, AXValueType type, void *out)
{
    AXValueRef value = ax_attribute(element, key, AXValueGetTypeID());
    if (!value) return false;
    bool ok = AXValueGetValue(value, type, out);
    CFRelease(value);
    return ok;
}

static bool ax_owned(CFTypeRef element, pid_t pid)
{
    pid_t owner;
    return element && CFGetTypeID(element) == AXUIElementGetTypeID() &&
           AXUIElementGetPid(element, &owner) == kAXErrorSuccess && owner == pid;
}

/* Check the actual point that to_screen would reconstruct from the
   rounded JPEG coordinates. A small button can fall between pixels. */
bool keys_button_center(const cu_shot *shot, keys_rect frame, cu_shot_button *b, cu_point *hit)
{
    double x = frame.x - shot->origin_x, y = frame.y - shot->origin_y;
    if (!(shot->width > 0 && shot->height > 0 && frame.width > 0 && frame.height > 0 &&
          x >= 0 && y >= 0 && x + frame.width <= shot->display_width &&
          y + frame.height <= shot->display_height)) return false;
    b->x = (int64_t)round((x + frame.width / 2) * shot->width / shot->display_width);
    b->y = (int64_t)round((y + frame.height / 2) * shot->height / shot->display_height);
    if (b->x >= shot->width || b->y >= shot->height) return false;
    hit->x = shot->origin_x + round((double)b->x * shot->display_width / shot->width);
    hit->y = shot->origin_y + round((double)b->y * shot->display_height / shot->height);
    return hit->x >= frame.x && hit->x < frame.x + frame.width &&
           hit->y >= frame.y && hit->y < frame.y + frame.height;
}

static void ax_button(AXUIElementRef system, AXUIElementRef child, cu_shot *shot)
{
    CFStringRef role = ax_attribute(child, kAXRoleAttribute, CFStringGetTypeID()), title;
    AXUIElementRef hit = NULL;
    CGRect frame;
    cu_point point;
    cu_shot_button *b = &shot->buttons[shot->nbuttons];
    if (!role) return;
    bool button = CFEqual(role, kAXButtonRole);
    CFRelease(role);
    if (!button || !ax_geometry(child, kAXPositionAttribute, kAXValueCGPointType, &frame.origin) ||
        !ax_geometry(child, kAXSizeAttribute, kAXValueCGSizeType, &frame.size)) return;
    keys_rect rect = { frame.origin.x, frame.origin.y, frame.size.width, frame.size.height };
    if (!keys_button_center(shot, rect, b, &point) ||
        AXUIElementCopyElementAtPosition(system, point.x, point.y, &hit) != kAXErrorSuccess || !hit) return;
    bool visible = CFEqual(child, hit);
    CFRelease(hit);
    if (!visible) return;
    title = ax_attribute(child, kAXTitleAttribute, CFStringGetTypeID());
    if (!title) return;
    CFIndex n = CFStringGetLength(title), used = 0;
    if (n > 0 && n < (CFIndex)sizeof b->title &&
        CFStringGetBytes(title, CFRangeMake(0, n), kCFStringEncodingUTF8, 0, false,
                         (UInt8 *)b->title, sizeof b->title - 1, &used) == n &&
        used > 0 && !memchr(b->title, 0, (size_t)used)) {
        b->title[used] = 0;
        shot->nbuttons++;
    }
    CFRelease(title);
}

static void screenshot_buttons(const cu_mask *mask, cu_shot *shot)
{
    NSRunningApplication *front = [[NSWorkspace sharedWorkspace] frontmostApplication];
    if (![front isKindOfClass:CLASS(NSRunningApplication)]) return;
    pid_t pid = [front processIdentifier];
    char *bundle = app_bundle(front);
    size_t i;
    for (i = 0; i < mask->nkeep && strcmp(mask->keep[i], bundle); i++)
        ;
    free(bundle);
    if (i == mask->nkeep || pid <= 0 || pid == getpid()) return;

    AXUIElementRef system = AXUIElementCreateSystemWide();
    if (!system) return;
    if (AXUIElementSetMessagingTimeout(system, 0.03f) == kAXErrorSuccess) {
        double deadline = sys_now() + 0.1;
        AXUIElementRef app = AXUIElementCreateApplication(pid);
        AXUIElementRef window = app ? ax_attribute(app, kAXFocusedWindowAttribute, AXUIElementGetTypeID()) : NULL;
        CFArrayRef children = NULL;
        if (ax_owned(window, pid) &&
            AXUIElementCopyAttributeValues(window, kAXChildrenAttribute, 0, 24, &children) == kAXErrorSuccess &&
            children) {
            CFIndex count = CFArrayGetCount(children);
            for (CFIndex j = 0; j < count && shot->nbuttons < CU_BUTTON_LIMIT; j++) {
                if (sys_stopping() || sys_now() >= deadline) break;
                AXUIElementRef child = CFArrayGetValueAtIndex(children, j);
                if (ax_owned(child, pid)) ax_button(system, child, shot);
            }
            CFRelease(children);
        }
        if (window) CFRelease(window);
        if (app) CFRelease(app);
        AXUIElementSetMessagingTimeout(system, 0);
    }
    CFRelease(system);
}

/* The display, as CGDisplayCreateImage captures it, except that with a
   mask each masked window (cu_mask) is covered in flat gray: back to
   front, its rectangle is filled and the windows in front of it are drawn
   again over it. A masked window in front of another is drawn so too, and
   then covered in its turn. */
static CGImageRef display_image(CGDirectDisplayID did, const cu_mask *mask, size_t *masked)
{
    CGRect bounds = CGDisplayBounds(did);
    shown_window *w;
    size_t n, i;
    size_t pw = CGDisplayPixelsWide(did), ph = CGDisplayPixelsHigh(did);
    double sx, sy;
    CGColorSpaceRef space;
    CGContextRef ctx;
    CGImageRef img, whole;
    *masked = 0;
    if (!mask || screen_locked()) return CGDisplayCreateImage(did);
    w = shown_windows(mask, bounds, &n, masked);
    if (!*masked || !pw || !ph || CGRectIsEmpty(bounds)) {
        free(w);
        return CGDisplayCreateImage(did);
    }
    space = CGColorSpaceCreateDeviceRGB();
    ctx = CGBitmapContextCreate(NULL, pw, ph, 8, 0, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    if (!ctx) {
        free(w);
        return NULL;
    }
    sx = pw / bounds.size.width;
    sy = ph / bounds.size.height;
    whole = CGDisplayCreateImage(did);
    if (!whole) {
        CGContextRelease(ctx);
        free(w);
        return NULL;
    }
    CGContextDrawImage(ctx, CGRectMake(0, 0, pw, ph), whole);
    CGImageRelease(whole);
    for (i = n; i-- > 0;) {
        CGRect r;
        if (!w[i].masked) continue;
        r = CGRectIntersection(w[i].bounds, bounds);
        if (CGRectIsNull(r) || CGRectIsEmpty(r)) continue;
        /* global points, top-left origin, to the context's pixels, bottom-left origin */
        r = CGRectMake((r.origin.x - bounds.origin.x) * sx,
                       ph - (r.origin.y - bounds.origin.y + r.size.height) * sy, r.size.width * sx,
                       r.size.height * sy);
        CGContextSetRGBFillColor(ctx, 0.5, 0.5, 0.5, 1.0);
        CGContextFillRect(ctx, r);
        draw_above(ctx, bounds, w[i].id, r);
    }
    img = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    free(w);
    return img;
}

#ifndef CU_BACKEND_RECORD_EVENTS
/* The bundle ids of the apps with a hideable window on screen
   (keys_window_hideable), each once, malloc'd; each pid's application is
   looked up once. cu_hide_apps asks only when the core has no window
   list of its own to give. */
static char **shown_apps_now(size_t *n)
{
    CFArrayRef raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly |
                                                    kCGWindowListExcludeDesktopElements,
                                                kCGNullWindowID);
    CFIndex i, total = raw ? CFArrayGetCount(raw) : 0;
    char **out = xmalloc(((size_t)total + 1) * sizeof *out);
    pid_t self = getpid(), *asked = xmalloc(((size_t)total + 1) * sizeof *asked);
    size_t k, nasked = 0;
    *n = 0;
    for (i = 0; i < total; i++) {
        CFTypeRef w = CFArrayGetValueAtIndex(raw, i);
        int64_t layer = whole(info_num(w, kCGWindowLayer, 0));
        pid_t pid = (pid_t)info_num(w, kCGWindowOwnerPID, 0);
        char *b;
        bool dup = false;
        /* The cheap tests first: bundle_of_pid asks AppKit. */
        if (!keys_window_hideable(layer, info_num(w, kCGWindowAlpha, 1.0), pid == self, "-")) continue;
        /* A pid asked about already is settled: its app is listed, or has
           no bundle id or is furniture, whatever the window. */
        for (k = 0; k < nasked && !dup; k++) dup = asked[k] == pid;
        if (dup) continue;
        asked[nasked++] = pid;
        b = bundle_of_pid(pid);
        if (!keys_window_hideable(layer, 1.0, false, b)) {
            free(b);
            continue;
        }
        for (k = 0; k < *n && !dup; k++) dup = strcmp(out[k], b) == 0;
        if (dup) free(b);
        else out[(*n)++] = b;
    }
    free(asked);
    if (raw) CFRelease(raw);
    return out;
}
#endif

bool keys_in_menu_bar(const keys_rect *w, const keys_rect *d, size_t n, double thickness)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (w->x >= d[i].x && w->x + w->width <= d[i].x + d[i].width && w->y >= d[i].y &&
            w->y + w->height <= d[i].y + thickness)
            return true;
    return false;
}

/* The topmost visible window holding the point decides, front to back as
   the window server lists them, desktop elements included, by
   keys_window_owner's rule. */
bool cu_owner_at_point(double x, double y, char **bundle_id, cu_error *err)
{
    @autoreleasepool {
        CGDirectDisplayID ids[MAX_DISPLAYS];
        keys_rect bars[MAX_DISPLAYS];
        uint32_t nd = 0, k;
        double thickness = [[NSStatusBar systemStatusBar] thickness];
        CFArrayRef raw;
        CFIndex i, n;
        *bundle_id = NULL;
        if (CGGetActiveDisplayList(MAX_DISPLAYS, ids, &nd) != kCGErrorSuccess) nd = 0;
        for (k = 0; k < nd; k++) {
            CGRect r = CGDisplayBounds(ids[k]);
            bars[k].x = r.origin.x;
            bars[k].y = r.origin.y;
            bars[k].width = r.size.width;
            bars[k].height = r.size.height;
        }
        raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        n = raw ? CFArrayGetCount(raw) : 0;
        for (i = 0; i < n; i++) {
            CFTypeRef w = CFArrayGetValueAtIndex(raw, i), b;
            keys_rect r;
            int64_t layer = whole(info_num(w, kCGWindowLayer, 0));
            pid_t pid = (pid_t)info_num(w, kCGWindowOwnerPID, 0);
            bool server;
            char *owner;
            if (info_num(w, kCGWindowAlpha, 1.0) <= 0.01) continue;
            b = info_get(w, kCGWindowBounds);
            r.x = info_num(b, CFSTR("X"), 0);
            r.y = info_num(b, CFSTR("Y"), 0);
            r.width = info_num(b, CFSTR("Width"), 0);
            r.height = info_num(b, CFSTR("Height"), 0);
            if (!(r.x <= x && x < r.x + r.width && r.y <= y && y < r.y + r.height)) continue;
            server = is_window_server(info_get(w, kCGWindowOwnerName), pid);
            owner = server ? NULL : bundle_of_pid(pid);
            switch (keys_window_owner(layer, server, owner, keys_in_menu_bar(&r, bars, nd, thickness))) {
            case OWNER_FRONTMOST:
                free(owner);
                if (raw) CFRelease(raw);
                return cu_frontmost_bundle(bundle_id, err);
            case OWNER_FINDER:
                free(owner);
                *bundle_id = xstrdup("com.apple.finder");
                break;
            case OWNER_UNKNOWN:
                free(owner);
                *bundle_id = xstrdup("");
                break;
            case OWNER_APP:
                *bundle_id = owner;
                break;
            }
            break;
        }
        if (raw) CFRelease(raw);
        if (!*bundle_id) *bundle_id = xstrdup("");
        return true;
    }
}

bool cu_list_window_locations(const char *const *bundle_ids, size_t n, cu_window **out, size_t *count,
                              cu_error *err)
{
    @autoreleasepool {
        CFArrayRef raw;
        CFIndex i, total;
        cu_display d[MAX_DISPLAYS];
        uint32_t nd, k;
        pid_bundle *cache;
        size_t ncache = 0, c, j;
        (void)err;
        *count = 0;
        raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                         kCGNullWindowID);
        if (!raw) {
            *out = xmalloc(0);
            return true;
        }
        nd = displays(d);
        total = CFArrayGetCount(raw);
        *out = xmalloc((size_t)total * sizeof **out);
        cache = xmalloc((size_t)total * sizeof *cache);
        for (i = 0; i < total; i++) {
            CFTypeRef w = CFArrayGetValueAtIndex(raw, i), b;
            pid_t pid = (pid_t)info_num(w, kCGWindowOwnerPID, 0);
            int64_t bx, by, bw, bh, cx, cy;
            const char *bid;
            cu_window *win;
            bool found;
            /* Each pid's application is looked up once per call. */
            for (c = 0; c < ncache && cache[c].pid != pid; c++)
                ;
            if (c == ncache) {
                cache[ncache].pid = pid;
                cache[ncache].bundle_id = bundle_of_pid(pid);
                ncache++;
            }
            bid = cache[c].bundle_id;
            if (n > 0) {
                found = false;
                for (j = 0; bid && j < n && !found; j++) found = strcmp(bid, bundle_ids[j]) == 0;
                if (!found) continue;
            }
            b = info_get(w, kCGWindowBounds);
            bx = whole(info_num(b, CFSTR("X"), 0));
            by = whole(info_num(b, CFSTR("Y"), 0));
            bw = whole(info_num(b, CFSTR("Width"), 0));
            bh = whole(info_num(b, CFSTR("Height"), 0));
            cx = bx + floordiv(bw, 2);
            cy = by + floordiv(bh, 2);
            win = &(*out)[(*count)++];
            win->has_display = nd > 0;
            win->display_id = nd ? d[0].id : 0;
            for (k = 0; k < nd; k++) {
                if (d[k].origin_x <= cx && cx < d[k].origin_x + d[k].width && d[k].origin_y <= cy &&
                    cy < d[k].origin_y + d[k].height) {
                    win->display_id = d[k].id;
                    break;
                }
            }
            win->bundle_id = bid ? xstrdup(bid) : NULL;
            win->owner_name = text_of_cf(info_get(w, kCGWindowOwnerName), NULL);
            win->title = text_of_cf(info_get(w, kCGWindowName), NULL);
            win->x = bx;
            win->y = by;
            win->width = bw;
            win->height = bh;
            win->number = whole(info_num(w, kCGWindowNumber, 0));
            win->layer = whole(info_num(w, kCGWindowLayer, 0));
            win->hideable = keys_window_hideable(win->layer, info_num(w, kCGWindowAlpha, 1.0), pid == getpid(), bid);
        }
        for (c = 0; c < ncache; c++) free(cache[c].bundle_id);
        free(cache);
        CFRelease(raw);
        return true;
    }
}

/* One running application, if it has a bundle id. */
OUT_OF_LINE static bool running_entry(id a, cu_app *out)
{
    id bid;
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return false;
    bid = [a bundleIdentifier];
    if (bid == nil) return false;
    out->bundle_id = text_of(bid, NULL);
    out->localized_name = app_name(a);
    out->pid = [a processIdentifier];
    out->is_active = [a isActive] ? true : false;
    return true;
}

bool cu_list_running_applications(cu_app **out, size_t *count, cu_error *err)
{
    @autoreleasepool {
        size_t cap = 16;
        (void)err;
        *count = 0;
        *out = xmalloc(cap * sizeof **out);
        pump(0.05);   /* runningApplications is run-loop-cached; refresh first */
        id apps = [[NSWorkspace sharedWorkspace] runningApplications];
        NSUInteger k, n = items_count(apps);
        for (k = 0; k < n; k++) {
            id a = item_at(apps, k);
            if (*count == cap) {
                cap *= 2;
                *out = realloc(*out, cap * sizeof **out);
                if (!*out) abort();
            }
            if (running_entry(a, &(*out)[*count])) (*count)++;
        }
        return true;
    }
}

/* ---- Apps by name, and their categories --------------------------------------
   cu_resolve_app looks among the running apps, the .app bundles in the
   folders src/core/apps.c lists for request_access's description
   (/Applications, /Applications/Utilities and ~/Applications), and, for a
   name with a dot, the app LaunchServices knows by that bundle id. Bundle
   ids compare as LaunchServices compares them, without regard to case. */

/* An app that a name could mean: its bundle id and the names people know
   it by (a running app's localized name; a bundle's CFBundleDisplayName,
   CFBundleName and file name). */
typedef struct {
    char *bundle_id;
    char *names[3];
    size_t nnames;
} app_candidate;

typedef struct {
    app_candidate *items;
    size_t n, cap;
} app_candidates;

/* A new candidate, or NULL when bid is empty; it takes bid. */
static app_candidate *candidate_add(app_candidates *c, char *bid)
{
    app_candidate *a;
    if (!*bid) {
        free(bid);
        return NULL;
    }
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->items = realloc(c->items, c->cap * sizeof *c->items);
        if (!c->items) abort();
    }
    a = &c->items[c->n++];
    a->bundle_id = bid;
    a->nnames = 0;
    return a;
}

/* Adds name (taken) unless it is empty. */
static void candidate_name(app_candidate *a, char *name)
{
    if (*name && a->nnames < sizeof a->names / sizeof *a->names) a->names[a->nnames++] = name;
    else free(name);
}

static void candidates_free(app_candidates *c)
{
    size_t i, k;
    for (i = 0; i < c->n; i++) {
        free(c->items[i].bundle_id);
        for (k = 0; k < c->items[i].nnames; k++) free(c->items[i].names[k]);
    }
    free(c->items);
}

/* a, a running application with a bundle id, as a candidate. */
OUT_OF_LINE static void candidate_running(id a, app_candidates *c)
{
    app_candidate *cand;
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return;
    cand = candidate_add(c, text_of([a bundleIdentifier], NULL));
    if (cand) candidate_name(cand, text_of([a localizedName], NULL));
}

/* b, a bundle with an identifier, as a candidate known also by stem, its
   file name without .app. */
OUT_OF_LINE static void candidate_bundle(id b, id stem, app_candidates *c)
{
    app_candidate *cand;
    if (![b isKindOfClass:CLASS(NSBundle)]) return;
    cand = candidate_add(c, text_of([b bundleIdentifier], NULL));
    if (!cand) return;
    candidate_name(cand, text_of([b objectForInfoDictionaryKey:@"CFBundleDisplayName"], NULL));
    candidate_name(cand, text_of([b objectForInfoDictionaryKey:@"CFBundleName"], NULL));
    candidate_name(cand, text_of(stem, NULL));
}

/* The entry called f in folder dir, if it is an .app bundle. */
OUT_OF_LINE static void candidate_entry(id dir, id f, app_candidates *c)
{
    if (![dir isKindOfClass:CLASS(NSString)] || ![f isKindOfClass:CLASS(NSString)]) return;
    if (![f hasSuffix:@".app"]) return;
    candidate_bundle([NSBundle bundleWithPath:[dir stringByAppendingPathComponent:f]],
                     [f stringByDeletingPathExtension], c);
}

/* The .app bundles in the folder dir. */
OUT_OF_LINE static void candidates_in(id dir, app_candidates *c)
{
    NSArray *names;
    NSUInteger k, n;
    if (![dir isKindOfClass:CLASS(NSString)]) return;
    names = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:NULL];
    n = items_count(names);
    for (k = 0; k < n; k++) candidate_entry(dir, item_at(names, k), c);
}

/* The .app bundles in home's Applications folder. */
OUT_OF_LINE static void candidates_in_home(id home, app_candidates *c)
{
    if (![home isKindOfClass:CLASS(NSString)]) return;
    candidates_in([home stringByAppendingPathComponent:@"Applications"], c);
}

/* The app LaunchServices knows by the bundle id bid, wherever it is, as a
   candidate. */
OUT_OF_LINE static void candidate_known(id bid, app_candidates *c)
{
    NSString *path;
    if (![bid isKindOfClass:CLASS(NSString)]) return;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    path = [[NSWorkspace sharedWorkspace] absolutePathForAppBundleWithIdentifier:bid];
#pragma clang diagnostic pop
    if (path)
        candidate_bundle([NSBundle bundleWithPath:path], [[path lastPathComponent] stringByDeletingPathExtension], c);
}

/* Adds the app to the matches unless its bundle id is there already. */
static void match_add(cu_app_match **out, size_t *count, const app_candidate *a)
{
    size_t i;
    for (i = 0; i < *count; i++)
        if (strcasecmp((*out)[i].bundle_id, a->bundle_id) == 0) return;
    *out = realloc(*out, (*count + 1) * sizeof **out);
    if (!*out) abort();
    (*out)[*count].bundle_id = xstrdup(a->bundle_id);
    (*out)[*count].display_name = xstrdup(a->nnames ? a->names[0] : a->bundle_id);
    (*count)++;
}

bool cu_resolve_app(const char *name, size_t len, cu_app_match **out, size_t *count, cu_error *err)
{
    @autoreleasepool {
        app_candidates c = { NULL, 0, 0 };
        char *want, *bid, *got;
        size_t wlen, glen, i, k;
        bool by_id = false;
        (void)err;
        *out = NULL;
        *count = 0;
        pump(0.05);   /* runningApplications is run-loop-cached; refresh first */
        id apps = [[NSWorkspace sharedWorkspace] runningApplications];
        NSUInteger j, n = items_count(apps);
        for (j = 0; j < n; j++) candidate_running(item_at(apps, j), &c);
        candidates_in(@"/Applications", &c);
        candidates_in(@"/Applications/Utilities", &c);
        candidates_in_home(NSHomeDirectory(), &c);
        bid = xmalloc(len + 1);
        memcpy(bid, name, len);
        bid[len] = 0;
        /* Not running and not in those folders, a bundle id may still be
           one LaunchServices knows. */
        if (memchr(name, '.', len)) candidate_known(ns_of(name, len), &c);
        for (i = 0; i < c.n; i++)
            if (strlen(c.items[i].bundle_id) == len && strcasecmp(c.items[i].bundle_id, bid) == 0) {
                match_add(out, count, &c.items[i]);
                by_id = true;
                break;
            }
        free(bid);
        if (!by_id) {
            want = lowered(name, len, &wlen);
            for (i = 0; i < c.n; i++)
                for (k = 0; k < c.items[i].nnames; k++) {
                    got = lowered(c.items[i].names[k], strlen(c.items[i].names[k]), &glen);
                    if (same_text(want, wlen, got, glen)) match_add(out, count, &c.items[i]);
                    free(got);
                }
            free(want);
        }
        candidates_free(&c);
        return true;
    }
}

/* Browsers by bundle id, besides whatever handles http and https; trading
   platforms would go here too, but none is known on 10.9. */
static const char *const VIEW_APPS[] = {
    "com.apple.Safari", "org.mozilla.firefox", "org.mozilla.seamonkey", "com.google.Chrome",
    "com.google.Chrome.canary", "org.chromium.Chromium", "com.operasoftware.Opera", "com.vivaldi.Vivaldi",
    "com.brave.Browser", "org.webkit.nightly.WebKit", "org.camino.Camino", "de.icab.iCab",
    "com.omnigroup.OmniWeb5", NULL
};

/* Terminals and IDEs, which can run commands: the family terminals, the
   upstream ones and Apple's, then the IDEs and programmers' editors. */
static const char *const COMMAND_APPS[] = {
    "dev.mavergreen.iterm2.app", "dev.mavergreen.wezterm", "dev.mavergreen.alacritty",
    "com.apple.Terminal", "com.googlecode.iterm2", "com.github.wez.wezterm", "org.alacritty",
    "net.kovidgoyal.kitty", "co.zeit.hyper", "org.x.X11", "org.macosforge.xquartz.X11",
    "com.apple.dt.Xcode", "com.microsoft.VSCode", "com.sublimetext.2", "com.sublimetext.3",
    "com.github.atom", "org.vim.MacVim", "org.gnu.Emacs", "com.barebones.bbedit",
    "com.apple.ScriptEditor2", "com.apple.Automator", "org.eclipse.platform.ide",
    "org.netbeans.ide", NULL
};

/* JetBrains' IDEs share a prefix. */
static const char *const COMMAND_PREFIXES[] = { "com.jetbrains.", NULL };

static bool in_list(const char *bundle_id, const char *const *list)
{
    size_t i;
    for (i = 0; list[i]; i++)
        if (strcasecmp(bundle_id, list[i]) == 0) return true;
    return false;
}

static bool has_prefix(const char *bundle_id, const char *const *list)
{
    size_t i;
    for (i = 0; list[i]; i++)
        if (strncasecmp(bundle_id, list[i], strlen(list[i])) == 0) return true;
    return false;
}

/* Whether LaunchServices knows the app as a handler of the URL scheme. */
static bool handles_scheme(const char *bundle_id, CFStringRef scheme)
{
    CFArrayRef handlers = LSCopyAllHandlersForURLScheme(scheme);
    CFIndex i, n;
    bool found = false;
    char *h;
    if (!handlers) return false;
    n = CFArrayGetCount(handlers);
    for (i = 0; i < n && !found; i++) {
        h = text_of_cf(CFArrayGetValueAtIndex(handlers, i), NULL);
        found = strcasecmp(h, bundle_id) == 0;
        free(h);
    }
    CFRelease(handlers);
    return found;
}

/* A known terminal or IDE is click even when it also claims http, as
   iTerm2 does: its category is what it is. Anything else that handles
   http or https is a browser. */
bool cu_app_tier(const char *bundle_id, cu_tier *tier, unsigned *warnings, cu_error *err)
{
    (void)err;
    *warnings = 0;
    if (in_list(bundle_id, COMMAND_APPS) || has_prefix(bundle_id, COMMAND_PREFIXES)) {
        *tier = CU_TIER_CLICK;
        *warnings = CU_WARN_COMMANDS;
    } else if (in_list(bundle_id, VIEW_APPS) || handles_scheme(bundle_id, CFSTR("http")) ||
               handles_scheme(bundle_id, CFSTR("https"))) {
        *tier = CU_TIER_VIEW;
    } else {
        *tier = CU_TIER_FULL;
        if (strcasecmp(bundle_id, "com.apple.finder") == 0) *warnings = CU_WARN_FILES;
        else if (strcasecmp(bundle_id, "com.apple.systempreferences") == 0) *warnings = CU_WARN_SETTINGS;
    }
    return true;
}

/* ---- The approval panel ------------------------------------------------------
   An NSPanel of this process, non-activating, at the floating level, put on
   screen with orderFrontRegardless so that no app is activated, this one
   included. The activation policy is Accessory while it shows (a
   Prohibited process may not show windows) and Prohibited again after.

   One checkbox per app (its name and tier, its warnings below it) and per
   flag, all checked at first. "Allow for this session" (Return) sends the
   checkboxes; "Deny" (Escape) and the close box send NULL. Whichever comes
   first takes the panel down, then calls done once; a later press, or
   cu_panel_close, finds no done to call. The buttons' actions come from
   AppKit's event loop (cu_run_main_loop) on the main thread, so done never
   runs inside cu_panel_open. */

#define PANEL_WIDTH 460.0
#define PANEL_MARGIN 20.0
#define PANEL_GAP 8.0
#define PANEL_INDENT 20.0
#define PANEL_SCREEN_SHARE 0.8  /* the most of the screen's height the panel takes */
#define PANEL_SCROLLER 16.0     /* room for a vertical scroller */

static void panel_answer(bool allowed);

@interface CUApprovalPanelTarget : NSObject <NSWindowDelegate>
@end

@implementation CUApprovalPanelTarget
- (void)allow:(id)sender
{
    (void)sender;
    panel_answer(true);
}
- (void)deny:(id)sender
{
    (void)sender;
    panel_answer(false);
}
/* The close box denies; the panel is taken down by panel_answer. */
- (BOOL)windowShouldClose:(id)sender
{
    (void)sender;
    panel_answer(false);
    return NO;
}
@end

/* Sets this process's activation policy: false if AppKit refuses. */
OUT_OF_LINE static bool set_policy(NSApplicationActivationPolicy policy)
{
    return [[NSApplication sharedApplication] setActivationPolicy:policy];
}

/* Back to no Dock icon or menu bar once the panel is down. Should AppKit
   refuse, the process keeps the Accessory policy, which only lets it show
   windows; the log says so. */
static void back_to_prohibited(void)
{
    if (!set_policy(NSApplicationActivationPolicyProhibited))
        sys_log("AppKit refused the Prohibited activation policy after the panel");
}

static id g_panel;              /* the open panel, retained; nil when none */
static id g_panel_target;       /* its buttons' target and its delegate, kept */
static id *g_panel_boxes;       /* its checkboxes: the apps', then the flags' */
static size_t g_panel_nboxes;
static cu_panel_done g_panel_done;
static void *g_panel_ctx;

/* Whether a checkbox is checked. */
OUT_OF_LINE static bool box_checked(id b)
{
    if (![b isKindOfClass:CLASS(NSButton)]) return false;
    return [(NSButton *)b state] == NSOnState;
}

/* Takes the panel off screen and forgets it, without calling done. It is
   autoreleased, not released, because a button of it may be in the middle
   of its action. */
OUT_OF_LINE static void panel_take_down(id p)
{
    g_panel = nil;
    g_panel_done = NULL;
    g_panel_ctx = NULL;
    free(g_panel_boxes);
    g_panel_boxes = NULL;
    g_panel_nboxes = 0;
    if ([p isKindOfClass:CLASS(NSPanel)]) {
        [(NSPanel *)p setDelegate:nil];
        [(NSPanel *)p orderOut:nil];
        [(NSPanel *)p autorelease];
    }
    back_to_prohibited();
}

static void panel_answer(bool allowed)
{
    cu_panel_done done = g_panel_done;
    void *ctx = g_panel_ctx;
    bool *allow = NULL;
    size_t i;
    if (!done) return;
    if (allowed) {
        allow = xmalloc(g_panel_nboxes * sizeof *allow);
        for (i = 0; i < g_panel_nboxes; i++) allow[i] = box_checked(g_panel_boxes[i]);
    }
    panel_take_down(g_panel);
    done(allow, ctx);
    free(allow);
}

/* printf as an autoreleased NSString, from UTF-8. */
static NSString *ns_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static NSString *ns_printf(const char *fmt, ...)
{
    va_list ap;
    char *s;
    NSString *ns;
    int n;
    va_start(ap, fmt);
    n = vasprintf(&s, fmt, ap);
    va_end(ap);
    if (n < 0) abort();
    ns = ns_of(s, (size_t)n);
    free(s);
    return ns;
}

/* The height text needs at the width given, wrapped. */
OUT_OF_LINE static CGFloat cell_height(id cell, CGFloat width)
{
    if (![cell isKindOfClass:CLASS(NSCell)]) return 17.0;
    return ceil([(NSCell *)cell cellSizeForBounds:NSMakeRect(0, 0, width, 10000.0)].height);
}

/* A wrapped, read-only label, autoreleased, and its height. */
OUT_OF_LINE static id new_label(NSString *text, NSFont *font, CGFloat width, CGFloat *height)
{
    id f = [NSTextField alloc];
    if (![f isKindOfClass:CLASS(NSTextField)]) return nil;
    f = [(NSTextField *)f initWithFrame:NSMakeRect(0, 0, width, 17.0)];
    if (![f isKindOfClass:CLASS(NSTextField)]) return nil;
    [(NSTextField *)f autorelease];
    [(NSTextField *)f setStringValue:text];
    [(NSTextField *)f setFont:font];
    [(NSTextField *)f setBezeled:NO];
    [(NSTextField *)f setDrawsBackground:NO];
    [(NSTextField *)f setEditable:NO];
    [(NSTextField *)f setSelectable:NO];
    *height = cell_height([(NSTextField *)f cell], width);
    return f;
}

/* A button, autoreleased: a checked checkbox, or a push button sending
   action to the panel's target. */
OUT_OF_LINE static id new_button(NSString *title, SEL action, NSString *key, CGFloat width)
{
    id b = [NSButton alloc];
    if (![b isKindOfClass:CLASS(NSButton)]) return nil;
    b = [(NSButton *)b initWithFrame:NSMakeRect(0, 0, width, action ? 32.0 : 18.0)];
    if (![b isKindOfClass:CLASS(NSButton)]) return nil;
    [(NSButton *)b autorelease];
    [(NSButton *)b setTitle:title];
    if (action) {
        [(NSButton *)b setButtonType:NSMomentaryPushInButton];
        [(NSButton *)b setBezelStyle:NSRoundedBezelStyle];
        [(NSButton *)b setKeyEquivalent:key];
        [(NSButton *)b setTarget:g_panel_target];
        [(NSButton *)b setAction:action];
    } else {
        [(NSButton *)b setButtonType:NSSwitchButton];
        [(NSButton *)b setState:NSOnState];
    }
    return b;
}

/* Puts v into view at the frame given. */
OUT_OF_LINE static void place(id v, id view, NSRect frame)
{
    if (![v isKindOfClass:CLASS(NSView)] || ![view isKindOfClass:CLASS(NSView)]) return;
    [(NSView *)v setFrame:frame];
    [(NSView *)view addSubview:(NSView *)v];
}

static const char *tier_words(cu_tier tier)
{
    if (tier == CU_TIER_VIEW) return "view only";
    if (tier == CU_TIER_CLICK) return "click only";
    return "full access";
}

/* A plain view, autoreleased, of the size given; nil if AppKit gives back
   something else. */
OUT_OF_LINE static id new_view(CGFloat width, CGFloat height)
{
    id v = [NSView alloc];
    if (![v isKindOfClass:CLASS(NSView)]) return nil;
    v = [(NSView *)v initWithFrame:NSMakeRect(0, 0, width, height)];
    if (![v isKindOfClass:CLASS(NSView)]) return nil;
    [(NSView *)v autorelease];
    return v;
}

/* The usable height of the main screen (below the menu bar, above the
   Dock), in points, or 600 without one. */
OUT_OF_LINE static CGFloat screen_height(void)
{
    id screen = [NSScreen mainScreen];
    if (![screen isKindOfClass:CLASS(NSScreen)]) return 600.0;
    return [(NSScreen *)screen visibleFrame].size.height;
}

/* Scrolls clip's document to its top. */
OUT_OF_LINE static void scroll_to_top(id clip, CGFloat doc_height, CGFloat shown)
{
    if (![clip isKindOfClass:CLASS(NSClipView)]) return;
    [(NSClipView *)clip scrollToPoint:NSMakePoint(0, doc_height - shown)];
}

/* Puts doc into view at the frame given, inside a scroll view with a
   vertical scroller, scrolled to doc's top. False if AppKit gives back
   something else. */
OUT_OF_LINE static bool place_scrolling(id doc, id view, NSRect frame)
{
    id sv = [NSScrollView alloc];
    if (![doc isKindOfClass:CLASS(NSView)] || ![sv isKindOfClass:CLASS(NSScrollView)]) return false;
    sv = [(NSScrollView *)sv initWithFrame:frame];
    if (![sv isKindOfClass:CLASS(NSScrollView)]) return false;
    [(NSScrollView *)sv autorelease];
    [(NSScrollView *)sv setHasVerticalScroller:YES];
    [(NSScrollView *)sv setDrawsBackground:NO];
    [(NSScrollView *)sv setBorderType:NSNoBorder];
    [(NSScrollView *)sv setDocumentView:(NSView *)doc];
    scroll_to_top([(NSScrollView *)sv contentView], [(NSView *)doc frame].size.height, frame.size.height);
    [(NSScrollView *)sv reflectScrolledClipView:[(NSScrollView *)sv contentView]];
    place(sv, view, frame);
    return true;
}

/* The panel's rows, top to bottom, before they are placed. */
typedef struct {
    id view;
    CGFloat height, indent, gap;   /* gap: the space above it */
} panel_row;

typedef struct {
    panel_row *rows;   /* room for every row: see new_panel */
    size_t n;
    bool missing;      /* AppKit failed to make one */
} panel_rows;

static void add_row(panel_rows *r, id view, CGFloat height, CGFloat indent, CGFloat gap)
{
    if (!view) {
        r->missing = true;
        return;
    }
    r->rows[r->n].view = view;
    r->rows[r->n].height = height;
    r->rows[r->n].indent = indent;
    r->rows[r->n].gap = r->n ? gap : 0;
    r->n++;
}

/* A panel, retained, around content (of the size given), floating,
   non-activating and centred; nil if AppKit gives back something else. */
OUT_OF_LINE static id alloc_panel(CGFloat width, CGFloat height, NSView *content)
{
    id p = [NSPanel alloc];
    if (![p isKindOfClass:CLASS(NSPanel)]) return nil;
    p = [(NSPanel *)p initWithContentRect:NSMakeRect(0, 0, width, height)
                                styleMask:NSTitledWindowMask | NSClosableWindowMask | NSNonactivatingPanelMask
                                  backing:NSBackingStoreBuffered
                                    defer:NO];
    if (![p isKindOfClass:CLASS(NSPanel)]) return nil;
    [(NSPanel *)p setTitle:@"Approve apps for this session"];
    [(NSPanel *)p setContentView:content];
    [(NSPanel *)p setReleasedWhenClosed:NO];
    [(NSPanel *)p setHidesOnDeactivate:NO];
    [(NSPanel *)p setFloatingPanel:YES];
    [(NSPanel *)p setLevel:NSFloatingWindowLevel];
    /* On every space, and over an app in full screen (10.7+), so that the
       person sees it wherever they are. */
    [(NSPanel *)p setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces |
                                        NSWindowCollectionBehaviorFullScreenAuxiliary];
    [(NSPanel *)p setDelegate:g_panel_target];
    [(NSPanel *)p center];
    return p;
}

/* Puts the panel on screen without activating any app. */
OUT_OF_LINE static void show_panel(id p)
{
    if ([p isKindOfClass:CLASS(NSPanel)]) [(NSPanel *)p orderFrontRegardless];
}

/* A new panel, retained, holding ask's rows and buttons, its checkboxes
   in g_panel_boxes; nil if AppKit gives back something else. */
static id new_panel(const cu_ask *ask)
{
    static const char *const warning[] = {
        "can run commands on your computer",
        "can open, change, or delete any file, and run apps and scripts",
        "can change system settings",
    };
    NSFont *body = [NSFont systemFontOfSize:[NSFont systemFontSize]];
    NSFont *bold = [NSFont boldSystemFontOfSize:[NSFont systemFontSize]];
    NSFont *small = [NSFont systemFontOfSize:[NSFont smallSystemFontSize]];
    CGFloat inner = PANEL_WIDTH - 2 * PANEL_MARGIN, h, rows_height, buttons, shown, y;
    panel_rows rows, *r = &rows;
    id content, doc, box, allow, deny;
    size_t i, k;

    /* the heading, the reason, each app and its three warnings at most,
       each flag, and the hidden apps */
    r->rows = xmalloc((3 + 4 * ask->napps + ask->nflags) * sizeof *r->rows);
    r->n = 0;
    r->missing = false;
    g_panel_nboxes = 0;
    g_panel_boxes = xmalloc((ask->napps + ask->nflags) * sizeof *g_panel_boxes);
    if (ask->napps)
        add_row(r, new_label(ns_printf("%s asks to use %s on this Mac for this session:", ask->client,
                                       ask->napps == 1 ? "this app" : "these apps"), bold, inner, &h),
                h, 0, 0);
    else
        add_row(r, new_label(ns_printf("%s asks for more on this Mac for this session:", ask->client), bold, inner, &h),
                h, 0, 0);
    if (ask->reason && *ask->reason)
        add_row(r, new_label(ns_printf("Why: %s", ask->reason), body, inner, &h), h, 0, PANEL_GAP);
    for (i = 0; i < ask->napps; i++) {
        box = new_button(ns_printf("%s (%s)", ask->apps[i].name, tier_words(ask->apps[i].tier)), NULL, nil, inner);
        add_row(r, box, 18.0, 0, PANEL_GAP + (i == 0 ? 4.0 : 0));
        g_panel_boxes[g_panel_nboxes++] = box;
        for (k = 0; k < 3; k++)
            if (ask->apps[i].warnings & (1u << k))
                add_row(r, new_label(ns_printf("Warning: %s %s.", ask->apps[i].name, warning[k]), small,
                                     inner - PANEL_INDENT, &h),
                        h, PANEL_INDENT, 2.0);
    }
    for (i = 0; i < ask->nflags; i++) {
        box = new_button(ns_printf("%s", ask->flag_titles[i]), NULL, nil, inner);
        add_row(r, box, 18.0, 0, PANEL_GAP + (i == 0 && !ask->napps ? 4.0 : 0));
        g_panel_boxes[g_panel_nboxes++] = box;
    }
    if (ask->hide_count)
        add_row(r, new_label(ns_printf("%lu other app%s will be hidden while %s works.", (unsigned long)ask->hide_count,
                                       ask->hide_count == 1 ? "" : "s", ask->client), body, inner, &h),
                h, 0, PANEL_GAP + 4.0);
    allow = new_button(@"Allow for this session", @selector(allow:), @"\r", 180.0);
    deny = new_button(@"Deny", @selector(deny:), @"\033", 96.0);
    if (!allow || !deny || r->missing) {
        free(r->rows);
        return nil;
    }

    /* The rows go in a view of their own (doc), above the buttons; when
       they would make the panel taller than PANEL_SCREEN_SHARE of the
       screen, that view scrolls, so the buttons always show. */
    rows_height = PANEL_MARGIN;
    for (i = 0; i < r->n; i++) rows_height += r->rows[i].gap + r->rows[i].height;
    buttons = 16.0 + 32.0 + PANEL_MARGIN - 6.0;
    shown = floor(screen_height() * PANEL_SCREEN_SHARE) - buttons;
    if (shown < 120.0) shown = 120.0;
    if (shown > rows_height) shown = rows_height;
    doc = new_view(PANEL_WIDTH - (shown < rows_height ? PANEL_SCROLLER : 0), rows_height);
    content = new_view(PANEL_WIDTH, shown + buttons);
    if (!doc || !content) {
        free(r->rows);
        return nil;
    }
    y = rows_height;
    for (i = 0; i < r->n; i++) {
        y -= r->rows[i].gap + r->rows[i].height;
        place(r->rows[i].view, doc,
              NSMakeRect(PANEL_MARGIN + r->rows[i].indent, y, inner - r->rows[i].indent, r->rows[i].height));
    }
    free(r->rows);
    if (shown < rows_height) {
        if (!place_scrolling(doc, content, NSMakeRect(0, buttons, PANEL_WIDTH, shown))) return nil;
    } else {
        place(doc, content, NSMakeRect(0, buttons, PANEL_WIDTH, rows_height));
    }
    place(allow, content, NSMakeRect(PANEL_WIDTH - PANEL_MARGIN + 6.0 - 180.0, PANEL_MARGIN - 6.0, 180.0, 32.0));
    place(deny, content, NSMakeRect(PANEL_WIDTH - PANEL_MARGIN + 6.0 - 180.0 - 96.0, PANEL_MARGIN - 6.0, 96.0, 32.0));

    return alloc_panel(PANEL_WIDTH, shown + buttons, (NSView *)content);
}

bool cu_panel_open(const cu_ask *ask, cu_panel_done done, void *ctx, cu_error *err)
{
    @autoreleasepool {
        CFDictionaryRef session = CGSessionCopyCurrentDictionary();
        id target, p;
        if (!session) {
            cu_error_set(err, "there is no window server session to show the panel in");
            return false;
        }
        CFRelease(session);
        if (g_panel) {
            cu_error_set(err, "a panel is already open");
            return false;
        }
        if (!g_panel_target) {
            target = [CUApprovalPanelTarget alloc];
            if (![target isKindOfClass:CLASS(CUApprovalPanelTarget)]) target = nil;
            else target = [(CUApprovalPanelTarget *)target init];
            if (![target isKindOfClass:CLASS(CUApprovalPanelTarget)]) {
                cu_error_set(err, "the panel could not be made");
                return false;
            }
            g_panel_target = target;
        }
        if (!set_policy(NSApplicationActivationPolicyAccessory)) {
            cu_error_set(err, "this process may not show a window");
            return false;
        }
        p = new_panel(ask);
        if (![p isKindOfClass:CLASS(NSPanel)]) {
            free(g_panel_boxes);
            g_panel_boxes = NULL;
            g_panel_nboxes = 0;
            back_to_prohibited();
            cu_error_set(err, "the panel could not be made");
            return false;
        }
        show_panel(p);
        g_panel = p;
        g_panel_done = done;
        g_panel_ctx = ctx;
        return true;
    }
}

void cu_panel_close(void)
{
    @autoreleasepool {
        if (g_panel) panel_take_down(g_panel);
    }
}

/* ---- Clipboard and waiting -------------------------------------------------- */

bool cu_read_clipboard(char **text, size_t *len, cu_error *err)
{
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        (void)err;
        *text = text_of([pb stringForType:NSPasteboardTypeString], len);
        return true;
    }
}

bool cu_write_clipboard(const char *text, size_t len, cu_error *err)
{
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        (void)err;
        [pb clearContents];
        [pb setString:ns_of(text, len) forType:NSPasteboardTypeString];
        return true;
    }
}

bool cu_wait(int64_t ms, cu_error *err)
{
    @autoreleasepool {
        sys_sleep((double)(ms > 0 ? ms : 0) / 1000.0);
        return !stopped(err);
    }
}
