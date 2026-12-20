/* The PEX pane table: copied strings, one owner per id, ui.list shape. */
#include <stdio.h>
#include <string.h>

#include "pex/pex_ui_tab.h"

static int checks, failures;
static int added, removed, reloaded;
static char last_added[512];
static char last_removed[128];
static char last_reloaded[512];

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
    } else if (strcmp(topic, "ui.reload") == 0) {
        reloaded++;
        snprintf(last_reloaded, sizeof last_reloaded, "%s", json);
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
    expect(reloaded == 1 && strstr(last_reloaded, "\"scope\":\"pexui\"") &&
           strstr(last_reloaded, "\"id\":\"lcd\"") &&
           strstr(last_reloaded, "\"reason\":\"register\"") &&
           strstr(last_reloaded, "\"rev\":1"),
           "re-registering an existing pane emits ui.reload");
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

    /* Path classification for automatic web-asset live reload */
    const char *sc = NULL;
    char cid[36];
    expect(pex_ui_tab_classify_path("js/pexui/mcu_cmd/helper.js", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "pexui") == 0 && strcmp(cid, "mcu_cmd") == 0,
           "js/pexui/<name>/... classifies as pexui");
    expect(pex_ui_tab_classify_path("/js/ext/myext/index.js", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "ext") == 0 && strcmp(cid, "myext") == 0,
           "js/ext/<name>/... classifies as ext");
    expect(pex_ui_tab_classify_path("p/dev-anker.json.gz", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "feature") == 0 && strcmp(cid, "dev-anker") == 0,
           "p/<feat>.json.gz classifies as feature");
    expect(pex_ui_tab_classify_path("css/app.css", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "asset") == 0,
           "css/* classifies as asset");
    expect(pex_ui_tab_classify_path("img/logo.svg", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "asset") == 0,
           "standalone svg classifies as asset");
    expect(pex_ui_tab_classify_path("pack.json.gz", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "core") == 0,
           "pack.json.gz classifies as core");
    expect(pex_ui_tab_classify_path("index.html.gz", &sc, cid, sizeof cid) == 1 &&
           strcmp(sc, "core") == 0,
           "index.html.gz classifies as core");
    expect(pex_ui_tab_classify_path("cfg/wifi.json", &sc, cid, sizeof cid) == 0,
           "cfg/* is ignored");
    expect(pex_ui_tab_classify_path("pex/demo.pex", &sc, cid, sizeof cid) == 0,
           "pex/* is ignored");
    expect(pex_ui_tab_classify_path("js/pexui/demo/index.js.~d", &sc, cid, sizeof cid) == 0,
           "delta temp files are ignored");
    expect(pex_ui_tab_classify_path("js/pexui/../evil/index.js", &sc, cid, sizeof cid) == 0,
           "path traversal is ignored");

    int rel_before = reloaded;
    expect(pex_ui_tab_notify_path("cfg/settings.json", "write", emit, 0) == 0 && reloaded == rel_before,
           "notify_path ignores non-web files");
    uint32_t r2 = pex_ui_tab_notify_path("js/pexui/demo/index.js", "write", emit, 0);
    expect(r2 == 2 && reloaded == rel_before + 1 && strstr(last_reloaded, "\"id\":\"demo\"") &&
           strstr(last_reloaded, "\"reason\":\"write\""),
           "notify_path emits ui.reload with bumped rev");

    char reply[256];
    expect(pex_ui_tab_reload_op("{}", reply, sizeof reply, emit, 0) == 0 &&
           strstr(reply, "\"scope\":\"all\"") && strstr(reply, "\"rev\":3"),
           "ui.reload with empty params defaults to scope all");
    expect(pex_ui_tab_reload_op("{\"path\":\"p/files.json.gz\",\"reason\":\"pex\"}", reply, sizeof reply, emit, 0) == 0 &&
           strstr(reply, "\"scope\":\"feature\"") && strstr(reply, "\"id\":\"files\"") &&
           strstr(reply, "\"reason\":\"pex\"") && strstr(reply, "\"rev\":4"),
           "ui.reload auto-classifies path");
    expect(pex_ui_tab_reload_op("{\"scope\":\"bogus\"}", reply, sizeof reply, emit, 0) == -1,
           "ui.reload rejects unknown scope");
    expect(pex_ui_tab_reload_op("{\"path\":\"../secret\"}", reply, sizeof reply, emit, 0) == -1,
           "ui.reload rejects .. in path");

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
