/* The port of cu_actions.py: the real backend.h, in Objective-C with manual
   reference counting (-fno-objc-arc). Each function makes the same AppKit,
   Quartz and Foundation calls that cu_actions makes through PyObjC, and
   raises what Python raises, by type name and str() text. Every entry point
   runs inside its own autorelease pool. Sleeps go through sys_sleep, so a
   stop signal still unhides the host promptly.

   Written for the compat guard's strict Objective-C analyzer, which must
   know every receiver's class: a value whose class the binary does not show
   (an argument, a collection element, the id that +alloc, -init... or
   +imageRepWithData: is declared to return) is first checked with
   isKindOfClass:, which the analyzer reads as a downcast when the value is a
   send's result or a function's argument; so a collection element is handed
   to a helper first. Strings are split and stripped in C on their UTF-16
   units. Python's values always pass those checks.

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
     then cannot measure. objc_of is an if chain for that reason; the
     remaining switches are small enough to compile to branches.
   - A value from two sources (a merge) is never sent to: each path sends to
     its own value.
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
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <objc/runtime.h>

#include "../b64.h"
#include "../backend.h"
#include "../sys.h"
#include "../sys_posix.h"
#include "cu_logic.h"

/* helper: the class named NAME, looked up by objc_getClass("NAME"), the
   form of class operand the analyzer reads an isKindOfClass: downcast from */
#define CLASS(name) ((Class)objc_getClass(#name))

/* helper: keeps a function out of line, so that its object argument stays an
   argument (inlined into a loop, it is an element the analyzer cannot
   follow) */
#define OUT_OF_LINE __attribute__((noinline))

static char *g_host_bundle;   /* HOST_BUNDLE; NULL for None */
static int g_initialized;

/* ---- Python values and NSStrings ------------------------------------------ */

/* helper: a unicode jv as the NSString PyObjC passes for it */
static NSString *ns_of(const jv *s)
{
    if (jv_str_len(s) == 0) return @"";
    return [NSString stringWithCharacters:(const unichar *)jv_str_units(s) length:jv_str_len(s)];
}

/* helper: an NSString's UTF-16 units as a jv */
OUT_OF_LINE static jv *jv_of_ns(id s)
{
    NSUInteger n;
    if (![s isKindOfClass:CLASS(NSString)]) return jv_str_u16(NULL, 0);
    n = [s length];
    uint16_t *buf = malloc(n * sizeof *buf + 1);
    jv *v;
    if (!buf) abort();
    [s getCharacters:(unichar *)buf range:NSMakeRange(0, n)];
    v = jv_str_u16(buf, n);
    free(buf);
    return v;
}

/* port: cu_actions._txt (None is u"", anything else unicode(x)) */
OUT_OF_LINE static jv *txt(id x)
{
    NSString *d;
    if (x == nil || x == [NSNull null]) return jv_str_u16(NULL, 0);
    if ([x isKindOfClass:CLASS(NSString)]) {
        NSUInteger n = [x length];
        uint16_t *buf = malloc(n * sizeof *buf + 1);
        jv *v;
        if (!buf) abort();
        [x getCharacters:(unichar *)buf range:NSMakeRange(0, n)];
        v = jv_str_u16(buf, n);
        free(buf);
        return v;
    }
    d = [x description];
    return jv_of_ns(d);
}

/* helper: the truth of x, where x is an NSString or nil (PyObjC's truth
   value of an NSString is its length) */
OUT_OF_LINE static int str_truthy(id x)
{
    if (x == nil || x == [NSNull null]) return 0;
    if ([x isKindOfClass:CLASS(NSString)]) return [x length] != 0;
    return 1;
}

/* helper: _txt(x or u"") == str in Python 2, which ASCII-decodes the byte
   string and is False (with a UnicodeWarning) when it is not ASCII */
static int ns_eq_bytes(id x, const char *b)
{
    jv *u = txt(str_truthy(x) ? x : nil);
    size_t n = strlen(b), i;
    int eq = jv_str_len(u) == n;
    for (i = 0; eq && i < n; i++)
        eq = (unsigned char)b[i] < 0x80 && jv_str_units(u)[i] == (unsigned char)b[i];
    jv_unref(u);
    return eq;
}

/* helper: unicode.lower() of a jv (NSString's lowercasing; PARITY.md lists
   where it differs from Python 2.7's) */
static jv *lower(const jv *s)
{
    NSString *ns = [NSString stringWithCharacters:(const unichar *)jv_str_units(s) length:jv_str_len(s)];
    NSString *l = [ns lowercaseString];
    NSUInteger n = [l length];
    uint16_t *buf = malloc(n * sizeof *buf + 1);
    jv *v;
    if (!buf) abort();
    [l getCharacters:(unichar *)buf range:NSMakeRange(0, n)];
    v = jv_str_u16(buf, n);
    free(buf);
    return v;
}

/* helper: whether two unicode jvs are equal */
static int jv_str_same(const jv *a, const jv *b)
{
    return jv_str_len(a) == jv_str_len(b) &&
           (jv_str_len(a) == 0 || memcmp(jv_str_units(a), jv_str_units(b), jv_str_len(a) * sizeof(uint16_t)) == 0);
}

/* helper: a Python 2 byte string (HOST_BUNDLE) as a jv; bytes that are not
   UTF-8 become U+DC80..U+DCFF, the raw-byte convention of tests/protocol */
static jv *jv_of_bytes(const char *b)
{
    jv *v = jv_str_utf8(b);
    size_t n = strlen(b), i;
    uint16_t *u;
    if (v) return v;
    u = malloc(n * sizeof *u + 1);
    if (!u) abort();
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)b[i];
        u[i] = c < 0x80 ? c : (uint16_t)(0xdc00 | c);
    }
    v = jv_str_u16(u, n);
    free(u);
    return v;
}

/* helper: "{0}".format(x) of a number, as str() gives it */
static char *py_str_num(const jv *v)
{
    char buf[48];
    double x;
    switch (jv_kind_of(v)) {
    case JV_FLOAT:
        x = jv_float_val(v);
        if (isnan(x)) return strdup("nan");
        if (isinf(x)) return strdup(x > 0 ? "inf" : "-inf");
        snprintf(buf, sizeof buf, "%.12g", x);
        if (!strpbrk(buf, ".e")) strcat(buf, ".0");
        return strdup(buf);
    case JV_LONG:
        return strdup(jv_long_text(v));
    case JV_STR:
        return jv_str_to_utf8(v);
    default:
        return py_repr(v);
    }
}

/* helper: int(x) of a float, as Python truncates it (NaN and infinity raise;
   a long beyond int64 is clamped, which every caller clamps further) */
static int int_of(double x, long long *out, cu_exc *e)
{
    if (isnan(x)) {
        cu_raise(e, "ValueError", "cannot convert float NaN to integer");
        return 0;
    }
    if (isinf(x)) {
        cu_raise(e, "OverflowError", "cannot convert float infinity to integer");
        return 0;
    }
    x = trunc(x);
    if (x >= 9223372036854775807.0) *out = LLONG_MAX;
    else if (x <= -9223372036854775808.0) *out = LLONG_MIN;
    else *out = (long long)x;
    return 1;
}

/* helper: x // y for y > 0 */
static long long floordiv(long long x, long long y)
{
    long long q = x / y;
    if ((x % y != 0) && ((x < 0) != (y < 0))) q--;
    return q;
}

/* helper: PyObjC's conversion of a display id to CGDirectDisplayID
   (unsigned int), with its ValueError texts */
