/*
 * Host C unit tests for src/usb/usbh_core.c against a mock low-level HCD.
 *
 * Covers:
 *   1. Handle mount-generation invalidation across unplug/replug on same daddr
 *   2. Per-interface ownership exclusivity & composite device sharing
 *   3. Serialized global EP0 control queue + UTF-16LE->UTF-8 string decode +
 *      SET_INTERFACE endpoint reopening
 *   4. Transfer deadline timeout -> mandatory abort + stale completion drop
 *   5. Dead-endpoint failure cutoff (USBH_DEAD_XFER_LIMIT = 8) & clear_halt recovery
 *   6. Auto-rearming Interrupt IN streaming with 1 s dead-poll backoff
 *   7. Over-limit device notification (USBH_EV_OVER_LIMIT)
 *   8. Module-unload auto-abort & interface release (usbh_core_release_owner)
 *   9. Non-blocking scheduled VBUS power cycle
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef CONFIG_USBH_MAX_DEVICES
#define CONFIG_USBH_MAX_DEVICES 4
#endif

#include "usb/usbh_core.h"

/* ---- Test harness ------------------------------------------------------ */

static int g_checks, g_fails;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, msg); \
    } \
} while (0)

/* ---- Mock low-level USBH backend --------------------------------------- */

static uint64_t m_now_us;
static bool     m_vbus_on;
static bool     m_vbus_ctrl = true;
static int      m_open_ep_calls;
static uint8_t  m_last_open_ep_addr;
static int      m_abort_calls;
static uint8_t  m_last_abort_daddr, m_last_abort_ep;
static int      m_reset_calls;
static uint8_t  m_last_reset_hub, m_last_reset_port;
static bool     m_ctrl_busy;

typedef struct {
    bool      pending;
    uint8_t   daddr;
    uint8_t   ep_addr;
    uint8_t  *buf;
    uint16_t  len;
    uintptr_t token;
} mock_xfer_t;

static mock_xfer_t m_xfers[16];
static int         m_xfer_submits;

static bool      m_ctrl_pending;
static uint8_t   m_ctrl_daddr;
static uint8_t   m_ctrl_setup[8];
static uint8_t  *m_ctrl_buf;
static uintptr_t m_ctrl_token;
static int       m_ctrl_submits;

typedef struct {
    void        *owner;
    uint16_t     vid, pid;
    usbh_event_t ev;
    uint8_t      data[256];
    size_t       data_len;
} rec_ev_t;

static rec_ev_t m_evs[64];
static int      m_ev_n;

static void mock_sink(void *owner, uint16_t vid, uint16_t pid,
                      const usbh_event_t *ev, const uint8_t *data, size_t data_len) {
    if (m_ev_n >= 64) { return; }
    rec_ev_t *r = &m_evs[m_ev_n++];
    memset(r, 0, sizeof(*r));
    r->owner = owner;
    r->vid = vid;
    r->pid = pid;
    r->ev = *ev;
    r->data_len = data_len > sizeof(r->data) ? sizeof(r->data) : data_len;
    if (data && r->data_len) { memcpy(r->data, data, r->data_len); }
}

static void mock_reset(void) {
    m_now_us = 1000000ull;
    m_vbus_on = true;
    m_vbus_ctrl = true;
    m_open_ep_calls = 0;
    m_last_open_ep_addr = 0;
    m_abort_calls = 0;
    m_last_abort_daddr = m_last_abort_ep = 0;
    m_reset_calls = 0;
    m_last_reset_hub = m_last_reset_port = 0;
    m_ctrl_busy = false;
    memset(m_xfers, 0, sizeof(m_xfers));
    m_xfer_submits = 0;
    m_ctrl_pending = false;
    m_ctrl_submits = 0;
    memset(m_evs, 0, sizeof(m_evs));
    m_ev_n = 0;
    usbh_core_init();
    usbh_core_set_event_sink(mock_sink);
}

bool usbh_ll_open_ep(uint8_t daddr, const uint8_t desc_ep[7]) {
    (void)daddr;
    m_open_ep_calls++;
    m_last_open_ep_addr = desc_ep[2];
    return true;
}

