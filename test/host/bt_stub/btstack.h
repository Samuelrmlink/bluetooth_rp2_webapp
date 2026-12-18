#ifndef BTGW_TEST_BTSTACK_H
#define BTGW_TEST_BTSTACK_H

#include <stdbool.h>
#include <stdint.h>

typedef uint8_t bd_addr_t[6];
typedef uint16_t hci_con_handle_t;
typedef uint8_t bd_addr_type_t;

typedef struct btstack_packet_callback_registration {
    void (*callback)(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);
} btstack_packet_callback_registration_t;

#define HCI_EVENT_PACKET 0x04
#define HCI_STATE_WORKING 2
#define HCI_STATE_OFF 0
#define HCI_POWER_ON 1
#define ERROR_CODE_SUCCESS 0

#define BLUETOOTH_DATA_TYPE_FLAGS 0x01
#define BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME 0x09

#define ATT_PROPERTY_READ 0x02
#define ATT_PROPERTY_WRITE_WITHOUT_RESPONSE 0x04
#define ATT_PROPERTY_WRITE 0x08
#define ATT_PROPERTY_NOTIFY 0x10
#define ATT_PROPERTY_DYNAMIC 0x100

#define BTSTACK_EVENT_STATE 0x60
#define HCI_EVENT_DISCONNECTION_COMPLETE 0x05
#define HCI_EVENT_META_GAP 0xE7
#define GAP_EVENT_ADVERTISING_REPORT 0xE2
#define HCI_EVENT_LE_META 0x3E
#define HCI_EVENT_TRANSPORT_PACKET_SENT 0x6E
#define HCI_EVENT_COMMAND_COMPLETE 0x0E
#define HCI_EVENT_COMMAND_STATUS 0x0F
#define HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS 0x13
#define BTSTACK_EVENT_NR_CONNECTIONS_CHANGED 0x61
#define HCI_EVENT_VENDOR_SPECIFIC 0xFF
#define SM_EVENT_JUST_WORKS_REQUEST 0xD0
#define SM_EVENT_PASSKEY_INPUT_NUMBER 0xD1
#define SM_EVENT_NUMERIC_COMPARISON_REQUEST 0xD2
#define SM_EVENT_PAIRING_COMPLETE 0xD3
#define GATT_EVENT_SERVICE_QUERY_RESULT 0xA1
#define GATT_EVENT_CHARACTERISTIC_QUERY_RESULT 0xA2
#define GATT_EVENT_ALL_CHARACTERISTIC_DESCRIPTORS_QUERY_RESULT 0xA3
#define GATT_EVENT_QUERY_COMPLETE 0xA0
#define GATT_EVENT_NOTIFICATION 0xA7
#define GATT_EVENT_INDICATION 0xA8
#define GATT_EVENT_CHARACTERISTIC_VALUE_QUERY_RESULT 0xA5
#define GATT_EVENT_MTU 0xA9
#define ATT_EVENT_MTU_EXCHANGE_COMPLETE 0xB5
#define ATT_EVENT_CAN_SEND_NOW 0xB7
#define ATT_EVENT_HANDLE_VALUE_INDICATION_COMPLETE 0xB6
#define L2CAP_EVENT_CAN_SEND_NOW 0x79
#define HCI_EVENT_INQUIRY_COMPLETE 0x01
#define HCI_EVENT_INQUIRY_RESULT 0x02
#define HCI_EVENT_INQUIRY_RESULT_WITH_RSSI 0x22
#define HCI_EVENT_CONNECTION_COMPLETE 0x03
#define HCI_EVENT_PIN_CODE_REQUEST 0x16
#define HCI_EVENT_LINK_KEY_REQUEST 0x17
#define HCI_EVENT_LINK_KEY_NOTIFICATION 0x18
#define HCI_EVENT_USER_CONFIRMATION_REQUEST 0x33
#define HCI_EVENT_AUTHENTICATION_COMPLETE 0x06
#define HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE 0x07
#define HCI_EVENT_ROLE_CHANGE 0x12
#define HCI_EVENT_MODE_CHANGE 0x14
#define GAP_EVENT_INQUIRY_RESULT 0xE3
#define GAP_EVENT_INQUIRY_COMPLETE 0xE4
#define RFCOMM_EVENT_CHANNEL_OPENED 0x80
#define RFCOMM_EVENT_CHANNEL_CLOSED 0x81
#define RFCOMM_EVENT_INCOMING_CONNECTION 0x82
#define RFCOMM_EVENT_CAN_SEND_NOW 0x83
#define RFCOMM_EVENT_REMOTE_MODEM_STATUS 0x84
#define SDP_EVENT_QUERY_COMPLETE 0x90
#define SDP_EVENT_QUERY_RFCOMM_SERVICE 0x91
#define BNEP_EVENT_SERVICE_REGISTERED 0x92
#define BNEP_EVENT_CHANNEL_OPENED 0x93
#define BNEP_EVENT_CHANNEL_CLOSED 0x94
#define BNEP_EVENT_CHANNEL_TIMEOUT 0x95
#define BNEP_EVENT_CAN_SEND_NOW 0x96
#define HCI_EVENT_CONNECTION_REQUEST 0x04
#define HCI_EVENT_ENCRYPTION_CHANGE 0x08
#define HCI_EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE 0x30
#define HCI_EVENT_READ_REMOTE_VERSION_INFORMATION_COMPLETE 0x0C
#define SM_EVENT_IDENTITY_RESOLVING_STARTED 0xD4
#define SM_EVENT_IDENTITY_RESOLVING_SUCCEEDED 0xD5
#define SM_EVENT_IDENTITY_RESOLVING_FAILED 0xD6
#define SM_EVENT_REENCRYPTION_STARTED 0xD7
#define SM_EVENT_REENCRYPTION_COMPLETE 0xD8
#define SM_EVENT_AUTHORIZATION_REQUEST 0xD9
#define ATT_EVENT_CONNECTED 0xB3
#define ATT_EVENT_DISCONNECTED 0xB4
#define L2CAP_EVENT_CONNECTION_PARAMETER_UPDATE_RESPONSE 0x77
#define GAP_SUBEVENT_LE_CONNECTION_COMPLETE 0x01
#define HCI_SUBEVENT_LE_CONNECTION_UPDATE_COMPLETE 0x03