static int display_of(const jv *did, CGDirectDisplayID *out, cu_exc *e)
{
    long long v;
    switch (jv_kind_of(did)) {
    case JV_BOOL:
    case JV_INT:
        v = jv_int_val(did);
        if (v < 0 || v > 4294967295LL) {
            cu_raise(e, "ValueError",
                     "depythonifying 'unsigned int', got '%s' of wrong magnitude (max 4294967295, value %llu)",
                     py_type_name(did), (unsigned long long)v);
            return 0;
        }
        *out = (CGDirectDisplayID)v;
        return 1;
    case JV_LONG:
        cu_raise(e, "ValueError",
                 "depythonifying 'unsigned int', got 'long' of wrong magnitude (max 4294967295, value 18446744073709551615)");
        return 0;
    case JV_FLOAT:
        if (!int_of(jv_float_val(did), &v, e)) return 0;
        *out = (CGDirectDisplayID)(unsigned long long)v;
        return 1;
    default:
        cu_raise(e, "ValueError", "depythonifying 'unsigned int', got '%s'", py_type_name(did));
        return 0;
    }
}

/* ---- Import side effects ---------------------------------------------------- */

/* port: cu_actions._TERM_BUNDLE_BY_PROGRAM and detect_host_bundle */
static const char *detect_host_bundle(void)
{
    static const char *const by_program[][2] = {
        { "Apple_Terminal", "com.apple.Terminal" },
        { "iTerm.app", "com.googlecode.iterm2" },
        { "ghostty", "com.mitchellh.ghostty" },
        { "kitty", "net.kovidgoyal.kitty" },
        { "WarpTerminal", "dev.warp.Warp-Stable" },
        { "vscode", "com.microsoft.VSCode" },
    };
    const char *bid = getenv("__CFBundleIdentifier");
    const char *program = getenv("TERM_PROGRAM");
    size_t i;
    if (bid && *bid) return bid;
    if (!program) program = "";
    for (i = 0; i < sizeof by_program / sizeof by_program[0]; i++)
        if (strcmp(program, by_program[i][0]) == 0) return by_program[i][1];
    return NULL;
}

/* port: cu_actions (module level: _NSApp, its activation policy, HOST_BUNDLE) */
void cu_backend_init(void)
{
    @autoreleasepool {
        const char *host;
        if (g_initialized) return;
        g_initialized = 1;
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyProhibited];
        host = detect_host_bundle();
        g_host_bundle = host ? strdup(host) : NULL;
    }
}

/* port: cu_actions.HOST_BUNDLE */
const char *cu_host_bundle(void)
{
    @autoreleasepool {
        return g_host_bundle;
    }
}

/* port: cu_actions._pump */
static void pump(double seconds)
{
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

/* ---- Displays --------------------------------------------------------------- */

typedef struct {
    CGDirectDisplayID id;
    int is_main;
    long long ox, oy, w, h, pw, ph;
} display_info;

/* port: cu_actions.list_displays (the values, before they become a dict) */
static uint32_t displays(display_info out[16])
{
    CGDirectDisplayID ids[16];
    uint32_t count = 0, i;
    CGDirectDisplayID main_id;
    CGGetActiveDisplayList(16, ids, &count);
    main_id = CGMainDisplayID();
    for (i = 0; i < count; i++) {
        CGRect b = CGDisplayBounds(ids[i]);
        out[i].id = ids[i];
        out[i].is_main = ids[i] == main_id;
        out[i].ox = (long long)b.origin.x;
        out[i].oy = (long long)b.origin.y;
        out[i].w = (long long)b.size.width;
        out[i].h = (long long)b.size.height;
        out[i].pw = (long long)CGDisplayPixelsWide(ids[i]);
        out[i].ph = (long long)CGDisplayPixelsHigh(ids[i]);
    }
    return count;
}

/* port: cu_actions.list_displays */
jv *cu_list_displays(cu_exc *e)
{
    @autoreleasepool {
        display_info d[16];
        uint32_t n, i;
        jv *out = jv_arr();
        (void)e;
        n = displays(d);
        for (i = 0; i < n; i++) {
            jv *o = jv_obj();
            jv_obj_set(o, "displayId", jv_int(d[i].id));
            jv_obj_set(o, "isMain", jv_bool(d[i].is_main));
            jv_obj_set(o, "originX", jv_int(d[i].ox));
            jv_obj_set(o, "originY", jv_int(d[i].oy));
            jv_obj_set(o, "width", jv_int(d[i].w));
            jv_obj_set(o, "height", jv_int(d[i].h));
            jv_obj_set(o, "pixelsWide", jv_int(d[i].pw));
            jv_obj_set(o, "pixelsHigh", jv_int(d[i].ph));
            jv_arr_push(out, o);
        }
        return out;
    }
}

/* ---- Screenshot ------------------------------------------------------------- */

/* helper: rep.representationUsingType_properties_(NSJPEGFileType,
   {NSImageCompressionFactor: float(q)}), then bytes(data) and
   base64.b64encode(...).decode("ascii"). bytes(None) is the string "None"
   in Python 2. A nil rep raises AttributeError; NULL with the exception set. */
OUT_OF_LINE static jv *jpeg_b64(id rep, double quality, cu_exc *e)
{
    NSDictionary *props = [NSDictionary dictionaryWithObject:[NSNumber numberWithDouble:quality]
                                                      forKey:NSImageCompressionFactor];
    char *s = NULL;
    jv *v;
    if (!rep) {
        cu_raise(e, "AttributeError", "'NoneType' object has no attribute 'representationUsingType_properties_'");
        return NULL;
    }
    if ([rep isKindOfClass:CLASS(NSBitmapImageRep)]) {
        NSData *data = [(NSBitmapImageRep *)rep representationUsingType:NSJPEGFileType properties:props];
        if ([data isKindOfClass:CLASS(NSData)]) s = b64_encode((const unsigned char *)[data bytes], [data length]);
    }
    if (!s) s = b64_encode((const unsigned char *)"None", 4);
    v = jv_str_utf8(s);
    free(s);
    return v;
}

/* helper: NSBitmapImageRep.alloc().initWithCGImage_(img), autoreleased; nil
   if AppKit gives back something else */
static id rep_of_image(CGImageRef img)
{
    id rep = [NSBitmapImageRep alloc];
    if (![rep isKindOfClass:CLASS(NSBitmapImageRep)]) return nil;
    rep = [(NSBitmapImageRep *)rep initWithCGImage:img];
    return [rep autorelease];
}

/* helper: draw rep's src rect into dst in a new NSImage of the given size
   (NSImage.alloc().initWithSize_, lockFocus, drawInRect_fromRect_operation_
   fraction_respectFlipped_hints_, unlockFocus), and return
   NSBitmapImageRep.imageRepWithData_(image.TIFFRepresentation()) */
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

/* port: cu_actions.screenshot */
jv *cu_screenshot(const jv *display_id, double jpeg_quality, int max_dim, cu_exc *e)
{
    @autoreleasepool {
        CGDirectDisplayID did;
        CGImageRef img;
        long long w, h, out_w, out_h;
        CGRect bounds;
        jv *r, *b64;
        char *shown = NULL;
        if (!display_id || jv_kind_of(display_id) == JV_NULL) {
            did = CGMainDisplayID();
        } else {
            if (!display_of(display_id, &did, e)) return NULL;
            shown = py_str_num(display_id);
        }
        img = CGDisplayCreateImage(did);
        if (!img) {
            if (shown) cu_raise(e, "RuntimeError", "CGDisplayCreateImage failed for display %s", shown);
            else cu_raise(e, "RuntimeError", "CGDisplayCreateImage failed for display %u", (unsigned)did);
            free(shown);
            return NULL;
        }
        free(shown);
        r = jv_obj();
        id rep = rep_of_image(img);
        CGImageRelease(img);
        w = (long long)CGDisplayPixelsWide(did);
        h = (long long)CGDisplayPixelsHigh(did);
        out_w = w;
        out_h = h;
        if (max_dim && (w > h ? w : h) > max_dim) {
            double scale = max_dim / (double)(w > h ? w : h);
            out_w = (long long)(w * scale);
            out_h = (long long)(h * scale);
            rep = redrawn(rep, NSMakeSize(out_w, out_h), NSMakeRect(0, 0, out_w, out_h), NSMakeRect(0, 0, w, h));
        }
        b64 = jpeg_b64(rep, jpeg_quality, e);
        if (!b64) {
            jv_unref(r);
            return NULL;
        }
        jv_obj_set(r, "base64", b64);
        bounds = CGDisplayBounds(did);
        jv_obj_set(r, "width", jv_int(out_w));
        jv_obj_set(r, "height", jv_int(out_h));
        jv_obj_set(r, "displayId", jv_int(did));
        jv_obj_set(r, "originX", jv_int((long long)bounds.origin.x));
        jv_obj_set(r, "originY", jv_int((long long)bounds.origin.y));
        jv_obj_set(r, "displayWidth", jv_int(w));
        jv_obj_set(r, "displayHeight", jv_int(h));
        return r;
    }
}

/* helper: max(lo, min(int(v), hi)) of zoom_region's clamps */
static int clamp_int(double v, long long lo, long long hi, long long *out, cu_exc *e)
{
    long long t;
    if (!int_of(v, &t, e)) return 0;
    t = t < hi ? t : hi;
    *out = t > lo ? t : lo;
    return 1;
}

/* port: cu_actions.zoom_region (jpeg_quality=0.85) */
jv *cu_zoom_region(const jv *display_id, double x, double y, double w, double h, cu_exc *e)
{
    @autoreleasepool {
        CGDirectDisplayID did;
        CGImageRef img;
        long long full_w, full_h, rx, ry, rw, rh;
        jv *r, *region, *b64;
        char *shown;
        if (!display_of(display_id, &did, e)) return NULL;
        img = CGDisplayCreateImage(did);
        if (!img) {
            shown = py_str_num(display_id);
            cu_raise(e, "RuntimeError", "CGDisplayCreateImage failed for display %s", shown);
            free(shown);
            return NULL;
        }
        r = jv_obj();
        id rep = rep_of_image(img), out_rep;
        CGImageRelease(img);
        full_w = (long long)CGDisplayPixelsWide(did);
        full_h = (long long)CGDisplayPixelsHigh(did);
        if (!clamp_int(x, 0, full_w - 1, &rx, e) || !clamp_int(y, 0, full_h - 1, &ry, e) ||
            !clamp_int(w, 1, full_w - rx, &rw, e) || !clamp_int(h, 1, full_h - ry, &rh, e)) {
            jv_unref(r);
            return NULL;
        }
        out_rep = redrawn(rep, NSMakeSize(rw, rh), NSMakeRect(0, 0, rw, rh), NSMakeRect(rx, full_h - ry - rh, rw, rh));
        b64 = jpeg_b64(out_rep, 0.85, e);
        if (!b64) {
            jv_unref(r);
            return NULL;
        }
        jv_obj_set(r, "base64", b64);
        jv_obj_set(r, "width", jv_int(rw));
        jv_obj_set(r, "height", jv_int(rh));
        jv_obj_set(r, "displayId", jv_int(did));
        region = jv_arr();
        jv_arr_push(region, jv_int(rx));
        jv_arr_push(region, jv_int(ry));
        jv_arr_push(region, jv_int(rw));
        jv_arr_push(region, jv_int(rh));
        jv_obj_set(r, "regionScreen", region);
        return r;
    }
}

/* port: cu_actions.write_jpeg_to_disk */
jv *cu_write_jpeg_to_disk(const char *b64, cu_exc *e)
{
    @autoreleasepool {
        char path[] = "/tmp/cu-mavericks-XXXXXX.jpg";
        unsigned char *raw;
        size_t n = 0;
        int fd = mkstemps(path, 4);
        if (fd < 0) {
            cu_raise(e, "OSError", "[Errno %d] %s: '%s'", errno, strerror(errno), path);
            return NULL;
        }
        raw = b64_decode(b64, strlen(b64), &n);
        if (!raw) {
            close(fd);
            cu_raise(e, "TypeError", "Incorrect padding");
            return NULL;
        }
        if (write(fd, raw, n) < 0) {
            int err = errno;
            free(raw);
            close(fd);
            cu_raise(e, "OSError", "[Errno %d] %s", err, strerror(err));
            return NULL;
        }
        free(raw);
        close(fd);
        return jv_str_utf8(path);
    }
}

/* ---- Mouse ------------------------------------------------------------------ */

/* port: cu_actions.cursor_position (the point, before it becomes a dict) */
static void cursor_point(long long *x, long long *y)
{
    CGEventRef ev = CGEventCreate(NULL);
    CGPoint p = CGEventGetLocation(ev);
    if (ev) CFRelease(ev);
    *x = (long long)p.x;
    *y = (long long)p.y;
}

/* port: cu_actions.cursor_position */
jv *cu_cursor_position(cu_exc *e)
{
    @autoreleasepool {
        long long x, y;
        jv *r = jv_obj();
        (void)e;
        cursor_point(&x, &y);
        jv_obj_set(r, "x", jv_int(x));
        jv_obj_set(r, "y", jv_int(y));
        return r;
    }
}

/* port: cu_actions._post_mouse */
static void post_mouse(CGEventType kind, double x, double y, CGMouseButton button, long long click_count,
                       unsigned long long flags)
{
    CGEventRef ev = CGEventCreateMouseEvent(NULL, kind, CGPointMake(x, y), button);
    /* WebKit and many AppKit controls treat clickState=0 as "not really a
       click"; mouse-down/up always carry >= 1, moves don't carry the field. */
    if (kind != kCGEventMouseMoved)
        CGEventSetIntegerValueField(ev, kCGMouseEventClickState, click_count > 1 ? click_count : 1);
    if (flags) CGEventSetFlags(ev, (CGEventFlags)flags);
    CGEventPost(kCGHIDEventTap, ev);
    if (ev) CFRelease(ev);
}

/* port: cu_actions.mouse_move */
void cu_mouse_move(double x, double y, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        post_mouse(kCGEventMouseMoved, x, y, kCGMouseButtonLeft, 1, 0);
    }
}