bool usbh_ll_submit_xfer(uint8_t daddr, uint8_t ep_addr, uint8_t *buf, uint16_t len, uintptr_t token) {
    m_xfer_submits++;
    for (int i = 0; i < 16; i++) {
        if (!m_xfers[i].pending) {
            m_xfers[i].pending = true;
            m_xfers[i].daddr   = daddr;
            m_xfers[i].ep_addr = ep_addr;
            m_xfers[i].buf     = buf;
            m_xfers[i].len     = len;
            m_xfers[i].token   = token;
            return true;
        }
    }
    return false;
}

bool usbh_ll_submit_ctrl(uint8_t daddr, const uint8_t setup8[8], uint8_t *buf, uintptr_t token) {
    if (m_ctrl_busy || m_ctrl_pending) { return false; }
    m_ctrl_pending = true;
    m_ctrl_daddr   = daddr;
    memcpy(m_ctrl_setup, setup8, 8);
    m_ctrl_buf     = buf;
    m_ctrl_token   = token;
    m_ctrl_submits++;
    return true;
}

bool usbh_ll_abort_xfer(uint8_t daddr, uint8_t ep_addr) {
    m_abort_calls++;
    m_last_abort_daddr = daddr;
    m_last_abort_ep    = ep_addr;
    for (int i = 0; i < 16; i++) {
        if (m_xfers[i].pending && m_xfers[i].daddr == daddr && m_xfers[i].ep_addr == ep_addr) {
            m_xfers[i].pending = false;
        }
    }
    if (ep_addr == 0 && m_ctrl_pending && m_ctrl_daddr == daddr) {
        m_ctrl_pending = false;
    }
    usbh_core_on_abort_done(daddr, ep_addr);
    return true;
}

bool usbh_ll_reset_device(uint8_t daddr, uint8_t hub_addr, uint8_t hub_port) {
    (void)daddr;
    m_reset_calls++;
    m_last_reset_hub  = hub_addr;
    m_last_reset_port = hub_port;
    return true;
}

void usbh_ll_poll(void) {}
uint64_t usbh_ll_now_us(void) { return m_now_us; }
int usbh_ll_vbus_set(bool on) { m_vbus_on = on; return 0; }
bool usbh_ll_vbus_get(void) { return m_vbus_on; }
bool usbh_ll_vbus_has_ctrl(void) { return m_vbus_ctrl; }
uint8_t usbh_ll_backend_id(void) { return USBH_BACKEND_NATIVE; }
bool usbh_ll_dual_role(void) { return false; }

/* Build a 2-interface composite config descriptor:
 *   Itf 0 alt 0: Bulk OUT 0x01, Bulk IN 0x81
 *   Itf 0 alt 1: Bulk OUT 0x02, Bulk IN 0x82
 *   Itf 1 alt 0: Interrupt IN 0x83
 */
static usbh_raw_dev_info_t make_composite_dev(uint8_t daddr, uint16_t vid, uint16_t pid,
                                              uint8_t hub_addr, uint8_t hub_port) {
    static const uint8_t cfg[] = {
        /* Configuration descriptor (9 B) */
        9, 0x02, 71, 0, 2, 1, 0, 0x80, 100,
        /* Interface 0, alt 0, 2 EPs */
        9, 0x04, 0, 0, 2, 0xFF, 0, 0, 0,
        7, 0x05, 0x01, 0x02, 64, 0, 0,
        7, 0x05, 0x81, 0x02, 64, 0, 0,
        /* Interface 0, alt 1, 2 EPs */
        9, 0x04, 0, 1, 2, 0xFF, 0, 0, 0,
        7, 0x05, 0x02, 0x02, 64, 0, 0,
        7, 0x05, 0x82, 0x02, 64, 0, 0,
        /* Interface 1, alt 0, 1 EP */
        9, 0x04, 1, 0, 1, 0x03, 0, 0, 0,
        7, 0x05, 0x83, 0x03, 64, 0, 10,
    };
    usbh_raw_dev_info_t d;
    memset(&d, 0, sizeof(d));
    d.daddr = daddr;
    d.vid = vid;
    d.pid = pid;
    d.num_itf = 2;
    d.hub_addr = hub_addr;
    d.hub_port = hub_port;
    d.idx_prod = 2;
    d.cfg_desc_len = sizeof(cfg);
    memcpy(d.cfg_desc, cfg, sizeof(cfg));
    return d;
}

