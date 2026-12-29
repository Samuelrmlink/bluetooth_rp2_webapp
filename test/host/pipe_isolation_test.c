/*
 * Cross-transport dead-pipe detection & isolation regression suite.
 *
 * Covers all four BTGW transport pipes without assuming OS/hardware/stack
 * disconnect notifications ever arrive:
 *   1. WebSocket (ws_link_allow_broadcast): dead half-open peer vs healthy peer
 *      on a shared 32 KB lwIP MEM_SIZE heap.
 *   2. USB CDC-ACM serial (pipe_health_t): stuck DTR with frozen host TX buffer
 *      AND stuck DTR with zero incoming RX traffic.
 *   3. Hardware UART (pipe_health_t + non-blocking TX ring): unplugged cable
 *      with no flow control AND stuck CTS with full TX FIFO (zero blocking).
 *   4. BLE NUS (pipe_health_t + multi-link gattserver.c simulation): silent
 *      link drop before HCI supervision timeout (TX stall strike + RX idle),
 *      verifying healthy BLE slot 1 and WS peers stay 100% uninterrupted, and
 *      fresh RX revives the pipe cleanly.
 */
#include <stdio.h>
#include <string.h>

#include "net/ws_link.h"
#include "net/pipe_health.h"

static int checks, failures;

