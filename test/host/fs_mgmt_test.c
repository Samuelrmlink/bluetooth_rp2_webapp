/*
 * Host unit tests for MCUmgr fs_mgmt (Group 8) extensions:
 *   ID 7 (write): mkdir
 *   ID 8 (write): rename
 *
 * Links the real src/ota/fs_mgmt.c, src/ota/smp.c, and src/ota/cbor.c against
 * an in-memory filesystem mock and exercises full SMP v2/v1 framing, path
 * normalization (/lfs/ stripping, traversal/root rejection), and error codes.
 */
#include "ota/smp.h"
#include "ota/cbor.h"
#include "fs/fs.h"
#include "pico/time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Empty tables for other SMP groups required by smp.c. */
const smp_cmd_t smp_os_cmds[]   = { { 0, 0, false, NULL } };
const smp_cmd_t smp_img_cmds[]  = { { 0, 0, false, NULL } };
const smp_cmd_t smp_stat_cmds[] = { { 0, 0, false, NULL } };

absolute_time_t get_absolute_time(void) { return 1000000u; }

/* ---- Minimal in-memory filesystem mock ---------------------------------- */

#define MOCK_MAX 32
typedef struct {
    bool used;
    bool is_dir;
    char path[FS_PATH_MAX + 1];
    size_t size;
    uint8_t data[64];
} mock_ent_t;

static mock_ent_t ents[MOCK_MAX];
static int mock_open_idx = -1;
static size_t mock_open_pos = 0;
static bool mock_fail_mkdir;
static bool mock_fail_rename;

static void mock_reset(void) {
    memset(ents, 0, sizeof ents);
    mock_open_idx = -1;
    mock_open_pos = 0;
    mock_fail_mkdir = false;
    mock_fail_rename = false;
}

static mock_ent_t *mock_find(const char *path) {
    for (int i = 0; i < MOCK_MAX; i++) {
        if (ents[i].used && strcmp(ents[i].path, path) == 0) return &ents[i];
    }
    return NULL;
}

static void mock_add(const char *path, bool is_dir, size_t size) {
    if (mock_find(path)) return;
    for (int i = 0; i < MOCK_MAX; i++) {
        if (!ents[i].used) {
            ents[i].used = true;
            ents[i].is_dir = is_dir;
            snprintf(ents[i].path, sizeof ents[i].path, "%s", path);
            ents[i].size = size;
            return;
        }
    }
}

/* Matches src/fs/fs.c valid_segment() + fs_valid_path(). */
static bool valid_segment(const char *s, size_t len) {
    if (len == 0 || len > FS_NAME_MAX || s[0] == '.') return false;
    for (size_t i = 0; i < len; i++) {
        char ch = s[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-') {
            continue;
        }
        return false;
    }
    return true;
}

bool fs_valid_path(const char *path) {
    if (!path || !path[0] || strlen(path) > FS_PATH_MAX || path[0] == '/') return false;
    const char *seg = path;
    for (;;) {
        const char *slash = strchr(seg, '/');
        size_t len = slash ? (size_t)(slash - seg) : strlen(seg);
        if (!valid_segment(seg, len)) return false;
        if (!slash) return true;
        seg = slash + 1;
    }
}

bool fs_is_dir(const char *path) {
    if (!path || !path[0] || strcmp(path, "/") == 0) return true;
    mock_ent_t *e = mock_find(path);
    return e && e->is_dir;
}

bool fs_stat(const char *name, size_t *size) {
    if (!fs_valid_path(name)) return false;
    mock_ent_t *e = mock_find(name);
    if (!e || e->is_dir) return false;
    if (size) *size = e->size;
    return true;
}

int fs_mkdir(const char *path) {
    if (mock_fail_mkdir || !fs_valid_path(path)) return -1;
    mock_ent_t *existing = mock_find(path);
    if (existing) return existing->is_dir ? 0 : -1;
    char tmp[FS_PATH_MAX + 1];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mock_ent_t *pe = mock_find(tmp);
        if (pe && !pe->is_dir) return -1;
        if (!pe) mock_add(tmp, true, 0);
        *p = '/';
    }
    mock_add(tmp, true, 0);
    return 0;
}