static mock_xfer_t *find_pending_xfer(uint8_t daddr, uint8_t ep) {
    for (int i = 0; i < 16; i++) {
        if (m_xfers[i].pending && m_xfers[i].daddr == daddr && m_xfers[i].ep_addr == ep) {
            return &m_xfers[i];
        }
    }
    return NULL;
}

/* ---- Tests ------------------------------------------------------------- */

static void test_mount_gen_invalidation(void) {
    mock_reset();
    usbh_raw_dev_info_t d1 = make_composite_dev(1, 0x5FC9, 0x0063, 5, 2);
    usbh_core_on_mount(&d1);

    CHECK(m_ev_n == 1 && m_evs[0].ev.kind == USBH_EV_ATTACH, "attach event emitted");
    uint32_t h1 = m_evs[0].ev.dev_handle;
    CHECK((h1 & 0xFFu) == 1u && (h1 >> 8) == 1u, "handle1 encodes mount_gen=1 daddr=1");

    usbh_dev_info_t info;
    CHECK(usbh_core_dev_info(h1, &info) == USBH_OK, "dev_info succeeds for h1");
    CHECK(info.vid == 0x5FC9 && info.pid == 0x0063 && info.hub_addr == 5 && info.hub_port == 2,
          "topology and VID/PID match");

    uint8_t cfg_out[128];
    int clen = usbh_core_get_config_desc(h1, cfg_out, sizeof(cfg_out));
    CHECK(clen == 71 && cfg_out[1] == 0x02, "cached raw config desc returned");

    /* Unmount and replug on SAME daddr=1 -> handle must change and h1 must fail */
    usbh_core_on_umount(1);
    CHECK(m_ev_n == 2 && m_evs[1].ev.kind == USBH_EV_DETACH && m_evs[1].ev.dev_handle == h1,
          "detach event carries h1");
    CHECK(usbh_core_dev_info(h1, &info) == USBH_ENODEV, "h1 invalid after detach");

    usbh_core_on_mount(&d1);
    uint32_t h2 = m_evs[2].ev.dev_handle;
    CHECK((h2 & 0xFFu) == 1u && h2 != h1, "replug on same daddr gets new mount_gen handle");
    CHECK(usbh_core_dev_info(h1, &info) == USBH_ENODEV, "stale h1 rejected after replug");
    CHECK(usbh_core_dev_info(h2, &info) == USBH_OK, "new h2 valid");

    CHECK(usbh_core_reset_device(h2) == USBH_OK && m_reset_calls == 1 &&
          m_last_reset_hub == 5 && m_last_reset_port == 2, "reset passes hub path");
}

static void test_interface_ownership_exclusivity(void) {
    mock_reset();
    int modA = 1, modB = 2;
    usbh_raw_dev_info_t d = make_composite_dev(2, 0x0483, 0x5750, 0, 0);
    usbh_core_on_mount(&d);
    uint32_t h = m_evs[0].ev.dev_handle;

    CHECK(usbh_core_claim_interface(&modA, h, 0) == USBH_OK, "modA claims itf 0");
    CHECK(m_open_ep_calls == 2, "alt-0 endpoints (0x01, 0x81) opened");
    CHECK(usbh_core_claim_interface(&modA, h, 0) == USBH_OK, "same owner claim is idempotent");
    CHECK(usbh_core_claim_interface(&modB, h, 0) == USBH_EBUSY, "modB refused on itf 0");
    CHECK(usbh_core_claim_interface(&modB, h, 1) == USBH_OK, "modB claims itf 1 on same composite dev");
    CHECK(usbh_core_claimed_mask(h) == 0x03u, "claimed_mask reflects both interfaces");

    /* modB cannot submit transfer on modA's endpoint */
    uint8_t buf[16] = {0};
    CHECK(usbh_core_xfer(&modB, h, 0x01, buf, 8, 500, 1) == USBH_EBUSY, "modB blocked from modA ep");
    CHECK(usbh_core_release_interface(&modB, h, 0) == USBH_EBUSY, "modB cannot release modA itf");

    /* Release frees itf 0 for modB */
    CHECK(usbh_core_release_interface(&modA, h, 0) == USBH_OK, "modA releases itf 0");
    CHECK(usbh_core_claim_interface(&modB, h, 0) == USBH_OK, "modB now claims itf 0");
}

