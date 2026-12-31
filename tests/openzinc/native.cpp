// A C++ program that uses Zinc's own classes: main() comes from the library.

#include <ui_win.hpp>

int UI_APPLICATION::Main(void)
{
	static ZIL_ICHAR title[] = "Native window";
	static ZIL_ICHAR text[] = "Hello from C++";
	*windowManager
		+ &(*UIW_WINDOW::Generic(5, 5, 40, 6, title)
			+ new UIW_PROMPT(2, 1, text)
			+ new UIW_REAL(2, 2, 20, new double(2.5)));
	UI_APPLICATION::Control();
	return (0);
}