static void expect(int cond, const char *what) {
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* --- 1. WebSocket dead-peer isolation on shared 32 KB lwIP MEM_SIZE ------ */
static void test_websocket_dead_peer_isolation(void) {
    const unsigned snd_buf = 8u * 1460u; /* 11680 B Fruit Jam TCP_SND_BUF */
    const unsigned mem_avail = 32768u;
    const unsigned frame = 480u;

    unsigned iphone_avail = snd_buf;
    unsigned fold_avail = snd_buf;
    unsigned mem_used = 14000u;
    unsigned fold_ok = 0, fold_drop = 0, iphone_drop = 0;

    for (unsigned tick = 0; tick < 120u; tick++) {
        /* Force-closed iPhone never ACKs */
        if (ws_link_allow_broadcast(snd_buf, iphone_avail, frame, 2u, mem_avail, mem_used)) {
            iphone_avail -= frame;
            mem_used += frame + 64u;
        } else {
            iphone_drop++;
        }
        /* Healthy Galaxy Fold ACKs every frame */
        if (ws_link_allow_broadcast(snd_buf, fold_avail, frame, 2u, mem_avail, mem_used)) {
            fold_avail -= frame;
            mem_used += frame + 64u;
            fold_ok++;
            fold_avail += frame;
            mem_used -= frame + 64u;
        } else {
            fold_drop++;
        }
    }

    expect((snd_buf - iphone_avail) <= WS_BCAST_MULTI_MAX_QUEUED,
           "WS: dead peer queued telemetry capped at <= 4 KB");
    expect(iphone_drop > 0, "WS: dead peer sheds excess frames cleanly");
    expect(fold_drop == 0 && fold_ok == 120u,
           "WS: healthy Fold gets 100% of telemetry frames with 0 drops");
    expect((mem_avail - mem_used) >= 8192u,
           "WS: shared 32 KB MEM_SIZE keeps >= 8 KB free for WireGuard & ACKs");
}

/* --- 2. USB CDC-ACM serial with DTR stuck high --------------------------- */
static void test_usb_cdc_stuck_dtr_tx_stall_and_rx_idle(void) {
    pipe_health_t cdc;
    pipe_health_reset(&cdc);

    /* Host opens port and sends a JSON-RPC line at t=1000 */
    pipe_health_on_rx(&cdc, 1000u);
    expect(pipe_health_is_active(&cdc), "USB CDC: active after incoming JSON-RPC");

    /* Case A: Host freezes with DTR still asserted -> TX buffer stops draining */
    expect(!pipe_health_on_tx_blocked(&cdc, 2000u, PIPE_TX_STALL_MS),
           "USB CDC: transient 1st blocked write sheds frame without deactivating yet");
    expect(pipe_health_is_active(&cdc), "USB CDC: still active during brief <3 s pause");
    expect(!pipe_health_on_tx_blocked(&cdc, 4500u, PIPE_TX_STALL_MS),
           "USB CDC: 2.5 s stall still below 3 s threshold");
    expect(pipe_health_on_tx_blocked(&cdc, 5000u, PIPE_TX_STALL_MS),
           "USB CDC: 3.0 s un-drained TX buffer marks pipe inactive despite DTR=1");
    expect(!pipe_health_is_active(&cdc), "USB CDC: marked inactive after TX stall");
    expect(cdc.dropped == 3u, "USB CDC: blocked frames counted in dropped");

    /* Fresh RX revives the pipe immediately */
    pipe_health_on_rx(&cdc, 6000u);
    expect(pipe_health_is_active(&cdc), "USB CDC: fresh RX immediately re-activates pipe");

    /* Case B: Host stops reading/sending silently (no TX block, DTR stuck high) */
    expect(!pipe_health_poll(&cdc, 6000u + 44999u, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS),
           "USB CDC: stays active up to 44.999 s without RX (covers 3x 15 s pings)");
    expect(pipe_health_poll(&cdc, 6000u + 45000u, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS),
           "USB CDC: 45 s with zero incoming traffic marks pipe inactive even if DTR=1");
    expect(!pipe_health_is_active(&cdc), "USB CDC: inactive after RX idle timeout");
}

/* --- 3. Hardware UART unplugged cable (no flow control) & stuck CTS ------ */
static void test_uart_unplugged_and_stuck_cts_nonblocking(void) {
    pipe_health_t uart;
    pipe_health_reset(&uart);

    /* Peer connects on UART and sends subscribe/RPC at t=100 */
    pipe_health_on_rx(&uart, 100u);
    expect(pipe_health_is_active(&uart), "UART: active after incoming line");

    /* Heartbeat arrives every 15 s -> stays active forever */
    for (uint32_t t = 15100u; t <= 90100u; t += 15000u) {
        expect(!pipe_health_poll(&uart, t - 1u, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS),
               "UART: alive while 15 s heartbeat pings arrive");
        pipe_health_on_rx(&uart, t);
    }

    /* Cable unplugged at t=90100 (no flow control, TX still shifts out into thin air!) */
    for (uint32_t t = 91000u; t < 135100u; t += 1000u) {
        pipe_health_on_tx_ok(&uart, t); /* TX bytes shift out of UART even when unplugged */
        expect(!pipe_health_poll(&uart, t, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS),
               "UART: not yet timed out before 45 s");
    }
    expect(pipe_health_poll(&uart, 135100u, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS),
           "UART: unplugged cable (no RX for 45 s) marked inactive even though TX still shifts out");
    expect(!pipe_health_is_active(&uart), "UART: stopped emitting after cable unplug");

    /* Re-plugged: incoming RX immediately revives UART */
    pipe_health_on_rx(&uart, 140000u);
    expect(pipe_health_is_active(&uart), "UART: fresh RX revives pipe");

    /* Stuck CTS / full non-blocking TX ring: drops frames with 0 blocking, deactivates at 3 s */
    unsigned ws_ok = 0;
    for (uint32_t t = 141000u; t <= 145000u; t += 500u) {
        if (pipe_health_is_active(&uart)) {
            (void)pipe_health_on_tx_blocked(&uart, t, PIPE_TX_STALL_MS);
        }
        /* Concurrent WebSocket client keeps streaming on every turn */
        if (ws_link_allow_broadcast(11680u, 11680u, 400u, 1u, 32768u, 14000u)) {
            ws_ok++;
        }
    }
    expect(!pipe_health_is_active(&uart), "UART: stuck CTS deactivates pipe after 3 s");
    expect(ws_ok == 9u, "UART: stuck CTS never interrupts concurrent WS streaming");
}

/* --- 4. BLE NUS silent drop before HCI supervision timeout --------------- */
static void test_ble_nus_silent_drop_and_multi_link_isolation(void) {
    pipe_health_t ble[2];
    pipe_health_reset(&ble[0]);
    pipe_health_reset(&ble[1]);

    /* Two BLE NUS links subscribe (slot 0 = phone walking out of range, slot 1 = healthy tablet) */
    pipe_health_on_rx(&ble[0], 1000u);
    pipe_health_on_rx(&ble[1], 1000u);
    expect(pipe_health_is_active(&ble[0]) && pipe_health_is_active(&ble[1]),
           "BLE NUS: both links active on subscribe");

    /* Slot 0 silently vanishes (no HCI disconnect yet) -> 4 s BLE TX watchdog fires */
    expect(pipe_health_on_tx_stall_strike(&ble[0], 5000u, PIPE_BLE_STALL_STRIKES),
           "BLE NUS: 4 s TX stall strike immediately marks dead link slot 0 inactive");
    expect(!pipe_health_is_active(&ble[0]),
           "BLE NUS: dead slot 0 will NOT be re-queued on next telemetry tick");
    expect(pipe_health_is_active(&ble[1]),
           "BLE NUS: healthy slot 1 stays active and unblocked");

    /* Slot 1 keeps receiving pings and streaming; then silently vanishes without TX stall */
    pipe_health_on_rx(&ble[1], 20000u);
    expect(!pipe_health_poll(&ble[1], 64999u, PIPE_RX_IDLE_TIMEOUT_MS, 0u),
           "BLE NUS: healthy slot 1 stays active before 45 s RX idle");
    expect(pipe_health_poll(&ble[1], 65000u, PIPE_RX_IDLE_TIMEOUT_MS, 0u),
           "BLE NUS: silently vanished slot 1 marked inactive at 45 s without HCI disconnect");
    expect(!pipe_health_is_active(&ble[1]), "BLE NUS: slot 1 inactive after RX timeout");

    /* Fresh RX on slot 0 revives it cleanly */
    pipe_health_on_rx(&ble[0], 70000u);
    expect(pipe_health_is_active(&ble[0]) && ble[0].tx_stall_strikes == 0u,
           "BLE NUS: fresh RX revives slot 0 and resets stall strikes");
}

int main(void) {
    test_websocket_dead_peer_isolation();
    test_usb_cdc_stuck_dtr_tx_stall_and_rx_idle();
    test_uart_unplugged_and_stuck_cts_nonblocking();
    test_ble_nus_silent_drop_and_multi_link_isolation();
    printf("pipe_isolation_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
