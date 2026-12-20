#ifndef BTGW_LAUNCH_H
#define BTGW_LAUNCH_H

#include <stdbool.h>
#include <stddef.h>

/*
 * One boot list for Lua scripts and PEX apps (cfg/launch.json).
 *
 * launch_boot() runs once, after boot_after_watchdog is known and before
 * watchdog_enable(). A normal boot, a power cycle, and a reboot that
 * launch_mark_requested() noted all arm watchdog scratch 2 and start the
 * list. A second reset before the main loop has been healthy for about a
 * second finds that arm and is safe mode: nothing starts. An unsolicited
 * watchdog reset clears the arm and starts nothing, so the reboot after it
 * is an ordinary one. A power cycle clears the scratch, so it is not safe
 * mode. scratch[3] holds the requested-reboot mark. scratch[4..7] belong
 * to the SDK reboot path.
 *
 * launch_poll() is the only starter. Each entry in cfg/launch.json carries
 * its own trigger ("boot", "wifi", "wireguard", "meshtastic", or "none") so
 * different modules can start concurrently as their respective gates open.
 * Wi-Fi and WireGuard entries may also enable stop_on_loss, which monitors
 * debounced link state (configurable up_ms / down_ms / cooldown_ms in
 * gates_cfg) to stop and unload the entry on sustained condition loss and
 * restart it once the condition recovers past cooldown.
 * Enabled entries start one at a time. The next entry waits until the one
 * just started has no connection attempt in flight and its negotiation has
 * gone quiet, so two programs do not call le_connect together. A non-BLE
 * entry (no scan or connect within the initial gap) settles quickly; a BLE
 * program that never connects, or a link that never finishes, gives up that
 * wait rather than holding the rest of the list. The old cfg/autostart.json
 * and cfg/pex_autostart.json timers do not start anything. They are the list
 * only while cfg/launch.json is absent.
 */

void launch_boot(void);

/* Call immediately before a reboot this firmware asked for (the settings
 * button, MCUmgr os reset). The next boot still looks like a watchdog reset
 * and runs the list. An unsolicited watchdog timeout does not call this. */
void launch_mark_requested(void);
void launch_poll(void);

/* True on the safe-mode boot (a second reset), for sys.info. */
bool launch_safe_mode(void);
/* True when the previous reboot was requested (sys.reboot / MCUmgr reset). */
bool launch_was_requested(void);

/* Extra Bluetooth hold while at least one unstarted WireGuard entry is
 * waiting on its gate and no active "boot" or "wifi" entry exists in the
 * list. The Wi-Fi grace is unchanged. Meshtastic does not hold the radio.
 * Launch now and a skipped boot leave this false. */
bool launch_radio_hold(void);

size_t launch_status_json(char *dst, size_t cap);

/* Debounced Wi-Fi / WireGuard gate states (used by BLE discovery policy). */
bool launch_gate_wifi_up(void);
bool launch_gate_wg_up(void);

#endif