int fs_rename(const char *from, const char *to) {
    if (mock_fail_rename || !fs_valid_path(from) || !fs_valid_path(to)) return -1;
    if (strcmp(from, to) == 0) return 0;
    if (mock_find(to)) return 1;
    mock_ent_t *src = mock_find(from);
    if (!src) return -2;
    snprintf(src->path, sizeof src->path, "%s", to);
    return 0;
}

int fs_delete(const char *name) {
    mock_ent_t *e = mock_find(name);
    if (!e) return -2;
    e->used = false;
    return 0;
}

int fs_replace(const char *from, const char *to) {
    mock_ent_t *dst = mock_find(to);
    if (dst) dst->used = false;
    return fs_rename(from, to);
}

static void mock_add_data(const char *path, const uint8_t *data, size_t size) {
    mock_add(path, false, size);
    mock_ent_t *e = mock_find(path);
    if (e && data && size <= sizeof e->data) memcpy(e->data, data, size);
}

int fs_walk(const char *dir, fs_walk_fn cb, void *ctx) { (void)dir; (void)cb; (void)ctx; return 0; }
int fs_begin_read(const char *name, size_t *size) {
    mock_ent_t *e = mock_find(name);
    if (!e || e->is_dir) return -1;
    mock_open_idx = (int)(e - ents);
    mock_open_pos = 0;
    if (size) *size = e->size;
    return 1;
}
int fs_read_seek(int h, size_t pos) {
    if (h != 1 || mock_open_idx < 0) return -1;
    if (pos > ents[mock_open_idx].size) return -1;
    mock_open_pos = pos;
    return 0;
}
int fs_read(int h, uint8_t *buf, size_t cap) {
    if (h != 1 || mock_open_idx < 0) return -1;
    mock_ent_t *e = &ents[mock_open_idx];
    if (mock_open_pos >= e->size) return 0;
    size_t avail = e->size - mock_open_pos;
    size_t n = avail < cap ? avail : cap;
    memcpy(buf, e->data + mock_open_pos, n);
    mock_open_pos += n;
    return (int)n;
}
void fs_end_read(int h) { (void)h; mock_open_idx = -1; mock_open_pos = 0; }
int fs_begin_write(const char *name) { (void)name; return -1; }
int fs_write(const uint8_t *data, size_t len) { (void)data; (void)len; return -1; }
int fs_end_write(void) { return -1; }
void fs_abort_write(void) {}

/* ---- SMP test helpers --------------------------------------------------- */

static int checks, failures;

