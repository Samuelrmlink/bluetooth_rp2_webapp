#!/usr/bin/env python3
"""Build-time patch for Pico SDK TinyUSB 0.18.0 host/usbh.c and host/hub.c.

Applies the km003c_rp2_webapp re-enumeration & descriptor-cache extensions
to copied build-dir translation units without mutating the SDK tree:
  - usbh.c:
      * stores full tusb_desc_device_t + bNumInterfaces on usbh_device_t
      * removes stale ghost device on same hub_addr:hub_port before ATTACH
      * exposes tuh_btgw_dev_info_get() and tuh_btgw_usbh_enumerating()
  - hub.c:
      * exposes tuh_btgw_hub_port_reenumerate(hub_addr, hub_port)
"""
import sys


def patch_usbh(path: str) -> None:
    with open(path, "r", encoding="utf-8") as f:
        src = f.read()

    # 1. Add device descriptor cache + bNumInterfaces to usbh_device_t
    anchor1 = "  uint8_t  i_serial;\n"
    insert1 = (
        "  uint8_t  i_serial;\n"
        "  tusb_desc_device_t btgw_dev_desc;\n"
        "  uint8_t  btgw_num_itf;\n"
    )
    assert anchor1 in src, "usbh.c anchor1 not found"
    src = src.replace(anchor1, insert1, 1)

    # 2. Forward declare port_has_device helper
    anchor2 = "static void process_removing_device(uint8_t rhport, uint8_t hub_addr, uint8_t hub_port);\n"
    insert2 = (
        anchor2
        + "static bool btgw_port_has_device(uint8_t rhport, uint8_t hub_addr, uint8_t hub_port);\n"
        + "volatile uint32_t btgw_usbh_stale_port_removals = 0;\n"
    )
    assert anchor2 in src, "usbh.c anchor2 not found"
    src = src.replace(anchor2, insert2, 1)

    # 3. Remove stale ghost device on same hub port before enumerating ATTACH
    anchor3 = (
        "        } else {\n"
        "          TU_LOG1(\"[%u:] USBH Device Attach\\r\\n\", event.rhport);\n"
        "          _dev0.enumerating = 1;\n"
    )
    insert3 = (
        "        } else {\n"
        "          TU_LOG1(\"[%u:] USBH Device Attach\\r\\n\", event.rhport);\n"
        "#if CFG_TUH_HUB\n"
        "          if (event.connection.hub_addr != 0 && event.connection.hub_port != 0) {\n"
        "            if (btgw_port_has_device(event.rhport, event.connection.hub_addr, event.connection.hub_port)) {\n"
        "              btgw_usbh_stale_port_removals++;\n"
        "            }\n"
        "            process_removing_device(event.rhport, event.connection.hub_addr, event.connection.hub_port);\n"
        "          }\n"
        "#endif\n"
        "          _dev0.enumerating = 1;\n"
    )
    assert anchor3 in src, "usbh.c anchor3 not found"
    src = src.replace(anchor3, insert3, 1)

    # 4. Capture full device descriptor in ENUM_GET_9BYTE_CONFIG_DESC
    anchor4 = "      dev->i_serial = desc_device->iSerialNumber;\n"
    insert4 = (
        "      dev->i_serial = desc_device->iSerialNumber;\n"
        "      memcpy(&dev->btgw_dev_desc, desc_device, sizeof(tusb_desc_device_t));\n"
    )
    assert anchor4 in src, "usbh.c anchor4 not found"
    src = src.replace(anchor4, insert4, 1)

    # 5. Capture bNumInterfaces in ENUM_CONFIG_DRIVER
    anchor5 = "      TU_ASSERT(_parse_configuration_descriptor(daddr, (tusb_desc_configuration_t*) _usbh_epbuf.ctrl),);\n"
    insert5 = (
        "      dev->btgw_num_itf = ((tusb_desc_configuration_t const*) _usbh_epbuf.ctrl)->bNumInterfaces;\n"
        + anchor5
    )
    assert anchor5 in src, "usbh.c anchor5 not found"
    src = src.replace(anchor5, insert5, 1)

    # 6. Append helper functions before final #endif
    helper_code = """
static bool btgw_port_has_device(uint8_t rhport, uint8_t hub_addr, uint8_t hub_port) {
  for (uint8_t dev_id = 0; dev_id < TOTAL_DEVICES; dev_id++) {
    usbh_device_t const* dev = &_usbh_devices[dev_id];
    if (dev->rhport == rhport && dev->connected && dev->hub_addr == hub_addr && dev->hub_port == hub_port) {
      return true;
    }
  }
  return false;
}

bool tuh_btgw_usbh_enumerating(void) {
  return _dev0.enumerating != 0;
}

bool tuh_btgw_dev_info_get(uint8_t daddr, tusb_desc_device_t *desc,
                           uint8_t *hub_addr, uint8_t *hub_port, uint8_t *num_itf) {
  usbh_device_t const* dev = get_device(daddr);
  if (!dev || !dev->addressed) return false;
  if (desc) memcpy(desc, &dev->btgw_dev_desc, sizeof(*desc));
  if (hub_addr) *hub_addr = dev->hub_addr;
  if (hub_port) *hub_port = dev->hub_port;
  if (num_itf) *num_itf = dev->btgw_num_itf;
  return true;
}

#endif
"""
    idx = src.rfind("#endif")
    assert idx != -1, "usbh.c final #endif not found"
    src = src[:idx] + helper_code + src[idx + len("#endif"):]

    with open(path, "w", encoding="utf-8") as f:
        f.write(src)


def patch_hub(path: str) -> None:
    with open(path, "r", encoding="utf-8") as f:
        src = f.read()

    helper_code = """
bool tuh_btgw_hub_port_reenumerate(uint8_t hub_addr, uint8_t hub_port)
{
  TU_VERIFY(hub_addr > CFG_TUH_DEVICE_MAX && hub_port != 0);
  hub_interface_t* p_hub = get_itf(hub_addr);
  TU_VERIFY(p_hub->ep_in && hub_port <= p_hub->port_count);
  TU_VERIFY(usbh_edpt_busy(hub_addr, p_hub->ep_in));
  TU_VERIFY(tuh_edpt_abort_xfer(hub_addr, p_hub->ep_in));
  if (!hub_port_reset(hub_addr, hub_port, connection_port_reset_complete, 0)) {
    hub_edpt_status_xfer(hub_addr);
    return false;
  }
  return true;
}

#endif
"""
    idx = src.rfind("#endif")
    assert idx != -1, "hub.c final #endif not found"
    src = src[:idx] + helper_code + src[idx + len("#endif"):]

    with open(path, "w", encoding="utf-8") as f:
        f.write(src)


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("usbh", "hub"):
        sys.exit("usage: patch_tinyusb.py <usbh|hub> <file.c>")
    if sys.argv[1] == "usbh":
        patch_usbh(sys.argv[2])
    else:
        patch_hub(sys.argv[2])
