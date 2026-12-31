// The parts of openzinc.h that examples/openzinc_demo.c doesn't use.
// Driven by tests/run_openzinc.py.

#include <stdio.h>
#include <openzinc.h>

int round(int number) {
    char line[40];
    if (!zinc_open()) {
        printf("no terminal\n");
        return 3;
    }
    snprintf(line, 40, "Round %d", number);
    void *first = zinc_window(0, 0, 40, 10, line);
    void *notes = zinc_text(first, 1, 1, 30, 4, "First line\nSecond line", 200);
    void *box = zinc_checkbox(first, 1, 6, 12, "Box", 9);
    void *second = zinc_window(42, 3, 30, 8, "Second");
    zinc_button(second, 2, 1, 10, "Hide", 1);
    zinc_button(second, 2, 3, 10, "Next", 2);

    // Nothing may happen when a handle is missing
    int wrong = 0;
    if (zinc_label(0, 1, 1, "x") != 0) wrong++;
    if (zinc_field(first, 1, 1, 5, "x", 0) != 0) wrong++;
    if (zinc_menu_item(0, "x", 1) != 0) wrong++;
    if (zinc_is_checked(0) != 0) wrong++;
    zinc_set_text(0, "x");
    zinc_show(0);

    zinc_show(first);
    zinc_show(second);
    int code = zinc_poll();
    while (code == -1) code = zinc_poll();
    if (code != 1) wrong++;
    zinc_hide(first);
    code = zinc_wait();
    if (code != 2) wrong++;
    zinc_set_text(notes, "Changed");
    zinc_set_text(first, "Renamed");
    zinc_show(first);
    code = zinc_wait();
    if (code != 9 || !zinc_is_checked(box)) wrong++;
    while (zinc_wait() != 0) wrong++;
    snprintf(line, 40, "%s", zinc_get_text(notes));
    zinc_close();
    zinc_close();
    printf("Round %d: %d wrong, notes %s\n", number, wrong, line);
    return wrong;
}

int main() {
    int result = round(1);
    if (result == 0) result = round(2);
    return result;
}
