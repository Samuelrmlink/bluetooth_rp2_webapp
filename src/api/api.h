#ifndef BTGW_API_H
#define BTGW_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "api/pipe_sub.h"

/* True when THIS boot followed a watchdog reset, i.e. the previous boot's main
 * loop stopped running. Set once in main() and reported by sys.info, because a
 * device reached over WireGuard has no RTT for anyone to read. A debugger
 * reset sets it too, so it only means something when the board rebooted on
 * its own. */
extern bool boot_after_watchdog;

/* Reply sink: exactly http.c's ws_reply_line, passed in so the API layer never
 * includes the transport. */
typedef void (*api_reply_fn)(const char *line, void *ctx);

/* One inbound WebSocket text frame. Parses the envelope, dispatches to the
 * module registry, and writes a reply through `reply`. */
void api_handle_text(const char *text, api_reply_fn reply, void *ctx);

/* Dispatch one RPC op directly (built-in -> PEX -> Lua) under `origin` pipe identity. */
void api_dispatch_op(pipe_ref_t origin, const char *op, const char *params,
                     api_reply_fn reply, void *ctx, long id);

/* Emit an unsolicited Class 3 core event to every subscribed client:
 *   {"evt":"<topic>","data":<json>}
 * `json` must already be a valid JSON value. */
void api_emit(const char *topic, const char *json);
int api_emit_status(const char *topic, const char *json);
int api_emit_core_status(uint16_t core_bit, pipe_rate_t rate, const char *topic, const char *json);

/* Emit a Class 3 PEX module event attributed to catalog (mod_slot, ev_id). */
int api_emit_pex_status(int mod_slot, int ev_id, pipe_rate_t rate, const char *topic, const char *json);
bool api_any_wants_pex(int mod_slot, int ev_id);
void api_rebind_all_subs(void);

/* Originating-pipe context during RPC dispatch + Class 2 targeted async reply.
 * Returns true if delivered to the live originating pipe, false if closed/inactive. */
pipe_ref_t api_current_pipe(void);
long api_current_rpc_id(void);
bool api_emit_to(pipe_ref_t origin, long rid, const char *topic, const char *json);
bool api_send_line_to(pipe_ref_t origin, const char *line);

/* Broadcast an already-formatted JSON event line to all active transports
 * (HTTP WebSocket, BLE NUS, Serial), filtered by each client's topic mask. */
void api_emit_raw(const char *line);

/* Broadcast an already-formatted JSON event line to non-HTTP transports
 * (BLE NUS, Serial) when `topic_bit` matches their subscription mask. */
void api_emit_raw_slow(uint16_t topic_bit, const char *line);

/* Parse params for sys.sub (is_unsub=false) or sys.unsub (is_unsub=true).
 * Updates *out_mask from cur_mask; returns false on malformed/missing params. */
bool api_parse_sub_params(const char *params, bool is_unsub, uint16_t cur_mask, uint16_t *out_mask);

/* Locate the "params":{...} subobject in a request JSON frame, or "{}" if absent. */
const char *api_json_params(const char *json);

/* True once a sys.reboot has been asked for and its grace period is over:
 * the main loop then resets the board. */
bool api_reboot_due(void);
/* The same reboot, asked for from inside the firmware (fs_migrate.c). */
void api_reboot_in(uint32_t ms);

#include "api/json_escape.h"

/* One shared scratch buffer for building large JSON results (a GATT tree, a
 * scan listing, a script listing). Safe to share because every caller runs
 * from the single cooperative loop, one at a time, and each fills and hands it
 * off within the call -- the same reasoning that makes these buffers static in
 * the first place. Four private copies of this size would cost ~36 KB for no
 * benefit. */
char  *api_scratch(void);
size_t api_scratch_size(void);

#endif