/* port: cu_actions._click */
static void click(const char *button, double x, double y, int click_count, unsigned long long flags)
{
    CGEventType down, up;
    CGMouseButton btn;
    int i;
    if (strcmp(button, "left") == 0) {
        down = kCGEventLeftMouseDown; up = kCGEventLeftMouseUp; btn = kCGMouseButtonLeft;
    } else if (strcmp(button, "right") == 0) {
        down = kCGEventRightMouseDown; up = kCGEventRightMouseUp; btn = kCGMouseButtonRight;
    } else {
        down = kCGEventOtherMouseDown; up = kCGEventOtherMouseUp; btn = kCGMouseButtonCenter;
    }
    for (i = 1; i < click_count + 1; i++) {
        post_mouse(down, x, y, btn, i, flags);
        post_mouse(up, x, y, btn, i, flags);
    }
}

/* port: cu_actions.left_click */
void cu_left_click(double x, double y, unsigned long long flags, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        click("left", x, y, 1, flags);
    }
}

/* port: cu_actions.right_click */
void cu_right_click(double x, double y, unsigned long long flags, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        click("right", x, y, 1, flags);
    }
}

/* port: cu_actions.middle_click */
void cu_middle_click(double x, double y, unsigned long long flags, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        click("middle", x, y, 1, flags);
    }
}

/* port: cu_actions.double_click */
void cu_double_click(double x, double y, unsigned long long flags, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        click("left", x, y, 2, flags);
    }
}

/* port: cu_actions.triple_click */
void cu_triple_click(double x, double y, unsigned long long flags, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        click("left", x, y, 3, flags);
    }
}

/* port: cu_actions.left_mouse_down */
void cu_left_mouse_down(cu_exc *e)
{
    @autoreleasepool {
        long long x, y;
        (void)e;
        cursor_point(&x, &y);
        post_mouse(kCGEventLeftMouseDown, (double)x, (double)y, kCGMouseButtonLeft, 1, 0);
    }
}

/* port: cu_actions.left_mouse_up */
void cu_left_mouse_up(cu_exc *e)
{
    @autoreleasepool {
        long long x, y;
        (void)e;
        cursor_point(&x, &y);
        post_mouse(kCGEventLeftMouseUp, (double)x, (double)y, kCGMouseButtonLeft, 1, 0);
    }
}

