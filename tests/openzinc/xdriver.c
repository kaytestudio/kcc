/* Uses a program's X11 windows like a person would, for tests/run_openzinc_motif.py.
 *
 * Arguments, in order:
 *   wait TITLE        until a window with this title is on the screen
 *   gone TITLE        until there is none
 *   click TITLE X Y   at a position in that window
 *   close TITLE       as a window's close button does
 *   type TEXT         letters, digits and spaces
 *   key NAME          an X11 key name, such as BackSpace
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>

static Display *display;

/* Windows come and go while we look at them. */
static int ignore(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

static Window find(Window window, const char *title) {
    char *name = NULL;
    XWindowAttributes attributes;
    if (XFetchName(display, window, &name) && name) {
        int same = strcmp(name, title) == 0;
        XFree(name);
        if (same && XGetWindowAttributes(display, window, &attributes)
            && attributes.map_state == IsViewable) return window;
    }
    Window root, parent, *children = NULL, found = 0;
    unsigned int count = 0;
    if (XQueryTree(display, window, &root, &parent, &children, &count)) {
        for (unsigned int i = 0; i < count && !found; i++) found = find(children[i], title);
        if (children) XFree(children);
    }
    return found;
}

static Window expect(const char *title, int present) {
    for (int i = 0; i < 60; i++) {
        Window window = find(DefaultRootWindow(display), title);
        if ((window != 0) == present) return window;
        usleep(100000);
    }
    printf("%s on the screen: %s\n", present ? "Not" : "Still", title);
    exit(1);
}

static void settle(void) {
    XSync(display, False);
    usleep(200000);
}

static void press(KeySym symbol, int shift) {
    KeyCode key = XKeysymToKeycode(display, symbol);
    KeyCode shift_key = XKeysymToKeycode(display, XStringToKeysym("Shift_L"));
    if (shift) XTestFakeKeyEvent(display, shift_key, True, 0);
    XTestFakeKeyEvent(display, key, True, 0);
    XTestFakeKeyEvent(display, key, False, 0);
    if (shift) XTestFakeKeyEvent(display, shift_key, False, 0);
    settle();
}

int main(int argc, char **argv) {
    display = XOpenDisplay(NULL);
    if (!display) {
        printf("No X11 display\n");
        return 1;
    }
    XSetErrorHandler(ignore);
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *action = argv[i], *value = argv[i + 1];
        if (strcmp(action, "wait") == 0) {
            expect(value, 1);
            usleep(500000); /* for its contents and the keyboard focus */
        } else if (strcmp(action, "gone") == 0) {
            expect(value, 0);
        } else if (strcmp(action, "click") == 0 && i + 3 < argc) {
            int x, y;
            Window child;
            XTranslateCoordinates(display, expect(value, 1), DefaultRootWindow(display),
                                  atoi(argv[i + 2]), atoi(argv[i + 3]), &x, &y, &child);
            i += 2;
            XTestFakeMotionEvent(display, -1, x, y, 0);
            settle();
            XTestFakeButtonEvent(display, 1, True, 0);
            XSync(display, False);
            usleep(80000);
            XTestFakeButtonEvent(display, 1, False, 0);
            settle();
        } else if (strcmp(action, "close") == 0) {
            XEvent event;
            memset(&event, 0, sizeof(event));
            event.xclient.type = ClientMessage;
            event.xclient.window = expect(value, 1);
            event.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", False);
            event.xclient.format = 32;
            event.xclient.data.l[0] = (long)XInternAtom(display, "WM_DELETE_WINDOW", False);
            XSendEvent(display, event.xclient.window, False, 0, &event);
            settle();
        } else if (strcmp(action, "type") == 0) {
            for (const char *c = value; *c; c++) press((unsigned char)*c, isupper((unsigned char)*c));
        } else if (strcmp(action, "key") == 0) {
            press(XStringToKeysym(value), 0);
        } else {
            printf("Unknown action: %s\n", action);
            return 1;
        }
    }
    XCloseDisplay(display);
    return 0;
}
