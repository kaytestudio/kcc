// main() for C++ programs that define UI_APPLICATION::Main(). It is in a file
// of its own so that programs with their own main() don't get this one.
//
// Copyright (C) 2026 the KCC authors. Free software under the GNU Lesser
// General Public License version 3 or later, like OpenZinc: see COPYING.LESSOR.txt.

#include "ui_win.hpp"

void UI_APPLICATION::LinkMain(void)
{
}

int main(int argc, char **argv)
{
	UI_APPLICATION *application = new UI_APPLICATION(argc, argv);
	int code = application->Main();
	delete application;
	return (code);
}