static void test_serialized_control_queue(void) {
    mock_reset();
    int modA = 1;
    usbh_raw_dev_info_t d = make_composite_dev(1, 0x5FC9, 0x0063, 0, 0);
    usbh_core_on_mount(&d);
    uint32_t h = m_evs[0].ev.dev_handle;
    CHECK(usbh_core_claim_interface(&modA, h, 0) == USBH_OK, "claim itf 0");

    /* Queue 3 control transfers back-to-back: get_string, set_interface(alt=1), raw control */
    CHECK(usbh_core_get_string(&modA, h, 2, 0x0409, 101) == USBH_OK, "enqueue get_string");
    CHECK(usbh_core_set_interface(&modA, h, 0, 1, 102) == USBH_OK, "enqueue set_interface");
    usbh_setup_t setup = { 0xC0, 0x42, 0, 0, 4 };
    CHECK(usbh_core_control_xfer(&modA, h, &setup, NULL, 1000, 103) == USBH_OK, "enqueue raw ctrl");

    /* Only 1 transfer should be submitted at a time! */
    usbh_core_poll();
    CHECK(m_ctrl_submits == 1 && m_ctrl_pending, "exactly 1 control transfer in flight");

    /* Complete get_string with UTF-16LE "KM003C" */
    uint8_t str_desc[] = { 14, 0x03, 'K',0, 'M',0, '0',0, '0',0, '3',0, 'C',0 };
    memcpy(m_ctrl_buf, str_desc, sizeof(str_desc));
    m_ctrl_pending = false;
    usbh_core_on_ctrl_done(m_ctrl_token, 1, USBH_OK, sizeof(str_desc), m_now_us);
    CHECK(m_ev_n == 2 && m_evs[1].ev.kind == USBH_EV_CTRL_DONE && m_evs[1].ev.tag == 101,
          "get_string completed with CTRL_DONE");
    CHECK(m_evs[1].data_len == 6 && memcmp(m_evs[1].data, "KM003C", 6) == 0,
          "UTF-16LE decoded to UTF-8");

    /* Next poll dispatches SET_INTERFACE(alt=1) */
    m_open_ep_calls = 0;
    usbh_core_poll();
    CHECK(m_ctrl_submits == 2 && m_ctrl_setup[1] == 0x0Bu && m_ctrl_setup[2] == 1,
          "second queued ctrl is SET_INTERFACE(alt=1)");
    m_ctrl_pending = false;
    usbh_core_on_ctrl_done(m_ctrl_token, 1, USBH_OK, 0, m_now_us);
    CHECK(m_open_ep_calls == 2 && m_last_open_ep_addr == 0x82,
          "SET_INTERFACE reopened alt-1 endpoints (0x02, 0x82)");

    /* Next poll dispatches raw control xfer -> completes with XFER_DONE */
    usbh_core_poll();
    CHECK(m_ctrl_submits == 3 && m_ctrl_setup[1] == 0x42, "third queued ctrl dispatched");
    uint8_t reply[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    memcpy(m_ctrl_buf, reply, 4);
    m_ctrl_pending = false;
    usbh_core_on_ctrl_done(m_ctrl_token, 1, USBH_OK, 4, m_now_us);
    CHECK(m_evs[m_ev_n - 1].ev.kind == USBH_EV_XFER_DONE && m_evs[m_ev_n - 1].ev.tag == 103 &&
          memcmp(m_evs[m_ev_n - 1].data, reply, 4) == 0,
          "raw control_xfer completes with XFER_DONE and data");
}

static void test_timeout_abort_and_dead_cutoff(void) {
    mock_reset();
    int modA = 1;
    usbh_raw_dev_info_t d = make_composite_dev(1, 0x5FC9, 0x0063, 0, 0);
    usbh_core_on_mount(&d);
    uint32_t h = m_evs[0].ev.dev_handle;
    usbh_core_claim_interface(&modA, h, 0);

    /* Timeout must abort via usbh_ll_abort_xfer and drop late completion */
    uint8_t rx[64] = {0};
    CHECK(usbh_core_xfer(&modA, h, 0x81, rx, 64, 100, 200) == USBH_OK, "submit IN xfer");
    mock_xfer_t *mx = find_pending_xfer(1, 0x81);
    CHECK(mx != NULL, "mock sees pending IN xfer");
    uintptr_t stale_tok = mx->token;

    m_now_us += 150000ull; /* +150 ms > 100 ms deadline */
    usbh_core_poll();
    CHECK(m_abort_calls == 1 && m_last_abort_ep == 0x81, "timeout called usbh_ll_abort_xfer");
    CHECK(m_evs[m_ev_n - 1].ev.kind == USBH_EV_XFER_DONE &&
          m_evs[m_ev_n - 1].ev.status == USBH_ETIMEDOUT &&
          m_evs[m_ev_n - 1].ev.tag == 200, "timeout delivered ETIMEDOUT");

    /* Late completion with stale token must be ignored! */
    int ev_before = m_ev_n;
    usbh_core_on_xfer_done(stale_tok, 1, 0x81, USBH_OK, 32, m_now_us);
    CHECK(m_ev_n == ev_before, "stale completion dropped");

    /* Dead-endpoint cutoff after USBH_DEAD_XFER_LIMIT (8) consecutive EIO failures */
    for (uint32_t k = 0; k < USBH_DEAD_XFER_LIMIT; k++) {
        CHECK(usbh_core_xfer(&modA, h, 0x81, rx, 64, 500, 300 + k) == USBH_OK, "submit before dead cutoff");
        mx = find_pending_xfer(1, 0x81);
        mx->pending = false;
        usbh_core_on_xfer_done(mx->token, 1, 0x81, USBH_EIO, 0, m_now_us);
    }
    CHECK(usbh_core_xfer(&modA, h, 0x81, rx, 64, 500, 999) == USBH_ENODEV,
          "9th transfer refused by dead-endpoint cutoff");
    usbh_core_stats_t st;
    usbh_core_stats(&st);
    CHECK(st.dead_cutoffs == 1, "dead_cutoffs stat incremented");

    /* CLEAR_HALT clears ep_dead */
    CHECK(usbh_core_clear_halt(&modA, h, 0x81, 400) == USBH_OK, "clear_halt enqueued");
    usbh_core_poll();
    m_ctrl_pending = false;
    usbh_core_on_ctrl_done(m_ctrl_token, 1, USBH_OK, 0, m_now_us);
    CHECK(usbh_core_xfer(&modA, h, 0x81, rx, 64, 500, 401) == USBH_OK,
          "transfers work again after clear_halt");
}

static void test_intr_stream_and_backoff(void) {
    mock_reset();
    int modA = 1;
    usbh_raw_dev_info_t d = make_composite_dev(1, 0x0483, 0x5750, 0, 0);
    usbh_core_on_mount(&d);
    uint32_t h = m_evs[0].ev.dev_handle;
    usbh_core_claim_interface(&modA, h, 1);

    CHECK(usbh_core_intr_stream(&modA, h, 0x83, 64, true, 500) == USBH_OK, "enable intr stream");
    usbh_core_poll();
    mock_xfer_t *mx = find_pending_xfer(1, 0x83);
    CHECK(mx != NULL, "stream armed first IN transfer");

    /* Good report delivers data + timestamp and auto-rearms on next poll */
    mx->buf[0] = 0x55; mx->buf[1] = 0xAA;
    mx->pending = false;
    usbh_core_on_xfer_done(mx->token, 1, 0x83, USBH_OK, 2, m_now_us + 100);
    CHECK(m_evs[m_ev_n - 1].ev.kind == USBH_EV_XFER_DONE &&
          m_evs[m_ev_n - 1].ev.tag == 500 &&
          m_evs[m_ev_n - 1].data[0] == 0x55 && m_evs[m_ev_n - 1].data[1] == 0xAA,
          "stream delivered report");

    /* 8 consecutive zero-length reports engage 1 s backoff */
    for (uint32_t k = 0; k < USBH_DEAD_XFER_LIMIT; k++) {
        usbh_core_poll();
        mx = find_pending_xfer(1, 0x83);
        CHECK(mx != NULL, "stream re-armed during dead-poll window");
        mx->pending = false;
        usbh_core_on_xfer_done(mx->token, 1, 0x83, USBH_OK, 0, m_now_us);
    }
    usbh_core_poll();
    CHECK(find_pending_xfer(1, 0x83) == NULL, "stream backed off after 8 dead polls");

    /* After 1 s backoff expires, stream retries once */
    m_now_us += USBH_INTR_BACKOFF_US + 1000ull;
    usbh_core_poll();
    CHECK(find_pending_xfer(1, 0x83) != NULL, "stream retried after 1 s backoff");
}

static void test_over_limit_and_unload_auto_abort(void) {
    mock_reset();
    int modA = 1;
    uint32_t handles[CONFIG_USBH_MAX_DEVICES];
    for (int i = 0; i < CONFIG_USBH_MAX_DEVICES; i++) {
        usbh_raw_dev_info_t d = make_composite_dev((uint8_t)(i + 1), 0x1234, (uint16_t)(i + 1), 0, 0);
        usbh_core_on_mount(&d);
        handles[i] = m_evs[m_ev_n - 1].ev.dev_handle;
    }
    /* One more device beyond CONFIG_USBH_MAX_DEVICES triggers OVER_LIMIT */
    usbh_raw_dev_info_t extra = make_composite_dev((uint8_t)(CONFIG_USBH_MAX_DEVICES + 1), 0x9999, 0x0001, 0, 0);
    usbh_core_on_mount(&extra);
    CHECK(m_evs[m_ev_n - 1].ev.kind == USBH_EV_OVER_LIMIT && m_evs[m_ev_n - 1].vid == 0x9999,
          "over-limit device emits USBH_EV_OVER_LIMIT");

    /* Claim interfaces, submit xfer + stream + ctrl, then call release_owner (simulating PEX unload/slice) */
    uint32_t h0 = handles[0];
    CHECK(usbh_core_claim_interface(&modA, h0, 0) == USBH_OK, "claim itf 0");
    CHECK(usbh_core_claim_interface(&modA, h0, 1) == USBH_OK, "claim itf 1");
    uint8_t rx[64] = {0};
    CHECK(usbh_core_xfer(&modA, h0, 0x81, rx, 64, 2000, 700) == USBH_OK, "submit bulk xfer");
    CHECK(usbh_core_intr_stream(&modA, h0, 0x83, 64, true, 701) == USBH_OK, "start intr stream");
    usbh_core_poll();
    CHECK(usbh_core_get_string(&modA, h0, 2, 0x0409, 702) == USBH_OK, "queue ctrl");
    usbh_core_poll();

    int aborts_before = m_abort_calls;
    usbh_core_release_owner(&modA);
    CHECK(m_abort_calls >= aborts_before + 3, "unload aborted bulk + stream + active ctrl");
    CHECK(usbh_core_claimed_mask(h0) == 0, "unload released all interfaces");

    /* VBUS non-blocking scheduled cycle */
    CHECK(usbh_core_vbus_cycle(250) == USBH_OK && !m_vbus_on, "vbus_cycle turns VBUS off immediately");
    m_now_us += 200000ull;
    usbh_core_poll();
    CHECK(!m_vbus_on, "vbus stays off before off_ms");
    m_now_us += 60000ull;
    usbh_core_poll();
    CHECK(m_vbus_on, "vbus turns back on automatically after off_ms");
}

int main(void) {
    test_mount_gen_invalidation();
    test_interface_ownership_exclusivity();
    test_serialized_control_queue();
    test_timeout_abort_and_dead_cutoff();
    test_intr_stream_and_backoff();
    test_over_limit_and_unload_auto_abort();

    printf("usbh_core_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
