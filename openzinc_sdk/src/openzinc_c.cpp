// C interface to OpenZinc for the KCC SDK. See ../include/openzinc.h.
//
// Copyright (C) 2026 the KCC authors. Free software under the GNU Lesser
// General Public License version 3 or later, like OpenZinc: see COPYING.LESSOR.txt.

#include <stdlib.h>
#include <unistd.h>
#include "ui_win.hpp"
#if defined(ZIL_CURSES)
#	include <term.h>
#	undef lines
#	undef columns
#endif
#include "openzinc.h"

// The window manager doesn't free these windows: programs keep the handles.
struct OPEN_WINDOW
{
	UIW_WINDOW *window;
	UIW_PULL_DOWN_MENU *menuBar;
	OPEN_WINDOW *next;
};

struct SELECTION
{
	int id;
	SELECTION *next;
};

static UI_APPLICATION *application;
static OPEN_WINDOW *windows;
static SELECTION *firstSelection, *lastSelection;

static ZIL_ICHAR *Text(const char *text)
{
	static ZIL_ICHAR empty[] = { 0 };
	return (text ? (ZIL_ICHAR *)text : empty);	// Zinc copies it.
}

static OPEN_WINDOW *Find(void *window)
{
	OPEN_WINDOW *entry = windows;
	while (entry && (void *)entry->window != window)
		entry = entry->next;
	return (entry);
}

static int NextSelection(void)
{
	SELECTION *selection = firstSelection;
	if (!selection)
		return (0);
	int id = selection->id;
	firstSelection = selection->next;
	if (!firstSelection)
		lastSelection = 0;
	delete selection;
	return (id);
}

static EVENT_TYPE Selected(UI_WINDOW_OBJECT *object, UI_EVENT &, EVENT_TYPE ccode)
{
	if (ccode == L_SELECT)
	{
		SELECTION *selection = new SELECTION;
		selection->id = (int)(long)object->userObject;
		selection->next = 0;
		if (lastSelection)
			lastSelection->next = selection;
		else
			firstSelection = selection;
		lastSelection = selection;
	}
	return (ccode);
}

// Adds an object to a window that may already be on the screen.
static void *AddTo(UIW_WINDOW *window, UI_WINDOW_OBJECT *object, int id = 0)
{
	object->userObject = (void *)(long)id;
	*window + object;
	return (object);
}

// The text version scrolls without a scroll bar, and has no room for one.
static void AddScrollBar(UIW_WINDOW *object)
{
#if !defined(ZIL_CURSES)
	*object + new UIW_SCROLL_BAR(0, 0, 0, 0);
#else
	(void)object;
#endif
}

static void Process(UI_EVENT &event, int *finished)
{
	EVENT_TYPE ccode = application->windowManager->Event(event);
	*finished = (ccode == L_EXIT || ccode == S_NO_OBJECT);
}

int zinc_open(void)
{
	if (application)
		return (1);
	// Curses and X11 end the program if they can't start, so check first.
#if defined(ZIL_CURSES)
	int error;
	if (!isatty(0) || !isatty(1) || setupterm(0, 1, &error) != OK)
		return (0);
#else
	Display *test = XOpenDisplay(0);
	if (!test)
		return (0);
	XCloseDisplay(test);
#endif
	static char name[] = "kcc";
	char *argv[2] = { name, 0 };
	application = new UI_APPLICATION(1, argv);
	static int registered = 0;
	if (!registered)
		registered = !atexit(zinc_close);
	return (1);
}

void zinc_close(void)
{
	if (!application)
		return;
	while (windows)
	{
		OPEN_WINDOW *entry = windows;
		if (entry->window->screenID)
			*application->windowManager - entry->window;
		delete entry->window;
		windows = entry->next;
		delete entry;
	}
	while (firstSelection)
		NextSelection();
	delete application;
	application = 0;
}

void *zinc_window(int left, int top, int width, int height, const char *title)
{
	if (!application)
		return (0);
	OPEN_WINDOW *entry = new OPEN_WINDOW;
	entry->window = UIW_WINDOW::Generic(left, top, width, height, Text(title),
		0, WOF_NO_FLAGS, WOAF_NO_DESTROY);
	entry->menuBar = 0;
	entry->next = windows;
	windows = entry;
	return (entry->window);
}

void zinc_show(void *window)
{
	OPEN_WINDOW *entry = Find(window);
	if (entry)
		*application->windowManager + entry->window;
}

void zinc_hide(void *window)
{
	OPEN_WINDOW *entry = Find(window);
	if (entry && entry->window->screenID)
		*application->windowManager - entry->window;
}

void *zinc_label(void *window, int left, int top, const char *text)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry)
		return (0);
	return (AddTo(entry->window, new UIW_PROMPT(left, top, Text(text))));
}