/* port: cu_actions.left_click_drag (steps=20, dwell=0.01) */
void cu_left_click_drag(double ex, double ey, const double *start_xy, cu_exc *e)
{
    @autoreleasepool {
        const int steps = 20;
        const double dwell = 0.01;
        double sx, sy;
        int i;
        (void)e;
        if (start_xy) {
            sx = start_xy[0];
            sy = start_xy[1];
        } else {
            long long cx, cy;
            cursor_point(&cx, &cy);
            sx = (double)cx;
            sy = (double)cy;
        }
        post_mouse(kCGEventLeftMouseDown, sx, sy, kCGMouseButtonLeft, 1, 0);
        for (i = 1; i < steps + 1; i++) {
            double t = i / (double)steps;
            post_mouse(kCGEventLeftMouseDragged, sx + (ex - sx) * t, sy + (ey - sy) * t, kCGMouseButtonLeft, 1, 0);
            sys_sleep(dwell);
        }
        post_mouse(kCGEventLeftMouseUp, ex, ey, kCGMouseButtonLeft, 1, 0);
    }
}

/* port: cu_actions.scroll_directional (the direction check, and PyObjC's
   int32_t conversion of the deltas) */
int cu_logic_scroll_deltas(const jv *direction, long long amount, int *dy, int *dx, cu_exc *e)
{
    /* a = int(amount) is a Python int for every int64 value; the server
       clamps a long beyond int64 to its ends, which then reads as that int
       (PARITY.md). Negating -2**63 gives a long. */
    long long y = 0, x = 0;
    long long *nonzero;
    int negated_long = 0;
    char *shown;
    if (jv_kind_of(direction) == JV_STR && jv_str_eq(direction, "up")) { y = amount; nonzero = &y; }
    else if (jv_kind_of(direction) == JV_STR && jv_str_eq(direction, "down")) {
        negated_long = amount == LLONG_MIN;
        y = negated_long ? 0 : -amount;
        nonzero = &y;
    } else if (jv_kind_of(direction) == JV_STR && jv_str_eq(direction, "left")) { x = amount; nonzero = &x; }
    else if (jv_kind_of(direction) == JV_STR && jv_str_eq(direction, "right")) {
        negated_long = amount == LLONG_MIN;
        x = negated_long ? 0 : -amount;
        nonzero = &x;
    } else {
        shown = py_repr(direction);
        cu_raise(e, "ValueError", "scroll direction must be up/down/left/right, got %s", shown);
        free(shown);
        return 0;
    }
    if (negated_long || *nonzero < INT_MIN || *nonzero > INT_MAX) {
        cu_raise(e, "ValueError", "depythonifying 'int', got '%s' of wrong magnitude", negated_long ? "long" : "int");
        return 0;
    }
    *dy = (int)y;
    *dx = (int)x;
    return 1;
}

/* port: cu_actions.scroll_directional */
void cu_scroll_directional(double x, double y, const jv *direction, long long amount, cu_exc *e)
{
    @autoreleasepool {
        int dy, dx;
        CGEventRef ev;
        cu_mouse_move(x, y, e);
        if (!cu_logic_scroll_deltas(direction, amount, &dy, &dx, e)) return;
        /* kCGScrollEventUnitLine = 1; conventional "ticks" map to lines. */
        ev = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitLine, 2, dy, dx);
        CGEventPost(kCGHIDEventTap, ev);
        if (ev) CFRelease(ev);
    }
}

/* ---- Keyboard --------------------------------------------------------------- */

typedef struct { const char *name; int code; } keycode_entry;

/* port: cu_actions._KEYCODES -- standard US layout (Carbon/HIToolbox) */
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

typedef struct { const char *name; CGEventFlags flag; } modifier_entry;

/* port: cu_actions._MODIFIER_FLAGS */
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

typedef struct { const char *ch; int code; } char_entry;

/* port: cu_actions._CHAR_TO_KEY (the unshifted characters) */
static const char_entry CHAR_KEYS[] = {
    { "a", 0 }, { "s", 1 }, { "d", 2 }, { "f", 3 }, { "h", 4 }, { "g", 5 }, { "z", 6 }, { "x", 7 }, { "c", 8 }, { "v", 9 },
    { "b", 11 }, { "q", 12 }, { "w", 13 }, { "e", 14 }, { "r", 15 }, { "y", 16 }, { "t", 17 },
    { "1", 18 }, { "2", 19 }, { "3", 20 }, { "4", 21 }, { "6", 22 }, { "5", 23 }, { "=", 24 }, { "9", 25 }, { "7", 26 },
    { "-", 27 }, { "8", 28 }, { "0", 29 }, { "]", 30 }, { "o", 31 }, { "u", 32 }, { "[", 33 }, { "i", 34 }, { "p", 35 },
    { "l", 37 }, { "j", 38 }, { "'", 39 }, { "k", 40 }, { ";", 41 }, { "\\", 42 }, { ",", 43 }, { "/", 44 }, { "n", 45 },
    { "m", 46 }, { ".", 47 }, { "`", 50 },
    { " ", 49 }, { "\t", 48 }, { "\n", 36 }, { "\r", 36 },
};

typedef struct { const char *ch, *base; } shift_entry;

/* port: cu_actions._CHAR_TO_KEY (the shifted characters and their base keys) */
static const shift_entry SHIFTED_KEYS[] = {
    { "A", "a" }, { "B", "b" }, { "C", "c" }, { "D", "d" }, { "E", "e" }, { "F", "f" }, { "G", "g" }, { "H", "h" },
    { "I", "i" }, { "J", "j" }, { "K", "k" }, { "L", "l" }, { "M", "m" }, { "N", "n" }, { "O", "o" }, { "P", "p" },
    { "Q", "q" }, { "R", "r" }, { "S", "s" }, { "T", "t" }, { "U", "u" }, { "V", "v" }, { "W", "w" }, { "X", "x" },
    { "Y", "y" }, { "Z", "z" },
    { "!", "1" }, { "@", "2" }, { "#", "3" }, { "$", "4" }, { "%", "5" }, { "^", "6" }, { "&", "7" }, { "*", "8" },
    { "(", "9" }, { ")", "0" },
    { "_", "-" }, { "+", "=" }, { "{", "[" }, { "}", "]" }, { "|", "\\" }, { ":", ";" }, { "\"", "'" },
    { "<", "," }, { ">", "." }, { "?", "/" }, { "~", "`" },
};

static int g_char_code[128];
static CGEventFlags g_char_mods[128];
static int g_char_loaded;

/* port: cu_actions._CHAR_TO_KEY (the loops that build it) */
static void load_char_to_key(void)
{
    size_t i;
    if (g_char_loaded) return;
    g_char_loaded = 1;
    for (i = 0; i < 128; i++) g_char_code[i] = -1;
    for (i = 0; i < sizeof CHAR_KEYS / sizeof CHAR_KEYS[0]; i++) {
        g_char_code[(unsigned char)CHAR_KEYS[i].ch[0]] = CHAR_KEYS[i].code;
        g_char_mods[(unsigned char)CHAR_KEYS[i].ch[0]] = 0;
    }
    for (i = 0; i < sizeof SHIFTED_KEYS / sizeof SHIFTED_KEYS[0]; i++) {
        g_char_code[(unsigned char)SHIFTED_KEYS[i].ch[0]] = g_char_code[(unsigned char)SHIFTED_KEYS[i].base[0]];
        g_char_mods[(unsigned char)SHIFTED_KEYS[i].ch[0]] = kCGEventFlagMaskShift;
    }
}

/* port: cu_actions._CHAR_TO_KEY.get */
int cu_logic_char_to_key(unsigned unit, int *keycode, unsigned long long *mods)
{
    load_char_to_key();
    if (unit >= 128 || g_char_code[unit] < 0) return 0;
    *keycode = g_char_code[unit];
    *mods = g_char_mods[unit];
    return 1;
}