static inline uint8_t hci_event_packet_get_type(const uint8_t *p) { return p[0]; }
static inline uint8_t btstack_event_state_get_state(const uint8_t *p) { return p[2]; }
static inline uint8_t hci_event_gap_meta_get_subevent_code(const uint8_t *p) { return p[2]; }
static inline uint8_t hci_event_le_meta_get_subevent_code(const uint8_t *p) { return p[2]; }
static inline uint8_t gap_subevent_le_connection_complete_get_status(const uint8_t *p) { (void)p; return 0; }
static inline void gap_subevent_le_connection_complete_get_peer_address(const uint8_t *p, bd_addr_t a) { (void)p; for (int i = 0; i < 6; i++) a[i] = 0; }
static inline uint16_t gap_subevent_le_connection_complete_get_conn_interval(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t gap_subevent_le_connection_complete_get_conn_latency(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t gap_subevent_le_connection_complete_get_supervision_timeout(const uint8_t *p) { (void)p; return 0; }
static inline uint8_t gap_subevent_le_connection_complete_get_role(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t gap_subevent_le_connection_complete_get_connection_handle(const uint8_t *p) { (void)p; return 0; }
static inline uint8_t gap_subevent_le_connection_complete_get_peer_address_type(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t hci_subevent_le_connection_update_complete_get_connection_handle(const uint8_t *p) { (void)p; return 0; }
static inline uint8_t hci_subevent_le_connection_update_complete_get_status(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t hci_subevent_le_connection_update_complete_get_conn_interval(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t hci_subevent_le_connection_update_complete_get_conn_latency(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t hci_subevent_le_connection_update_complete_get_supervision_timeout(const uint8_t *p) { (void)p; return 0; }
static inline uint16_t hci_event_disconnection_complete_get_connection_handle(const uint8_t *p) { (void)p; return 0; }
static inline uint8_t hci_event_disconnection_complete_get_reason(const uint8_t *p) { (void)p; return 0; }

void hci_add_event_handler(btstack_packet_callback_registration_t *cb);
void hci_power_control(int mode);
void l2cap_init(void);
uint16_t l2cap_max_mtu(void);
uint16_t l2cap_max_le_mtu(void);
void l2cap_set_max_le_mtu(uint16_t mtu);
void sm_init(void);
void gatt_client_init(void);
uint8_t gatt_client_get_mtu(hci_con_handle_t h, uint16_t *mtu);
void gap_local_bd_addr(bd_addr_t addr);
const char *bd_addr_to_str(const bd_addr_t addr);
void gap_advertisements_set_params(uint16_t imin, uint16_t imax, uint8_t type, uint8_t own_addr_type, bd_addr_t direct_addr, uint8_t channel_map, uint8_t filter_policy);
void gap_advertisements_set_data(uint8_t len, uint8_t *data);
void gap_scan_response_set_data(uint8_t len, uint8_t *data);
void gap_advertisements_enable(int enabled);
void gap_random_address_set(const bd_addr_t addr);
void gap_discoverable_control(uint8_t enable);

#endif
