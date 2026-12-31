// A window with text-mode controls, using OpenZinc (see openzinc_sdk/README.md)

#include <stdio.h>
#include <openzinc.h>

#define GREET 1
#define SHOUT 2
#define ABOUT 3
#define QUIT 4
#define RED 5
#define BLUE 6

int main() {
    if (!zinc_open()) {
        printf("This program needs a terminal\n");
        return 1;
    }

    void *window = zinc_window(5, 2, 50, 16, "KCC and OpenZinc");
    void *file = zinc_menu(window, "File");
    zinc_menu_item(file, "About", ABOUT);
    zinc_menu_item(file, "Quit", QUIT);
    zinc_label(window, 2, 1, "Name:");
    void *name = zinc_field(window, 8, 1, 30, "", 30);
    void *shout = zinc_checkbox(window, 2, 3, 20, "Shout", SHOUT);
    void *colors = zinc_list(window, 2, 5, 20, 4);
    zinc_list_item(colors, "Red", RED);
    zinc_list_item(colors, "Blue", BLUE);
    zinc_button(window, 2, 10, 12, "Greet", GREET);
    void *answer = zinc_label(window, 17, 10, "                              ");
    zinc_show(window);

    int greetings = 0;
    int color = 0;
    char line[80];
    int code = zinc_wait();
    while (code != 0 && code != QUIT) {
        if (code == GREET) {
            greetings++;
            snprintf(line, 80, "Hello, %s%s", zinc_get_text(name), zinc_is_checked(shout) ? "!!!" : ".");
            zinc_set_text(answer, line);
        } else if (code == ABOUT) {
            zinc_message("About", "Compiled by kcc");
        } else if (code == RED || code == BLUE) {
            color = code;
        }
        code = zinc_wait();
    }

    snprintf(line, 80, "%s", zinc_get_text(name));
    zinc_close();
    printf("Greeted %s %d times, color %s\n", line, greetings,
           color == RED ? "red" : color == BLUE ? "blue" : "none");
    return 0;
}