void *zinc_field(void *window, int left, int top, int width, const char *text, int max_length)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry || max_length < 1)
		return (0);
	return (AddTo(entry->window, new UIW_STRING(left, top, width, Text(text), max_length)));
}

void *zinc_text(void *window, int left, int top, int width, int height, const char *text, int max_length)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry || max_length < 1)
		return (0);
	UIW_TEXT *object = new UIW_TEXT(left, top, width, height, Text(text),
		max_length, WNF_NO_FLAGS);
	AddScrollBar(object);
	return (AddTo(entry->window, object));
}

void *zinc_button(void *window, int left, int top, int width, const char *text, int id)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry)
		return (0);
	return (AddTo(entry->window, new UIW_BUTTON(left, top, width, Text(text),
		BTF_NO_TOGGLE | BTF_AUTO_SIZE, WOF_JUSTIFY_CENTER, Selected), id));
}

void *zinc_checkbox(void *window, int left, int top, int width, const char *text, int id)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry)
		return (0);
	// Zinc only lets a box be unchecked again inside a group that allows
	// several selections.
	entry->window->wnFlags |= WNF_SELECT_MULTIPLE;
	return (AddTo(entry->window, new UIW_BUTTON(left, top, width, Text(text),
		BTF_CHECK_BOX, WOF_NO_FLAGS, Selected), id));
}

void *zinc_list(void *window, int left, int top, int width, int height)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry)
		return (0);
	UIW_VT_LIST *object = new UIW_VT_LIST(left, top, width, height);
	AddScrollBar(object);
	return (AddTo(entry->window, object));
}

void *zinc_list_item(void *list, const char *text, int id)
{
	if (!list)
		return (0);
	UIW_WINDOW *owner = (UIW_WINDOW *)(UI_WINDOW_OBJECT *)list;
#if defined(ZIL_CURSES)
	const BTF_FLAGS flags = BTF_NO_3D;
#else
	const BTF_FLAGS flags = BTF_NO_FLAGS;	// Shows which one is selected.
#endif
	return (AddTo(owner, new UIW_BUTTON(0, 0, owner->relative.Width(), Text(text),
		flags, WOF_NO_FLAGS, Selected), id));
}

void *zinc_menu(void *window, const char *text)
{
	OPEN_WINDOW *entry = Find(window);
	if (!entry)
		return (0);
	if (!entry->menuBar)
	{
		entry->menuBar = new UIW_PULL_DOWN_MENU;
		*entry->window + entry->menuBar;
	}
	return (AddTo(entry->menuBar, new UIW_PULL_DOWN_ITEM(Text(text))));
}

void *zinc_menu_item(void *menu, const char *text, int id)
{
	if (!menu)
		return (0);
	UIW_PULL_DOWN_ITEM *owner = (UIW_PULL_DOWN_ITEM *)(UI_WINDOW_OBJECT *)menu;
	return (AddTo(&owner->menu, new UIW_POP_UP_ITEM(Text(text), MNIF_NO_FLAGS,
		BTF_NO_3D, WOF_NO_FLAGS, Selected), id));
}

const char *zinc_get_text(void *object)
{
	ZIL_ICHAR *text = 0;
	if (object)
		((UI_WINDOW_OBJECT *)object)->Information(I_GET_TEXT, &text);
	return (Text(text));
}

void zinc_set_text(void *object, const char *text)
{
	if (object)
		((UI_WINDOW_OBJECT *)object)->Information(I_SET_TEXT, Text(text));
}

int zinc_is_checked(void *checkbox)
{
	return (checkbox && FlagSet(((UI_WINDOW_OBJECT *)checkbox)->woStatus, WOS_SELECTED) ? 1 : 0);
}

int zinc_wait(void)
{
	int finished = !application;
	while (!firstSelection && !finished)
	{
		UI_EVENT event;
		application->eventManager->Get(event, Q_NORMAL);
		Process(event, &finished);
	}
	return (NextSelection());
}

int zinc_poll(void)
{
	int finished = !application;
	UI_EVENT event;
	while (!firstSelection && !finished &&
		application->eventManager->Get(event, Q_NORMAL | Q_NO_BLOCK) == 0)
		Process(event, &finished);
	return (firstSelection || finished ? NextSelection() : -1);
}

void zinc_message(const char *title, const char *text)
{
	if (!application)
		return;
	static ZIL_ICHAR format[] = { '%', '.', '1', '0', '0', '0', 's', 0 };
	ZAF_MESSAGE_WINDOW message(Text(title), 0, ZIL_MSG_OK, ZIL_MSG_OK, format, Text(text));
	message.Control();
}
