/*
 * OpenZinc for KCC: windows for C programs, in the terminal or, linked with the
 * graphical library, on an X11 screen.
 *
 * Zinc itself is a C++ library, which kcc cannot compile. These functions are
 * its C interface. Handles (void *) are returned by the functions that create
 * something; they stay valid until zinc_close(), also after the user closes
 * the window. Positions and sizes are in characters, and inside a window they
 * count from its top left corner within the border.
 *
 * Keys in the terminal: Tab and the arrows move, Enter or Space selects, F10 opens the menu,
 * Ctrl+N goes to the next window and Ctrl+D closes the window.
 */
#ifndef KCC_OPENZINC_H
#define KCC_OPENZINC_H

#ifdef __cplusplus
extern "C" {
#endif

/* Takes over the terminal, or connects to the X11 screen. Returns 0 if it can't. */
int zinc_open(void);
/* Gives the terminal or screen back and frees every window. */
void zinc_close(void);

/* A window appears once zinc_show() is called, after adding its contents. */
void *zinc_window(int left, int top, int width, int height, const char *title);
void zinc_show(void *window);
void zinc_hide(void *window);

void *zinc_label(void *window, int left, int top, const char *text);
/* One line the user can type in, up to max_length characters. */
void *zinc_field(void *window, int left, int top, int width, const char *text, int max_length);
/* Several lines the user can type in. */
void *zinc_text(void *window, int left, int top, int width, int height, const char *text, int max_length);

/* zinc_wait() returns the code, from 1 up, when the user selects one of these. */
void *zinc_button(void *window, int left, int top, int width, const char *text, int code);
void *zinc_checkbox(void *window, int left, int top, int width, const char *text, int code);
void *zinc_list(void *window, int left, int top, int width, int height);
void *zinc_list_item(void *list, const char *text, int code);
/* A menu in the window's menu bar, and its items. */
void *zinc_menu(void *window, const char *text);
void *zinc_menu_item(void *menu, const char *text, int code);

/* The returned text belongs to the object: copy it to keep it. */
const char *zinc_get_text(void *object);
void zinc_set_text(void *object, const char *text);
int zinc_is_checked(void *checkbox);

/* Waits until something is selected and returns its code, or 0 once every
 * window has been closed. */
int zinc_wait(void);
/* The same without waiting: returns -1 if nothing has been selected yet. */
int zinc_poll(void);

/* Shows a message and waits for the user to press OK. */
void zinc_message(const char *title, const char *text);

#ifdef __cplusplus
}
#endif

#endif