static void expect(int cond, const char *what) {
    checks++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

typedef struct {
    bool ok;
    uint64_t group;
    uint64_t rc;
    uint8_t rsp_op;
    uint8_t body[512];
    size_t blen;
} smp_res_t;

static smp_res_t call_smp(uint8_t ver, uint8_t op, uint8_t id, const uint8_t *cbor, size_t clen) {
    uint8_t req[512], rsp[512];
    req[0] = (uint8_t)((op & 7) | ((ver & 3) << 3));
    req[1] = 0;
    req[2] = (uint8_t)(clen >> 8);
    req[3] = (uint8_t)clen;
    req[4] = 0;
    req[5] = SMP_GROUP_FS;
    req[6] = 42;
    req[7] = id;
    if (clen) memcpy(req + 8, cbor, clen);

    size_t n = smp_process(req, 8 + clen, rsp, sizeof rsp);
    smp_res_t r = {0};
    if (n < 8) return r;
    r.rsp_op = rsp[0] & 7;
    const uint8_t *body = rsp + 8;
    size_t blen = n - 8;
    if (blen <= sizeof r.body) {
        memcpy(r.body, body, blen);
        r.blen = blen;
    }

    cbor_val_t err_map;
    if (ver >= 1 && cbor_map_find(body, blen, "err", &err_map) && err_map.type == CBOR_MAP) {
        r.ok = false;
        cbor_get_uint(err_map.raw, err_map.raw_len, "group", &r.group);
        cbor_get_uint(err_map.raw, err_map.raw_len, "rc", &r.rc);
        return r;
    }
    uint64_t rc = 0;
    if (cbor_get_uint(body, blen, "rc", &rc) && rc != 0) {
        r.ok = false;
        r.group = 0;
        r.rc = rc;
        return r;
    }
    r.ok = true;
    return r;
}

static size_t enc_one_str(uint8_t *buf, size_t cap, const char *k, const char *v) {
    cbor_enc_t e;
    cbor_enc_init(&e, buf, cap);
    cbor_map_open(&e);
    if (k && v) cbor_kv_tstr(&e, k, v);
    cbor_close(&e);
    return e.len;
}

static size_t enc_two_str(uint8_t *buf, size_t cap,
                          const char *k1, const char *v1,
                          const char *k2, const char *v2) {
    cbor_enc_t e;
    cbor_enc_init(&e, buf, cap);
    cbor_map_open(&e);
    if (k1 && v1) cbor_kv_tstr(&e, k1, v1);
    if (k2 && v2) cbor_kv_tstr(&e, k2, v2);
    cbor_close(&e);
    return e.len;
}

/* ---- Tests -------------------------------------------------------------- */

static void test_mkdir(void) {
    mock_reset();
    uint8_t p[256];
    size_t n;
    smp_res_t r;

    /* Valid relative path with parents */
    n = enc_one_str(p, sizeof p, "name", "lua/sub/dir");
    r = call_smp(1, SMP_OP_WRITE, 7, p, n);
    expect(r.ok && r.rsp_op == SMP_OP_WRITE_RSP, "mkdir relative nested succeeds");
    expect(fs_is_dir("lua") && fs_is_dir("lua/sub") && fs_is_dir("lua/sub/dir"), "mkdir created parent chain");

    /* Leading /lfs/ prefix and trailing slash stripped */
    n = enc_one_str(p, sizeof p, "name", "/lfs/assets/js/");
    r = call_smp(1, SMP_OP_WRITE, 7, p, n);
    expect(r.ok && fs_is_dir("assets/js"), "mkdir strips /lfs/ and trailing /");

    /* Idempotent on existing directory */
    r = call_smp(1, SMP_OP_WRITE, 7, p, n);
    expect(r.ok, "mkdir existing dir is ok");

    /* Invalid names: missing, empty, root, /lfs, traversal, bad chars */
    const char *bad_names[] = { "", "/", "/lfs", "/lfs/", "../escape", "a/../b", "a\\b", ".hidden" };
    for (size_t i = 0; i < sizeof bad_names / sizeof bad_names[0]; i++) {
        n = enc_one_str(p, sizeof p, "name", bad_names[i]);
        r = call_smp(1, SMP_OP_WRITE, 7, p, n);
        expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "mkdir rejects invalid name with FS_ERR_INVALID_NAME");
    }

    /* Missing "name" key */
    n = enc_one_str(p, sizeof p, NULL, NULL);
    r = call_smp(1, SMP_OP_WRITE, 7, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "mkdir rejects missing name");

    /* Existing regular file at target -> FS_ERR_WRITE_FAILED (10) */
    mock_add("file.txt", false, 10);
    n = enc_one_str(p, sizeof p, "name", "file.txt");
    r = call_smp(1, SMP_OP_WRITE, 7, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 10, "mkdir over existing file fails with FS_ERR_WRITE_FAILED");

    /* Underlying FS error -> FS_ERR_WRITE_FAILED (10) */
    mock_fail_mkdir = true;
    n = enc_one_str(p, sizeof p, "name", "newdir");
    r = call_smp(1, SMP_OP_WRITE, 7, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 10, "mkdir FS error maps to FS_ERR_WRITE_FAILED");
    mock_fail_mkdir = false;

    /* Read op on ID 7 is not supported */
    n = enc_one_str(p, sizeof p, "name", "newdir");
    r = call_smp(1, SMP_OP_READ, 7, p, n);
    expect(!r.ok && r.group == 0 && r.rc == MGMT_ERR_ENOTSUP, "mkdir rejects SMP_OP_READ");
}