/* helper: a unicode jv == a byte-string dict key (equal only when ASCII) */
static int jv_eq_bytes(const jv *u, const char *b)
{
    size_t n = strlen(b), i;
    if (jv_str_len(u) != n) return 0;
    for (i = 0; i < n; i++)
        if ((unsigned char)b[i] >= 0x80 || jv_str_units(u)[i] != (unsigned char)b[i]) return 0;
    return 1;
}

/* helper: _KEYCODES lookup of a lowercased name; -1 when absent */
static int keycode_of(const jv *name)
{
    size_t i;
    for (i = 0; i < sizeof KEYCODES / sizeof KEYCODES[0]; i++)
        if (jv_eq_bytes(name, KEYCODES[i].name)) return KEYCODES[i].code;
    return -1;
}

/* helper: _MODIFIER_FLAGS lookup; 0 when absent */
static int modifier_of(const jv *name, CGEventFlags *flag)
{
    size_t i;
    for (i = 0; i < sizeof MODIFIER_FLAGS / sizeof MODIFIER_FLAGS[0]; i++) {
        if (jv_eq_bytes(name, MODIFIER_FLAGS[i].name)) {
            *flag = MODIFIER_FLAGS[i].flag;
            return 1;
        }
    }
    return 0;
}

/* helper: unicode.isspace() of one UTF-16 unit, as Python 2.7 answers it */
static int py_isspace(unsigned c)
{
    return (c >= 0x09 && c <= 0x0d) || (c >= 0x1c && c <= 0x20) || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           c == 0x180e || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f ||
           c == 0x205f || c == 0x3000;
}

/* helper: the parts of s.split("+"), each as p.strip(); returns how many,
   with each part's bounds in start[] and end[] (both sized len + 1) */
static size_t split_strip(const jv *s, size_t *start, size_t *end)
{
    const uint16_t *u = jv_str_units(s);
    size_t len = jv_str_len(s), n = 0, i = 0, j;
    for (;;) {
        size_t a = i, b;
        for (j = i; j < len && u[j] != '+'; j++)
            ;
        b = j;
        while (a < b && py_isspace(u[a])) a++;
        while (b > a && py_isspace(u[b - 1])) b--;
        start[n] = a;
        end[n] = b;
        n++;
        if (j >= len) break;
        i = j + 1;
    }
    return n;
}

/* helper: the parts split_strip found, as p.strip().lower() jvs, leaving out
   empty ones; *n is how many. The caller frees each and the array. */
static jv **lowered_parts(const jv *s, size_t *n)
{
    size_t len = jv_str_len(s), count, i;
    size_t *start = malloc((len + 1) * sizeof *start), *end = malloc((len + 1) * sizeof *end);
    jv **parts = malloc((len + 1) * sizeof *parts);
    if (!start || !end || !parts) abort();
    count = split_strip(s, start, end);
    *n = 0;
    for (i = 0; i < count; i++) {
        jv *raw;
        if (start[i] == end[i]) continue;
        raw = jv_str_u16(jv_str_units(s) + start[i], end[i] - start[i]);
        parts[(*n)++] = lower(raw);
        jv_unref(raw);
    }
    free(start);
    free(end);
    return parts;
}

/* helper: free lowered_parts' result */
static void free_parts(jv **parts, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) jv_unref(parts[i]);
    free(parts);
}

/* port: cu_actions._parse_combo */
int cu_logic_parse_combo(const jv *combo, unsigned long long *mods_out, int *code, jv **fallback, cu_exc *e)
{
    @autoreleasepool {
        jv **parts, *key_name;
        CGEventFlags mods = 0, flag;
        size_t n, i;
        int kc;
        *fallback = NULL;
        if (jv_kind_of(combo) != JV_STR) {
            cu_raise(e, "AttributeError", "'%s' object has no attribute 'split'", py_type_name(combo));
            return 0;
        }
        parts = lowered_parts(combo, &n);
        if (n == 0) {
            free_parts(parts, n);
            cu_raise(e, "ValueError", "empty combo");
            return 0;
        }
        key_name = parts[n - 1];
        for (i = 0; i + 1 < n; i++) {
            if (!modifier_of(parts[i], &flag)) {
                char *c = py_repr(combo), *pr = py_repr_unicode(parts[i]);
                cu_raise(e, "ValueError", "expected modifier in %s, got %s", c, pr);
                free(c);
                free(pr);
                free_parts(parts, n);
                return 0;
            }
            mods |= flag;
        }
        *mods_out = mods;
        kc = keycode_of(key_name);
        if (kc >= 0) {
            *code = kc;
        } else if (jv_str_len(key_name) == 1) {
            *code = -1;
            *fallback = jv_ref(key_name);
        } else {
            char *kr = py_repr_unicode(key_name);
            cu_raise(e, "ValueError", "unknown key: %s", kr);
            free(kr);
            free_parts(parts, n);
            return 0;
        }
        free_parts(parts, n);
        return 1;
    }
}

/* port: cu_actions.key (range(max(1, int(repeat))), which builds a list) */
int cu_logic_repeat_count(long long repeat, unsigned long long *n, cu_exc *e)
{
    static unsigned long long memsize;
    unsigned long long count = repeat > 1 ? (unsigned long long)repeat : 1;
    size_t len = sizeof memsize;
    /* The server passes a long beyond int64 as LLONG_MAX: range() of it
       raises before allocating. */
    if (repeat == LLONG_MAX) {
        cu_raise(e, "OverflowError", "range() result has too many items");
        return 0;
    }
    /* range() builds a list of count pointers to new int objects, about 32
       bytes an item (an 8-byte pointer and a 24-byte int). Past
       PY_SSIZE_T_MAX / 8 items PyList_New raises at once; a list larger than
       physical memory could not have finished, so the same MemoryError
       stands in for it (PARITY.md). */
    if (!memsize && sysctlbyname("hw.memsize", &memsize, &len, NULL, 0) != 0) memsize = 1ULL << 34;
    if (count > 1152921504606846975ULL || count > memsize / 32) {
        cu_raise(e, "MemoryError", "%s", "");
        return 0;
    }
    *n = count;
    return 1;
}

/* helper: hold_key's one keyboard event, with explicit flags. Always set
   them (even 0): CGEventCreateKeyboardEvent with a NULL source inherits the
   system's current modifier state. */
static void post_key(CGKeyCode code, bool down, CGEventFlags mods)
{
    CGEventRef ev = CGEventCreateKeyboardEvent(NULL, code, down);
    CGEventSetFlags(ev, mods);
    CGEventPost(kCGHIDEventTap, ev);
    if (ev) CFRelease(ev);
}

/* helper: key's and type_text's down/up pair, in cu_actions' order: create
   both events, set the flags on each, then the unicode string on each (when
   units is given), then post down and up */
static void post_key_pair(CGKeyCode code, CGEventFlags mods, const UniChar *units, UniCharCount n)
{
    CGEventRef down = CGEventCreateKeyboardEvent(NULL, code, true);
    CGEventRef up = CGEventCreateKeyboardEvent(NULL, code, false);
    CGEventSetFlags(down, mods);
    CGEventSetFlags(up, mods);
    if (units) {
        CGEventKeyboardSetUnicodeString(down, n, units);
        CGEventKeyboardSetUnicodeString(up, n, units);
    }
    CGEventPost(kCGHIDEventTap, down);
    CGEventPost(kCGHIDEventTap, up);
    if (down) CFRelease(down);
    if (up) CFRelease(up);
}

/* helper: ord(text[i]) for type_text's text, which may be any JSON value */
static int unit_at(const jv *text, size_t i, unsigned *out, cu_exc *e)
{
    const jv *item;
    switch (jv_kind_of(text)) {
    case JV_STR:
        *out = jv_str_units(text)[i];
        return 1;
    case JV_ARR:
        item = jv_arr_get(text, i);
        if (jv_kind_of(item) != JV_STR) {
            cu_raise(e, "TypeError", "ord() expected string of length 1, but %s found", py_type_name(item));
            return 0;
        }
        if (jv_str_len(item) != 1) {
            cu_raise(e, "TypeError", "ord() expected a character, but string of length %zu found", jv_str_len(item));
            return 0;
        }
        *out = jv_str_units(item)[0];
        return 1;
    default:
        /* a dict: text[i] looks up the int key i, and JSON keys are strings */
        cu_raise(e, "KeyError", "%zu", i);
        return 0;
    }
}

