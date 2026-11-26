/* The PEX pane table: copied strings, one owner per id, ui.list shape. */
#include <stdio.h>
#include <string.h>

#include "pex/pex_ui_tab.h"

static int checks, failures;
static int added, removed;
static char last_added[512];
static char last_removed[128];

static void expect(int cond, const char *what) {
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void emit(const char *topic, const char *json, void *ctx) {
    (void)ctx;
    if (strcmp(topic, "ui.added") == 0) {
        added++;
        snprintf(last_added, sizeof last_added, "%s", json);
    } else if (strcmp(topic, "ui.removed") == 0) {
        removed++;
        snprintf(last_removed, sizeof last_removed, "%s", json);
    }
}

int main(void) {
    const char *entry = "js/pexui/pe128128/index.js";
    expect(pex_ui_tab_register("lcd", "bad.id", "LCD", entry, emit, 0) == -1, "a dotted id is refused");
    expect(pex_ui_tab_register("lcd", "lcd", "", entry, emit, 0) == -1, "an empty title is refused");
    expect(pex_ui_tab_register("lcd", "lcd", "LCD", "js/ext/pe128128/index.js", emit, 0) == -1,
           "js/ext is not a pex pane");
    expect(pex_ui_tab_register("lcd", "lcd", "LCD", "js/pexui/../index.js", emit, 0) == -1,
           "a dot in the name is refused");
    expect(added == 0 && removed == 0, "a refusal emits nothing");

    char long_title[49];
    memset(long_title, 'a', 48);
    long_title[48] = 0;
    expect(pex_ui_tab_register("lcd", "lcd", long_title, entry, emit, 0) == 0, "a 48-character title fits");
    expect(pex_ui_tab_register("lcd", "lcd", "LCD \"bus\"", entry, emit, 0) == 0, "the same module updates");
    expect(added == 2, "an update emits ui.added again");
    expect(strstr(last_added, "\"id\":\"lcd\"") && strstr(last_added, "LCD \\\"bus\\\"") &&
           strstr(last_added, "\"entry\":\"js/pexui/pe128128/index.js\"") &&
           strstr(last_added, "\"module\":\"lcd\""),
           "ui.added carries id, title, entry, and module");
    expect(pex_ui_tab_register("other", "lcd", "nope", entry, emit, 0) == -17,
           "another module cannot take the id");

    char buf[1024];
    expect(pex_ui_tab_list_json(buf, sizeof buf) == 0, "ui.list fits");
    expect(strcmp(buf, "{\"ui\":[{\"id\":\"lcd\",\"title\":\"LCD \\\"bus\\\"\","
                       "\"entry\":\"js/pexui/pe128128/index.js\",\"module\":\"lcd\"}]}") == 0,
           "ui.list is one row");

    expect(pex_ui_tab_unregister("other", "lcd", emit, 0) == -11, "the other module cannot drop it");
    expect(removed == 0, "a refused unregister emits nothing");
    expect(pex_ui_tab_unregister("lcd", "missing", emit, 0) == 0 && removed == 0,
           "a missing id is success and emits nothing");
    expect(pex_ui_tab_unregister("lcd", "lcd", emit, 0) == 0, "the owner drops it");
    expect(removed == 1 && strcmp(last_removed, "{\"id\":\"lcd\"}") == 0, "ui.removed is the id");
    expect(pex_ui_tab_list_json(buf, sizeof buf) == 0 && strcmp(buf, "{\"ui\":[]}") == 0, "the list is empty");

    expect(pex_ui_tab_register("lcd", "a", "A", "js/pexui/a/index.js", emit, 0) == 0, "row a");
    expect(pex_ui_tab_register("lcd", "b", "B", "js/pexui/b/index.js", emit, 0) == 0, "row b");
    expect(pex_ui_tab_register("keep", "c", "C", "js/pexui/c/index.js", emit, 0) == 0, "row c");
    int before = removed;
    pex_ui_tab_release("lcd", emit, 0);
    pex_ui_tab_release("lcd", emit, 0);
    expect(removed == before + 2, "release emits one ui.removed per row, once");
    expect(pex_ui_tab_list_json(buf, sizeof buf) == 0 && strstr(buf, "\"id\":\"c\"") &&
           !strstr(buf, "\"id\":\"a\""),
           "another module's pane stays");

    for (int i = 0; i < 8; i++) {
        char id[8], ent[40];
        snprintf(id, sizeof id, "n%d", i);
        snprintf(ent, sizeof ent, "js/pexui/n%d/index.js", i);
        int rc = pex_ui_tab_register("fill", id, "t", ent, emit, 0);
        if (i < 7) { expect(rc == 0, "the table takes seven more"); }
        else { expect(rc == -2, "the eighth new row is ENOMEM"); }
    }
    pex_ui_tab_release("fill", emit, 0);
    pex_ui_tab_release("keep", emit, 0);

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