static void test_rename(void) {
    mock_reset();
    uint8_t p[256];
    size_t n;
    smp_res_t r;

    mock_add("old.txt", false, 42);
    mock_add("dir1", true, 0);

    /* Basic file rename */
    n = enc_two_str(p, sizeof p, "from", "old.txt", "to", "new.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(r.ok && r.rsp_op == SMP_OP_WRITE_RSP, "rename file succeeds");
    expect(!fs_stat("old.txt", NULL) && fs_stat("new.txt", NULL), "file moved from old.txt to new.txt");

    /* Rename with /lfs/ prefix on both paths */
    n = enc_two_str(p, sizeof p, "from", "/lfs/new.txt", "to", "/lfs/sub/final.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(r.ok && !fs_stat("new.txt", NULL) && fs_stat("sub/final.txt", NULL), "rename strips /lfs/ on both paths");

    /* Rename directory */
    n = enc_two_str(p, sizeof p, "from", "/lfs/dir1/", "to", "dir2/");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(r.ok && !fs_is_dir("dir1") && fs_is_dir("dir2"), "rename directory succeeds");

    /* Missing source -> FS_ERR_NOT_FOUND (3) */
    n = enc_two_str(p, sizeof p, "from", "does_not_exist.txt", "to", "dst.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 3, "rename missing source returns FS_ERR_NOT_FOUND");

    /* Same nonexistent source & destination -> still FS_ERR_NOT_FOUND (3) */
    n = enc_two_str(p, sizeof p, "from", "ghost.txt", "to", "ghost.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 3, "rename nonexistent self returns FS_ERR_NOT_FOUND");

    /* Target already exists -> FS_ERR_WRITE_FAILED (10) */
    mock_add("a.txt", false, 5);
    mock_add("b.txt", false, 6);
    n = enc_two_str(p, sizeof p, "from", "a.txt", "to", "b.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 10, "rename over existing target returns FS_ERR_WRITE_FAILED");

    /* Invalid from / to / missing keys -> FS_ERR_INVALID_NAME (2) */
    n = enc_two_str(p, sizeof p, "from", "a.txt", "to", "../escape");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "rename rejects traversal in to");

    n = enc_two_str(p, sizeof p, "from", "/lfs/", "to", "c.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "rename rejects root in from");

    n = enc_one_str(p, sizeof p, "from", "a.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "rename rejects missing to");

    n = enc_one_str(p, sizeof p, "to", "c.txt");
    r = call_smp(1, SMP_OP_WRITE, 8, p, n);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "rename rejects missing from");

    /* SMP v1 success check */
    n = enc_two_str(p, sizeof p, "from", "a.txt", "to", "c.txt");
    r = call_smp(0, SMP_OP_WRITE, 8, p, n);
    expect(r.ok && fs_stat("c.txt", NULL), "rename succeeds over SMP v1");

    /* Read op on ID 8 is not supported */
    n = enc_two_str(p, sizeof p, "from", "c.txt", "to", "d.txt");
    r = call_smp(1, SMP_OP_READ, 8, p, n);
    expect(!r.ok && r.group == 0 && r.rc == MGMT_ERR_ENOTSUP, "rename rejects SMP_OP_READ");
}

static void test_download_gzip_header(void) {
    mock_reset();
    uint8_t p[256];
    char enc[16];
    cbor_enc_t e;
    smp_res_t r;

    const uint8_t gz_sample[] = { 0x1f, 0x8b, 0x08, 0x00, 0x01, 0x02, 0x03, 0x04 };
    const uint8_t plain_sample[] = { '{', '"', 'a', '"', ':', '1', '}' };
    mock_add_data("p/wifi.json.gz", gz_sample, sizeof gz_sample);
    mock_add_data("p/wifi.json", plain_sample, sizeof plain_sample);
    mock_add_data("p/fake.gz", plain_sample, sizeof plain_sample);

    /* off=0 on valid .gz file emits "enc": "gzip" */
    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_tstr(&e, "name", "/lfs/p/wifi.json.gz");
    cbor_kv_uint(&e, "off", 0);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(r.ok, "download .gz at off=0 succeeds");
    enc[0] = 0;
    expect(cbor_get_tstr(r.body, r.blen, "enc", enc, sizeof enc) && strcmp(enc, "gzip") == 0,
           "download .gz at off=0 sets enc=gzip");

    /* off>0 on valid .gz file omits "enc" */
    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_tstr(&e, "name", "/lfs/p/wifi.json.gz");
    cbor_kv_uint(&e, "off", 4);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(r.ok, "download .gz at off=4 succeeds");
    expect(!cbor_get_tstr(r.body, r.blen, "enc", enc, sizeof enc),
           "download .gz at off>0 omits enc");

    /* Plain file at off=0 omits "enc" */
    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_tstr(&e, "name", "/lfs/p/wifi.json");
    cbor_kv_uint(&e, "off", 0);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(r.ok, "download plain file succeeds");
    expect(!cbor_get_tstr(r.body, r.blen, "enc", enc, sizeof enc),
           "download plain file omits enc");

    /* .gz filename without gzip magic omits "enc" */
    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_tstr(&e, "name", "/lfs/p/fake.gz");
    cbor_kv_uint(&e, "off", 0);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(r.ok, "download non-gzip .gz file succeeds");
    expect(!cbor_get_tstr(r.body, r.blen, "enc", enc, sizeof enc),
           "download non-gzip .gz file omits enc");
}

static void test_malformed_cbor_and_smp_fuzz(void) {
    mock_reset();
    const uint8_t gz_sample[] = { 0x1f, 0x8b, 0x08, 0x00, 0x01, 0x02, 0x03, 0x04 };
    mock_add_data("p/ok.gz", gz_sample, sizeof gz_sample);

    uint8_t req[600], rsp[600];

    /* 1. Deeply nested CBOR payloads (arrays, maps, tags, indef bstr): must NOT stack-overflow */
    const uint8_t nest_bytes[] = { 0x81, 0xbf, 0xc0, 0x5f, 0x9f };
    for (size_t k = 0; k < sizeof nest_bytes; k++) {
        uint8_t p[300];
        memset(p, nest_bytes[k], sizeof p);
        smp_res_t r = call_smp(1, SMP_OP_READ, 0, p, sizeof p);
        expect(!r.ok, "deeply nested CBOR rejected without stack overflow");
    }

    /* 2. uint64 overflow map count (0xbb 0x8000000000000000 -> v*2 wraps to 0) and huge counts */
    const uint8_t u64_ovf[] = { 0xbb, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    smp_res_t r = call_smp(1, SMP_OP_READ, 0, u64_ovf, sizeof u64_ovf);
    expect(!r.ok, "uint64 map count overflow rejected");

    const uint8_t huge_arr[] = { 0xa1, 0x61, 'x', 0x9b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    r = call_smp(1, SMP_OP_READ, 0, huge_arr, sizeof huge_arr);
    expect(!r.ok, "huge CBOR array count rejected");

    /* 3. Illegal indefinite integers and stray break bytes */
    const uint8_t bad_cbor[][4] = {
        { 0x1f, 0x00, 0x00, 0x00 },
        { 0x3f, 0x00, 0x00, 0x00 },
        { 0xdf, 0x00, 0x00, 0x00 },
        { 0xff, 0xff, 0xff, 0xff },
        { 0xa1, 0x64, 'n',  'a'  }, /* truncated key */
    };
    for (size_t i = 0; i < sizeof bad_cbor / sizeof bad_cbor[0]; i++) {
        r = call_smp(1, SMP_OP_READ, 0, bad_cbor[i], sizeof bad_cbor[i]);
        expect(!r.ok, "illegal/truncated CBOR rejected cleanly");
    }

    /* 4. Short / invalid SMP headers and truncated length field */
    for (size_t len = 0; len < 8; len++) {
        memset(req, 0xaa, sizeof req);
        size_t out = smp_process(req, len, rsp, sizeof rsp);
        expect(out == 0, "short SMP frame <8 bytes returns 0 safely");
    }
    /* Header claims body=500 bytes, actual packet has 10 bytes */
    memset(req, 0, 18);
    req[0] = (1 << 3) | SMP_OP_READ;
    req[2] = 0x01; req[3] = 0xf4; /* 500 */
    req[5] = SMP_GROUP_FS;
    size_t out = smp_process(req, 18, rsp, sizeof rsp);
    expect(out >= 8 && (rsp[0] & 7) == SMP_OP_READ_RSP, "truncated SMP payload returns EINVAL response");

    /* Invalid ops (responses / reserved) must return 0 safely */
    const uint8_t bad_ops[] = { 1, 3, 4, 5, 6, 7 };
    for (size_t i = 0; i < sizeof bad_ops; i++) {
        memset(req, 0, 12);
        req[0] = (uint8_t)((1 << 3) | bad_ops[i]);
        req[5] = SMP_GROUP_FS;
        expect(smp_process(req, 12, rsp, sizeof rsp) == 0, "non-request SMP op ignored safely");
    }

    /* 5. Wrong-type CBOR values for fs download (name=uint, off=UINT64_MAX) */
    uint8_t p[128];
    cbor_enc_t e;
    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_uint(&e, "name", 12345);
    cbor_kv_uint(&e, "off", UINT64_MAX);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 2, "non-string name rejected with FS_ERR_INVALID_NAME");

    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_tstr(&e, "name", "/lfs/p/ok.gz");
    cbor_kv_uint(&e, "off", UINT64_MAX);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(!r.ok && r.group == SMP_GROUP_FS && r.rc == 12, "UINT64_MAX offset rejected with FS_ERR_OFFSET_LARGER_THAN_FILE");

    /* 6. Deterministic PRNG fuzzing: 2000 mutated SMP frames must never crash or overrun rsp */
    uint32_t rng = 0x12345678u;
    int fuzz_ok = 1;
    for (int iter = 0; iter < 2000; iter++) {
        rng = rng * 1664525u + 1013904223u;
        size_t flen = (size_t)(rng % 160u);
        for (size_t b = 0; b < flen; b++) {
            rng = rng * 1664525u + 1013904223u;
            req[b] = (uint8_t)(rng >> 24);
        }
        /* Half the time force a valid SMP request header targeting FS group */
        if ((iter & 1) && flen >= 8) {
            req[0] = (uint8_t)((1 << 3) | ((iter & 2) ? SMP_OP_WRITE : SMP_OP_READ));
            req[2] = (uint8_t)((flen - 8) >> 8);
            req[3] = (uint8_t)(flen - 8);
            req[4] = 0;
            req[5] = SMP_GROUP_FS;
            req[7] = (uint8_t)(iter % 12);
        }
        size_t n = smp_process(req, flen, rsp, sizeof rsp);
        if (n > sizeof rsp) { fuzz_ok = 0; break; }
        if (n >= 8) {
            uint16_t rlen = (uint16_t)((rsp[2] << 8) | rsp[3]);
            if ((size_t)8 + rlen != n) { fuzz_ok = 0; break; }
        }
    }
    expect(fuzz_ok, "2000 fuzzed SMP frames handled cleanly with valid framing");

    /* Verify normal valid download still works after all fuzzing */
    cbor_enc_init(&e, p, sizeof p);
    cbor_map_open(&e);
    cbor_kv_tstr(&e, "name", "/lfs/p/ok.gz");
    cbor_kv_uint(&e, "off", 0);
    cbor_close(&e);
    r = call_smp(1, SMP_OP_READ, 0, p, e.len);
    expect(r.ok, "valid download succeeds immediately after fuzzing");
}

int main(void) {
    test_mkdir();
    test_rename();
    test_download_gzip_header();
    test_malformed_cbor_and_smp_fuzz();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