/* port: cu_actions.type_text (per_char_delay=0.0) */
static void type_text(const jv *text, cu_exc *e)
{
    const double inter_delay = 0.005;
    size_t i = 0, len;
    if (!py_truthy(text)) return;
    switch (jv_kind_of(text)) {
    case JV_STR: len = jv_str_len(text); break;
    case JV_ARR: len = jv_arr_len(text); break;
    case JV_OBJ: len = jv_obj_len(text); break;
    default:
        cu_raise(e, "TypeError", "object of type '%s' has no len()", py_type_name(text));
        return;
    }
    while (i < len) {
        UniChar units[2];
        UniCharCount n;
        unsigned cu, next;
        int keycode = 0;
        unsigned long long mods = 0;
        if (!unit_at(text, i, &cu, e)) return;
        if (cu >= 0xD800 && cu <= 0xDBFF && i + 1 < len) {
            if (!unit_at(text, i + 1, &next, e)) return;
            units[0] = (UniChar)cu;
            units[1] = (UniChar)next;
            n = 2;
            i += 2;
        } else {
            units[0] = (UniChar)cu;
            n = 1;
            if (!cu_logic_char_to_key(cu, &keycode, &mods)) {
                keycode = 0;
                mods = 0;
            }
            i += 1;
        }
        post_key_pair((CGKeyCode)keycode, (CGEventFlags)mods, units, n);
        sys_sleep(inter_delay);
    }
}

/* port: cu_actions.type_text */
void cu_type_text(const jv *text, cu_exc *e)
{
    @autoreleasepool {
        type_text(text, e);
    }
}

/* port: cu_actions.key */
void cu_key(const jv *combo, long long repeat, cu_exc *e)
{
    @autoreleasepool {
        unsigned long long mods, n, k;
        int code;
        jv *fallback;
        if (!cu_logic_parse_combo(combo, &mods, &code, &fallback, e)) return;
        if (!cu_logic_repeat_count(repeat, &n, e)) {
            jv_unref(fallback);
            return;
        }
        if (code < 0 && fallback) {
            for (k = 0; k < n; k++) {
                sys_exit_if_stopped();
                type_text(fallback, e);
            }
            jv_unref(fallback);
            return;
        }
        for (k = 0; k < n; k++) {
            sys_exit_if_stopped();
            post_key_pair((CGKeyCode)code, (CGEventFlags)mods, NULL, 0);
        }
    }
}

/* port: cu_actions.hold_key */
void cu_hold_key(const jv *combo, double duration, cu_exc *e)
{
    @autoreleasepool {
        unsigned long long mods;
        int code;
        jv *fallback;
        if (!cu_logic_parse_combo(combo, &mods, &code, &fallback, e)) return;
        jv_unref(fallback);
        if (code < 0) {
            char *c = py_repr(combo);
            cu_raise(e, "ValueError", "cannot hold: unsupported key %s", c);
            free(c);
            return;
        }
        post_key((CGKeyCode)code, true, (CGEventFlags)mods);
        sys_sleep(duration > 0.0 ? duration : 0.0);
        post_key((CGKeyCode)code, false, (CGEventFlags)mods);
    }
}

/* port: cu_actions.parse_modifiers */
unsigned long long cu_parse_modifiers(const jv *text, cu_exc *e)
{
    @autoreleasepool {
        CGEventFlags flags = 0, flag;
        size_t len, count, i, *start, *end;
        if (!py_truthy(text)) return 0;
        if (jv_kind_of(text) != JV_STR) {
            cu_raise(e, "AttributeError", "'%s' object has no attribute 'split'", py_type_name(text));
            return 0;
        }
        len = jv_str_len(text);
        start = malloc((len + 1) * sizeof *start);
        end = malloc((len + 1) * sizeof *end);
        if (!start || !end) abort();
        count = split_strip(text, start, end);
        for (i = 0; i < count; i++) {
            jv *raw, *p;
            int ok;
            if (start[i] == end[i]) continue;
            raw = jv_str_u16(jv_str_units(text) + start[i], end[i] - start[i]);
            p = lower(raw);
            jv_unref(raw);
            ok = modifier_of(p, &flag);
            if (ok) {
                flags |= flag;
            } else {
                char *pr = py_repr_unicode(p);
                cu_raise(e, "ValueError", "not a modifier key: %s", pr);
                free(pr);
            }
            jv_unref(p);
            if (!ok) {
                flags = 0;
                break;
            }
        }
        free(start);
        free(end);
        return flags;
    }
}

/* ---- Apps / clipboard ------------------------------------------------------- */

/* helper: Python's "x in app" for a list or dict app (== with each item or
   key; only a unicode item can equal a string) */
static int contains_str(const jv *app, const char *s)
{
    size_t i;
    if (jv_kind_of(app) == JV_ARR) {
        for (i = 0; i < jv_arr_len(app); i++)
            if (jv_kind_of(jv_arr_get(app, i)) == JV_STR && jv_str_eq(jv_arr_get(app, i), s)) return 1;
    } else {
        for (i = 0; i < jv_obj_len(app); i++)
            if (jv_str_eq(jv_obj_key(app, i), s)) return 1;
    }
    return 0;
}

/* helper: whether a unicode jv contains an ASCII character */
static int jv_has_unit(const jv *s, uint16_t c)
{
    size_t i;
    for (i = 0; i < jv_str_len(s); i++)
        if (jv_str_units(s)[i] == c) return 1;
    return 0;
}

/* helper: _txt(x or u"").lower() of an activeApplication value */
static jv *lower_txt(id x)
{
    jv *t = txt(str_truthy(x) ? x : nil), *l;
    @autoreleasepool {
        l = lower(t);
    }
    jv_unref(t);
    return l;
}

/* port: cu_actions.open_application (wait_seconds=3.0) */
jv *cu_open_application(const jv *app, cu_exc *e)
{
    @autoreleasepool {
        const double wait_seconds = 3.0;
        int looks_like_bundle, activated = 0;
        jv *result, *target;
        BOOL ok = NO;
        double deadline;
        switch (jv_kind_of(app)) {
        case JV_STR:
            break;
        case JV_ARR:
        case JV_OBJ:
            /* Either launch call gets an OC_PythonArray or OC_PythonDictionary,
               which PyObjC turns into this ValueError. */
            looks_like_bundle = contains_str(app, ".") && !contains_str(app, " ");
            (void)looks_like_bundle;
            cu_raise(e, "ValueError",
                     "NSInvalidArgumentException - -[%s isEqualToString:]: unrecognized selector sent to instance %p",
                     jv_kind_of(app) == JV_ARR ? "OC_PythonArray" : "OC_PythonDictionary", (const void *)app);
            return NULL;
        default:
            cu_raise(e, "TypeError", "argument of type '%s' is not iterable", py_type_name(app));
            return NULL;
        }
        /* Reverse-DNS bundle ids contain dots and never spaces. */
        looks_like_bundle = jv_has_unit(app, '.') && !jv_has_unit(app, ' ');
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        NSString *ns = [NSString stringWithCharacters:(const unichar *)jv_str_units(app) length:jv_str_len(app)];
        if (looks_like_bundle)
            ok = [ws launchAppWithBundleIdentifier:ns
                                           options:NSWorkspaceLaunchDefault
                    additionalEventParamDescriptor:nil
                                  launchIdentifier:NULL];
        if (!ok) ok = [ws launchApplication:ns];
        result = jv_obj();
        jv_obj_set(result, "launched", jv_bool(ok ? 1 : 0));
        jv_obj_set(result, "app", jv_ref((jv *)app));
        if (!ok) return result;
        target = lower(app);
        deadline = sys_now() + wait_seconds;
        while (sys_now() < deadline) {
            jv *bid, *name;
            sys_exit_if_stopped();
            NSWorkspace *ws = [NSWorkspace sharedWorkspace];
            NSDictionary *d;
            pump(0.1);
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wdeprecated-declarations"
            d = [ws activeApplication];
    #pragma clang diagnostic pop
            bid = lower_txt([d objectForKey:@"NSApplicationBundleIdentifier"]);
            name = lower_txt([d objectForKey:@"NSApplicationName"]);
            activated = jv_str_same(target, bid) || jv_str_same(target, name);
            jv_unref(bid);
            jv_unref(name);
            sys_exit_if_stopped();
            if (activated) break;
        }
        jv_unref(target);
        jv_obj_set(result, "activated", jv_bool(activated));
        if (!activated)
            jv_obj_set(result, "note", jv_str_utf8("launched, but not confirmed frontmost within 3.0s; "
                                                   "verify focus with a screenshot before typing"));
        return result;
    }
}

