/* KM003C async .mencrypt DFU Flasher state machine interface. */
#ifndef KM003C_DFU_H
#define KM003C_DFU_H

#include <stddef.h>
#include <stdint.h>

enum km_dfu_state {
    KM_DFU_IDLE = 0,
    KM_DFU_PARSE_FILE,
    KM_DFU_JUMPING,
    KM_DFU_WAIT_BOOT,
    KM_DFU_SETTLE,
    KM_DFU_BOOT_CONNECT,
    KM_DFU_BOOT_HEAD,
    KM_DFU_BOOT_ERASE_ARM,
    KM_DFU_WRITING,
    KM_DFU_VERIFYING,
    KM_DFU_REBOOTING,
    KM_DFU_DONE,
    KM_DFU_ERROR,
};

struct km003c_dev;

void km003c_dfu_init(void);
void km003c_dfu_deinit(void);
int  km003c_dfu_is_active_for(const struct km003c_dev *dev);
int  km003c_dfu_is_busy(void);
int  km003c_dfu_jump_settling(uint64_t now_us);

/* Called by km003c_app.c on USB attach / detach / xfer completion / periodic tick */
void km003c_dfu_on_attach(struct km003c_dev *dev);
void km003c_dfu_on_detach(struct km003c_dev *dev);
void km003c_dfu_on_xfer_done(struct km003c_dev *dev, uint8_t kind, int8_t status,
                             const uint8_t *data, uint32_t actual_len);
void km003c_dfu_tick(uint64_t now_us);

/* Control command handlers (METER_CMD_DFU_START / STATUS / BOOT_APP) */
int km003c_dfu_cmd_start(struct km003c_dev *dev, const char *params_json,
                         char *out_json, size_t out_cap);
int km003c_dfu_cmd_status(char *out_json, size_t out_cap);
int km003c_dfu_cmd_boot_app(struct km003c_dev *dev, const char *params_json,
                            char *out_json, size_t out_cap);

#endif /* KM003C_DFU_H */
