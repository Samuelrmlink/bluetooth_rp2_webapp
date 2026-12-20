/* Unit tests for shared 12-bit topic subscription mask (src/api/topic_mask.c).
 * Prints "N checks, M failed". */
#include <stdio.h>
#include <string.h>

#include "api/topic_mask.h"

static int checks, failures;

static void expect(int cond, const char *what) {
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

int main(void) {
    char buf[256];

    /* Mask constants */
    expect(TOPIC_COUNT == 12, "TOPIC_COUNT is 12");
    expect(TOPIC_MASK_ALL == 0x0FFFu, "TOPIC_MASK_ALL is 0x0FFF");
    expect(TOPIC_MASK_DEFAULT_WS == 0x0FFDu, "TOPIC_MASK_DEFAULT_WS excludes tel");
    expect(TOPIC_MASK_DEFAULT_SLOW == 0x0FFDu, "TOPIC_MASK_DEFAULT_SLOW excludes tel");
    expect((TOPIC_MASK_DEFAULT_WS & TOPIC_BIT_TEL) == 0, "default WS omits tel");
    expect((TOPIC_MASK_DEFAULT_WS & TOPIC_BIT_SYS) != 0, "default WS includes sys");
    expect((TOPIC_MASK_DEFAULT_PEER & TOPIC_BIT_TEL) == 0, "default peer omits tel");
    expect((TOPIC_MASK_DEFAULT_PEER & TOPIC_BIT_SCAN) == 0, "default peer omits scan");
    expect((TOPIC_MASK_DEFAULT_PEER & TOPIC_BIT_PROFILE) != 0, "default peer includes profile");
    expect((TOPIC_MASK_DEFAULT_PEER & TOPIC_BIT_PEX) != 0, "default peer includes pex");
    expect((TOPIC_MASK_DEFAULT_PEER & TOPIC_BIT_SCRIPT) != 0, "default peer includes script");

    /* topic_mask_bit: every domain & prefix */
    expect(topic_mask_bit(NULL) == TOPIC_BIT_SYS, "NULL maps to SYS");
    expect(topic_mask_bit("") == TOPIC_BIT_SYS, "empty maps to SYS");
    expect(topic_mask_bit("sys.rebooting") == TOPIC_BIT_SYS, "sys.rebooting");
    expect(topic_mask_bit("dev.disconnected") == TOPIC_BIT_SYS, "dev.disconnected");
    expect(topic_mask_bit("bt.unhandled") == TOPIC_BIT_SYS, "bt.unhandled");
    expect(topic_mask_bit("classic.state") == TOPIC_BIT_SYS, "classic.state");
    expect(topic_mask_bit("ota.progress") == TOPIC_BIT_SYS, "ota.progress");
    expect(topic_mask_bit("launch.stopped") == TOPIC_BIT_SYS, "launch.stopped");
    expect(topic_mask_bit("crashlog.saved") == TOPIC_BIT_SYS, "crashlog.saved");

    expect(topic_mask_bit("tel.sample") == TOPIC_BIT_TEL, "tel.sample");
    expect(topic_mask_bit("scan.device") == TOPIC_BIT_SCAN, "scan.device");
    expect(topic_mask_bit("scan.done") == TOPIC_BIT_SCAN, "scan.done");

    expect(topic_mask_bit("char.value") == TOPIC_BIT_GATT, "char.value");
    expect(topic_mask_bit("gatt.discovered") == TOPIC_BIT_GATT, "gatt.discovered");
    expect(topic_mask_bit("svc.changed") == TOPIC_BIT_GATT, "svc.changed");
    expect(topic_mask_bit("desc.value") == TOPIC_BIT_GATT, "desc.value");
    expect(topic_mask_bit("notify.data") == TOPIC_BIT_GATT, "notify.data");

    expect(topic_mask_bit("bond.updated") == TOPIC_BIT_SECURITY, "bond.updated");
    expect(topic_mask_bit("sec.passkey") == TOPIC_BIT_SECURITY, "sec.passkey");
    expect(topic_mask_bit("security.required") == TOPIC_BIT_SECURITY, "security.required");
    expect(topic_mask_bit("pair.confirm") == TOPIC_BIT_SECURITY, "pair.confirm");

    expect(topic_mask_bit("profile.anker.telemetry") == TOPIC_BIT_PROFILE, "profile.anker.telemetry");
    expect(topic_mask_bit("fs.changed") == TOPIC_BIT_FS, "fs.changed");
    expect(topic_mask_bit("sd.state") == TOPIC_BIT_FS, "sd.state");
    expect(topic_mask_bit("sd.progress") == TOPIC_BIT_FS, "sd.progress");

    expect(topic_mask_bit("pex.changed") == TOPIC_BIT_PEX, "pex.changed");
    expect(topic_mask_bit("ui.tab") == TOPIC_BIT_PEX, "ui.tab");
    expect(topic_mask_bit("custom.sensor.reading") == TOPIC_BIT_PEX, "unknown defaults to PEX");
    expect(topic_mask_bit("scanning.foo") == TOPIC_BIT_PEX, "prefix boundary check (scanning != scan)");

    expect(topic_mask_bit("mdns.peer") == TOPIC_BIT_MDNS, "mdns.peer");
    expect(topic_mask_bit("peer.up") == TOPIC_BIT_MDNS, "peer.up");

    expect(topic_mask_bit("wifi.state") == TOPIC_BIT_NET, "wifi.state");
    expect(topic_mask_bit("eth.state") == TOPIC_BIT_NET, "eth.state");
    expect(topic_mask_bit("wg.state") == TOPIC_BIT_NET, "wg.state");
    expect(topic_mask_bit("uplink.state") == TOPIC_BIT_NET, "uplink.state");
    expect(topic_mask_bit("net.ping") == TOPIC_BIT_NET, "net.ping");
    expect(topic_mask_bit("nap.state") == TOPIC_BIT_NET, "nap.state");

    expect(topic_mask_bit("log") == TOPIC_BIT_LOG, "log exact");
    expect(topic_mask_bit("log.line") == TOPIC_BIT_LOG, "log.line");
    expect(topic_mask_bit("console.rx") == TOPIC_BIT_LOG, "console.rx");

    expect(topic_mask_bit("script.changed") == TOPIC_BIT_SCRIPT, "script.changed");
    expect(topic_mask_bit("lua.gc") == TOPIC_BIT_SCRIPT, "lua.gc");

    /* topic_mask_bit_n explicit length */
    expect(topic_mask_bit_n("scan.device\"extra", 11) == TOPIC_BIT_SCAN, "bit_n stops at len");

    /* topic_mask_name */
    expect(topic_mask_name("all", 3) == TOPIC_MASK_ALL, "name all");
    expect(topic_mask_name("*", 1) == TOPIC_MASK_ALL, "name *");
    expect(topic_mask_name("none", 4) == 0, "name none");
    expect(topic_mask_name("tel", 3) == TOPIC_BIT_TEL, "name tel");
    expect(topic_mask_name("profile.anker.*", 15) == TOPIC_BIT_PROFILE, "name wildcard prefix");
    expect(topic_mask_name("", 0) == 0, "name empty");

    /* topic_mask_idx_name */
    expect(strcmp(topic_mask_idx_name(TOPIC_IDX_SYS), "sys") == 0, "idx 0 is sys");
    expect(strcmp(topic_mask_idx_name(TOPIC_IDX_SCRIPT), "script") == 0, "idx 11 is script");
    expect(topic_mask_idx_name(TOPIC_COUNT) == NULL, "idx out of range is NULL");

    /* topic_mask_from_json */
    const char *j1 = "{\"evt\":\"tel.sample\",\"data\":{\"v\":1}}";
    expect(topic_mask_from_json(j1, strlen(j1)) == TOPIC_BIT_TEL, "from_json direct tel.sample");

    const char *j2 = "{\"node\":\"ESP32C5-1234\",\"evt\":\"profile.anker.telemetry\",\"data\":{}}";
    expect(topic_mask_from_json(j2, strlen(j2)) == TOPIC_BIT_PROFILE, "from_json peer-tagged profile");

    const char *j3 = "{\"evt\" : \"sd.progress\", \"data\":{}}";
    expect(topic_mask_from_json(j3, strlen(j3)) == TOPIC_BIT_FS, "from_json with spaces");

    const char *j4 = "{\"id\":1,\"ok\":true,\"result\":{}}";
    expect(topic_mask_from_json(j4, strlen(j4)) == 0, "from_json reply has no evt");
    expect(topic_mask_from_json(NULL, 0) == 0, "from_json NULL");
    expect(topic_mask_from_json("{}", 2) == 0, "from_json short");

    /* topic_mask_parse_array */
    const char *a1 = "[\"sys\",\"profile\",\"pex\"]";
    expect(topic_mask_parse_array(a1, strlen(a1)) == (TOPIC_BIT_SYS | TOPIC_BIT_PROFILE | TOPIC_BIT_PEX),
           "parse_array 3 domains");
    expect(topic_mask_parse_array("[]", 2) == 0, "parse_array empty");
    const char *a2 = "[\"all\"]";
    expect(topic_mask_parse_array(a2, strlen(a2)) == TOPIC_MASK_ALL, "parse_array all");
    const char *a3 = "[\"sd.state\",\"scan.device\"]";
    expect(topic_mask_parse_array(a3, strlen(a3)) == (TOPIC_BIT_FS | TOPIC_BIT_SCAN),
           "parse_array specific topics");

    /* topic_mask_format_json */
    size_t n = topic_mask_format_json(0, buf, sizeof buf);
    expect(n == 2 && strcmp(buf, "[]") == 0, "format empty mask");

    n = topic_mask_format_json(TOPIC_BIT_SYS | TOPIC_BIT_PROFILE, buf, sizeof buf);
    expect(strcmp(buf, "[\"sys\",\"profile\"]") == 0 && n == strlen(buf), "format sys+profile");

    n = topic_mask_format_json(TOPIC_MASK_DEFAULT_WS, buf, sizeof buf);
    expect(strstr(buf, "\"tel\"") == NULL && strstr(buf, "\"sys\"") != NULL &&
           strstr(buf, "\"script\"") != NULL && n == strlen(buf), "format default WS");

    n = topic_mask_format_json(TOPIC_MASK_ALL, buf, sizeof buf);
    expect(strstr(buf, "\"tel\"") != NULL && buf[0] == '[' && buf[n - 1] == ']', "format all");

    /* Tiny buffer truncation safety */
    char small[12];
    n = topic_mask_format_json(TOPIC_MASK_ALL, small, sizeof small);
    expect(small[0] == '[' && small[n - 1] == ']' && small[n] == '\0' && n < sizeof small,
           "format truncates cleanly");

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