/* helper: _txt(a.bundleIdentifier() or u"") == bundle_id, for one
   running application */
OUT_OF_LINE static int app_has_bundle(id a, const char *bundle_id)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return 0;
    return ns_eq_bytes([a bundleIdentifier], bundle_id);
}

/* port: cu_actions._running_with_bundle */
static id running_with_bundle(const char *bundle_id)
{
    pump(0.05);   /* runningApplications is run-loop-cached; refresh first */
    for (id a in [[NSWorkspace sharedWorkspace] runningApplications])
        if (app_has_bundle(a, bundle_id)) return a;
    return nil;
}

/* helper: a.hide(); 0 when a is not a running application (None) */
OUT_OF_LINE static int hide_app(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return 0;
    [a hide];
    return 1;
}

/* helper: a.unhide(); 0 when a is not a running application (None) */
OUT_OF_LINE static int unhide_app(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return 0;
    [a unhide];
    return 1;
}

/* helper: _txt(a.localizedName() or u""), u"" when a is None */
OUT_OF_LINE static jv *app_name(id a)
{
    id name;
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return jv_str_u16(NULL, 0);
    name = [a localizedName];
    return txt(str_truthy(name) ? name : nil);
}

/* port: cu_actions.hide_host and unhide_host (bundle_id=None) */
static jv *set_host_hidden(int hide)
{
    const char *key = hide ? "hidden" : "unhidden";
    const char *bid = g_host_bundle;
    id a;
    jv *r = jv_obj();
    char *reason;
    if (!bid || !*bid) {
        jv_obj_set(r, key, jv_bool(0));
        jv_obj_set(r, "reason", jv_str_utf8("no host bundle detected"));
        return r;
    }
    a = running_with_bundle(bid);
    if (!(hide ? hide_app(a) : unhide_app(a))) {
        reason = malloc(strlen(bid) + sizeof " not running");
        if (!reason) abort();
        strcpy(reason, bid);
        strcat(reason, " not running");
        jv_obj_set(r, key, jv_bool(0));
        jv_obj_set(r, "reason", jv_of_bytes(reason));
        free(reason);
        return r;
    }
    jv_obj_set(r, key, jv_bool(1));
    jv_obj_set(r, "bundleId", jv_of_bytes(bid));
    return r;
}

/* port: cu_actions.hide_host */
jv *cu_hide_host(cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        return set_host_hidden(1);
    }
}

/* port: cu_actions.unhide_host */
jv *cu_unhide_host(cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        return set_host_hidden(0);
    }
}

/* port: cu_actions.host_display_name */
jv *cu_host_display_name(cu_exc *e)
{
    @autoreleasepool {
        const char *p;
        (void)e;
        if (!g_host_bundle || !*g_host_bundle) return jv_str_u16(NULL, 0);
        jv *name = app_name(running_with_bundle(g_host_bundle));
        if (jv_str_len(name)) return name;
        jv_unref(name);
        /* HOST_BUNDLE, a byte string. One that is not ASCII is returned as u"":
           the caller's "... or cu.HOST_BUNDLE" then formats the same bytes and
           raises the same UnicodeDecodeError Python does. */
        for (p = g_host_bundle; *p; p++)
            if ((unsigned char)*p >= 0x80) return jv_str_u16(NULL, 0);
        return jv_str_utf8(g_host_bundle);
    }
}

/* port: cu_actions.frontmost_bundle */
jv *cu_frontmost_bundle(cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        NSDictionary *d;
        NSRunningApplication *a;
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wdeprecated-declarations"
        d = [ws activeApplication];
    #pragma clang diagnostic pop
        if ([d count]) {
            id bid = [d objectForKey:@"NSApplicationBundleIdentifier"];
            if (str_truthy(bid)) return txt(bid);
        }
        pump(0.05);
        a = [ws frontmostApplication];
        if (a == nil) return jv_str_u16(NULL, 0);
        {
            id bid = [a bundleIdentifier];
            return txt(str_truthy(bid) ? bid : nil);
        }
    }
}

/* helper: w.get(key) of a window-info dictionary, by CFDictionaryGetValue */
static CFTypeRef info_get(CFTypeRef d, CFStringRef key)
{
    if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) return NULL;
    return CFDictionaryGetValue((CFDictionaryRef)d, key);
}

/* helper: float(w.get(key, dflt)) of a window-info number */
static double info_num(CFTypeRef d, CFStringRef key, double dflt)
{
    CFTypeRef v = info_get(d, key);
    double x;
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return dflt;
    CFNumberGetValue((CFNumberRef)v, kCFNumberDoubleType, &x);
    return x;
}

/* port: cu_actions.host_window_at_point */
int cu_host_window_at_point(double x, double y, cu_exc *e)
{
    @autoreleasepool {
        CFArrayRef raw;
        CFIndex i, n;
        int hit = 0;
        long long layer;
        if (!g_host_bundle) return 0;
        raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                         kCGNullWindowID);
        n = raw ? CFArrayGetCount(raw) : 0;
        for (i = 0; i < n; i++) {
            CFTypeRef w = CFArrayGetValueAtIndex(raw, i), b;
            double bx, by, bw, bh;
            /* Layer 0 is the normal app-window layer; menus and overlays
               legitimately intercept clicks. */
            if (!int_of(info_num(w, kCGWindowLayer, 0), &layer, e)) break;
            if (layer != 0) continue;
            if (info_num(w, kCGWindowAlpha, 1.0) <= 0.01) continue;
            b = info_get(w, kCGWindowBounds);
            bx = info_num(b, CFSTR("X"), 0);
            by = info_num(b, CFSTR("Y"), 0);
            bw = info_num(b, CFSTR("Width"), 0);
            bh = info_num(b, CFSTR("Height"), 0);
            if (!(bx <= x && x < bx + bw && by <= y && y < by + bh)) continue;
            NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:
                                           (pid_t)info_num(w, kCGWindowOwnerPID, 0)];
            hit = a ? ns_eq_bytes([a bundleIdentifier], g_host_bundle) : 0;
            break;
        }
        if (raw) CFRelease(raw);
        return hit;
    }
}

typedef struct { pid_t pid; jv *bid; } pid_bundle;

/* helper: list_window_locations' pid_to_bundle entry: _txt(a.bundleIdentifier()
   or u"") for the running application with this pid, NULL (None) when there
   is none. Out of line, so the compiler cannot hoist its selectors out of the
   caller's loop, where the analyzer cannot follow them. */
OUT_OF_LINE static jv *bundle_of_pid(pid_t pid)
{
    @autoreleasepool {
        NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        id bid;
        if (!a) return NULL;
        bid = [a bundleIdentifier];
        return txt(str_truthy(bid) ? bid : nil);
    }
}

