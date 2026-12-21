/* Host unit test for shared src/net/wg_cfg.c (config parser, Base64, TAI64N, confirm window). */
#include <stdio.h>
#include <string.h>

#include "net/wg_cfg.h"

static int checks, failed;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

int main(void) {
    /* 1. Base64 decode of 32-byte key */
    uint8_t key[32];
    const char *good_b64 = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=";
    CHECK(wg_b64_decode32(good_b64, key), "valid 32-byte base64 decodes");
    bool seq_ok = true;
    for (int i = 0; i < 32; i++) { if (key[i] != (uint8_t)i) { seq_ok = false; } }
    CHECK(seq_ok, "decoded bytes match 0..31");
    CHECK(!wg_b64_decode32("short", key), "short base64 rejected");
    CHECK(!wg_b64_decode32("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=AAAA", key), "bad char/len rejected");
    CHECK(!wg_b64_decode32("!!!!", key), "non-base64 rejected");
    CHECK(!wg_b64_decode32(NULL, key), "NULL input rejected");

    /* 2. Config parser: valid full config */
    wg_cfg_raw_t cfg;
    const char *err = NULL;
    const char *json_full =
        "{"
        "\"private_key\":\"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=\","
        "\"peer_public_key\":\"ICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgICA=\","
        "\"preshared_key\":\"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=\","
        "\"address\":\"10.255.255.30\","
        "\"netmask\":\"255.255.255.0\","
        "\"endpoint\":\"203.0.113.7\","
        "\"endpoint_port\":51821,"
        "\"listen_port\":51822,"
        "\"keepalive\":20"
        "}";
    CHECK(wg_cfg_parse_json(json_full, &cfg, &err), "full config parses");
    CHECK(cfg.present && cfg.have_psk, "present and psk set");
    CHECK(cfg.address[0] == 10 && cfg.address[3] == 30, "address parsed");
    CHECK(cfg.endpoint[0] == 203 && cfg.endpoint[3] == 7, "endpoint parsed");
    CHECK(cfg.endpoint_port == 51821 && cfg.listen_port == 51822 && cfg.keepalive == 20, "ports and keepalive");
    CHECK(cfg.probe_ip[0] == 10 && cfg.probe_ip[1] == 255 && cfg.probe_ip[2] == 255 && cfg.probe_ip[3] == 1,
          "default probe_ip is first host of subnet");

    /* 3. probe_ip == address disables probe */
    const char *json_self_probe =
        "{"
        "\"private_key\":\"k1\",\"peer_public_key\":\"k2\","
        "\"address\":\"10.9.0.1\",\"endpoint\":\"1.2.3.4\""
        "}";
    CHECK(wg_cfg_parse_json(json_self_probe, &cfg, &err), "minimal config parses with defaults");
    CHECK(cfg.endpoint_port == WG_DEFAULT_PORT && cfg.keepalive == WG_DEFAULT_KEEPALIVE, "default port & keepalive");
    CHECK(cfg.probe_ip[0] == 0 && cfg.probe_ip[3] == 0, "probe_ip disabled when equal to own address");

    /* 4. Reject invalid configs and scrub private key buffer */
    CHECK(!wg_cfg_parse_json("{\"private_key\":\"secret\",\"address\":\"10.0.0.2\",\"endpoint\":\"1.2.3.4\"}", &cfg, &err),
          "missing peer_public_key rejected");
    CHECK(cfg.private_key[0] == '\0' && !cfg.present, "failed parse scrubs private_key");
    CHECK(!wg_cfg_parse_json("{\"private_key\":\"k1\",\"peer_public_key\":\"k2\",\"address\":\"10.0.0.2\",\"endpoint\":\"vpn.example.com\"}", &cfg, &err),
          "DNS endpoint rejected");
    CHECK(!wg_cfg_parse_json("{\"private_key\":\"k1\",\"peer_public_key\":\"k2\",\"preshared_key\":\"bad\",\"address\":\"10.0.0.2\",\"endpoint\":\"1.2.3.4\"}", &cfg, &err),
          "bad preshared_key rejected");

    /* 5. TAI64N monotonic encoding across boot epochs & >49.7d uptime */
    uint8_t t1[12], t2[12], t3[12];
    wg_tai64n_encode(1000000ULL, 1ULL << WG_EPOCH_SHIFT, t1);
    wg_tai64n_encode(2500000ULL, 1ULL << WG_EPOCH_SHIFT, t2);
    wg_tai64n_encode(0ULL,       2ULL << WG_EPOCH_SHIFT, t3);
    CHECK(memcmp(t1, t2, 12) < 0, "TAI64N advances within boot");
    CHECK(memcmp(t2, t3, 12) < 0, "TAI64N strictly increases across boot epoch bump");
    CHECK(t1[0] == 0x40, "TAI64N 2^62 epoch marker");

    /* 6. Confirmation window logic (including 32-bit sys_now wrap) */
    CHECK(!wg_confirm_window_ok(0, 1000, true, 1000, 1001), "keepalive=0 never confirmed");
    CHECK(!wg_confirm_window_ok(25, 0, false, 0, 5000), "no rx and no keypair -> unconfirmed");
    CHECK(wg_confirm_window_ok(25, 0, true, 10000, 10000 + 37999), "fresh handshake confirmed inside 38s window");
    CHECK(!wg_confirm_window_ok(25, 0, true, 10000, 10000 + 38000), "expired at exactly keepalive+13s");
    CHECK(wg_confirm_window_ok(25, 0xFFFFF000u, false, 0, 0xFFFFF000u + 30000u), "confirmed across 32-bit wrap");
    CHECK(!wg_confirm_window_ok(25, 0xFFFFF000u, false, 0, 0xFFFFF000u + 39000u), "expired across 32-bit wrap");

    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