/* port: cu_actions.list_window_locations */
jv *cu_list_window_locations(const char *const *bundle_ids, int n, cu_exc *e)
{
    @autoreleasepool {
        CFArrayRef raw;
        CFIndex i, count;
        display_info d[16];
        uint32_t nd, k;
        pid_bundle *cache;
        size_t ncache = 0, c;
        jv *out;
        raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                         kCGNullWindowID);
        if (!raw) return jv_arr();
        nd = displays(d);
        out = jv_arr();
        count = CFArrayGetCount(raw);
        cache = malloc((size_t)(count + 1) * sizeof *cache);
        if (!cache) abort();
        for (i = 0; i < count; i++) {
            CFTypeRef w = CFArrayGetValueAtIndex(raw, i), b, title;
            pid_t pid = (pid_t)info_num(w, kCGWindowOwnerPID, 0);
            long long bx, by, bw, bh, cx, cy;
            jv *bid = NULL, *entry, *bounds, *owning = NULL;
            int j, found;
            /* Resolve pids via NSRunningApplication (fresh per call). A pid with
               no application has bundle id None (NULL here). */
            for (c = 0; c < ncache && cache[c].pid != pid; c++)
                ;
            if (c == ncache) {
                cache[ncache].pid = pid;
                cache[ncache].bid = bundle_of_pid(pid);
                ncache++;
            }
            bid = cache[c].bid;
            if (n > 0) {
                found = 0;
                for (j = 0; bid && j < n && !found; j++) found = jv_eq_bytes(bid, bundle_ids[j]);
                if (!found) continue;
            }
            b = info_get(w, kCGWindowBounds);
            if (!int_of(info_num(b, CFSTR("X"), 0), &bx, e) || !int_of(info_num(b, CFSTR("Y"), 0), &by, e) ||
                !int_of(info_num(b, CFSTR("Width"), 0), &bw, e) || !int_of(info_num(b, CFSTR("Height"), 0), &bh, e)) {
                jv_unref(out);
                out = NULL;
                break;
            }
            cx = bx + floordiv(bw, 2);
            cy = by + floordiv(bh, 2);
            for (k = 0; k < nd; k++) {
                if (d[k].ox <= cx && cx < d[k].ox + d[k].w && d[k].oy <= cy && cy < d[k].oy + d[k].h) {
                    owning = jv_int(d[k].id);
                    break;
                }
            }
            if (!owning && nd) owning = jv_int(d[0].id);
            entry = jv_obj();
            jv_obj_set(entry, "bundleId", bid ? jv_ref(bid) : jv_null());
            jv_obj_set(entry, "ownerName", txt((id)info_get(w, kCGWindowOwnerName)));
            title = info_get(w, kCGWindowName);
            jv_obj_set(entry, "windowTitle", txt(str_truthy((id)title) ? (id)title : nil));
            jv_obj_set(entry, "displayId", owning ? owning : jv_null());
            bounds = jv_obj();
            jv_obj_set(bounds, "x", jv_int(bx));
            jv_obj_set(bounds, "y", jv_int(by));
            jv_obj_set(bounds, "width", jv_int(bw));
            jv_obj_set(bounds, "height", jv_int(bh));
            jv_obj_set(entry, "bounds", bounds);
            jv_obj_set(entry, "windowNumber", jv_int((long long)info_num(w, kCGWindowNumber, 0)));
            jv_obj_set(entry, "layer", jv_int((long long)info_num(w, kCGWindowLayer, 0)));
            jv_arr_push(out, entry);
        }
        for (c = 0; c < ncache; c++) jv_unref(cache[c].bid);
        free(cache);
        CFRelease(raw);
        return out;
    }
}

/* port: cu_actions.list_running_applications (one entry; NULL when the
   bundle id is None) */
OUT_OF_LINE static jv *running_entry(id a)
{
    jv *o;
    id bid;
    if (![a isKindOfClass:CLASS(NSRunningApplication)]) return NULL;
    bid = [a bundleIdentifier];
    if (bid == nil) return NULL;
    o = jv_obj();
    jv_obj_set(o, "bundleId", txt(bid));
    jv_obj_set(o, "localizedName", app_name(a));
    jv_obj_set(o, "pid", jv_int([a processIdentifier]));
    jv_obj_set(o, "isActive", jv_bool([a isActive] ? 1 : 0));
    return o;
}

/* port: cu_actions.list_running_applications */
jv *cu_list_running_applications(cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        jv *out = jv_arr();
        pump(0.05);   /* runningApplications is run-loop-cached; refresh first */
        for (id a in [[NSWorkspace sharedWorkspace] runningApplications]) {
            jv *o = running_entry(a);
            if (o) jv_arr_push(out, o);
        }
        return out;
    }
}

/* port: cu_actions.read_clipboard */
jv *cu_read_clipboard(cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSString *str = [pb stringForType:NSPasteboardTypeString];
        return txt(str_truthy(str) ? str : nil);
    }
}

/* helper: a.addObject_(item), None as NSNull. Out of line, so the compiler
   cannot hoist its selectors out of the caller's loop. */
OUT_OF_LINE static void array_add(id a, id item)
{
    if (![a isKindOfClass:CLASS(NSMutableArray)]) return;
    [a addObject:item ? item : [NSNull null]];
}

/* helper: d.setObject_forKey_(item, key), None as NSNull; out of line, as
   array_add is */
OUT_OF_LINE static void dict_set(id d, id key, id item)
{
    if (![d isKindOfClass:CLASS(NSMutableDictionary)]) return;
    [d setObject:item ? item : [NSNull null] forKey:key];
}

/* helper: the Objective-C object PyObjC passes for a JSON value. (Written
   as an if chain: a switch this wide compiles to a jump table inlined in
   __text, which the strict Objective-C analyzer cannot measure.) */
static id objc_of(const jv *v)
{
    jv_kind k = jv_kind_of(v);
    size_t i;
    if (k == JV_BOOL) return [NSNumber numberWithBool:jv_bool_val(v) ? YES : NO];
    if (k == JV_INT) return [NSNumber numberWithLongLong:jv_int_val(v)];
    if (k == JV_LONG) return [NSDecimalNumber decimalNumberWithString:[NSString stringWithUTF8String:jv_long_text(v)]];
    if (k == JV_FLOAT) return [NSNumber numberWithDouble:jv_float_val(v)];
    if (k == JV_STR) return ns_of(v);
    if (k == JV_ARR) {
        NSMutableArray *a = [NSMutableArray array];
        for (i = 0; i < jv_arr_len(v); i++) array_add(a, objc_of(jv_arr_get(v, i)));
        return a;
    }
    if (k == JV_OBJ) {
        NSMutableDictionary *d = [NSMutableDictionary dictionary];
        for (i = 0; i < jv_obj_len(v); i++) dict_set(d, ns_of(jv_obj_key(v, i)), objc_of(jv_obj_val(v, i)));
        return d;
    }
    return nil;
}

/* helper: the Python exception PyObjC raises for an Objective-C one: an
   NSInvalidArgumentException is a ValueError, anything else objc.error */
OUT_OF_LINE static void raise_objc_exception(id x, cu_exc *e)
{
    NSString *name, *reason;
    if (![x isKindOfClass:CLASS(NSException)]) {
        cu_raise(e, "error", "an Objective-C exception that is not an NSException");
        return;
    }
    name = [x name];
    reason = [x reason];
    if (![name isKindOfClass:CLASS(NSString)] || ![reason isKindOfClass:CLASS(NSString)]) {
        cu_raise(e, "error", "an NSException without a name or reason");
        return;
    }
    cu_raise(e, [name isEqualToString:NSInvalidArgumentException] ? "ValueError" : "error", "%s - %s",
             [name UTF8String], [reason UTF8String]);
}

/* port: cu_actions.write_clipboard */
void cu_write_clipboard(const jv *text, cu_exc *e)
{
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        @try {
            [pb setString:objc_of(text) forType:NSPasteboardTypeString];
        } @catch (id x) {
            raise_objc_exception(x, e);
        }
    }
}

/* port: cu_actions.wait */
void cu_wait(long long ms, cu_exc *e)
{
    @autoreleasepool {
        (void)e;
        sys_sleep((double)(ms > 0 ? ms : 0) / 1000.0);
    }
}
