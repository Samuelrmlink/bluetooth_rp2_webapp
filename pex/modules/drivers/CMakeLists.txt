# Standalone build of the driver modules (no firmware):
#   cmake -S pex/modules/drivers -B /tmp/pex-drivers -G Ninja && cmake --build /tmp/pex-drivers
cmake_minimum_required(VERSION 3.20)
project(pex_drivers NONE)
include(${CMAKE_CURRENT_LIST_DIR}/drivers.cmake)

# USB Power Meter Coordinator & Driver Modules (usb_meter, km003c, km001).
pex_add_module(usb_meter
    SOURCES
        ${_d}/usb_meter/usb_meter_app.c
        ${_d}/usb_meter/meter_log.c
    INCLUDES ${_d}/usb_meter
    TARGETS ${PEX_DRIVER_TARGETS}
    MODEL reloc
    KIND app
    LUA
    VERSION 1.0.0
    DESCRIPTION "USB Power Meter Coordinator & Logger"
    ${_drv_cflags}
    OUTPUT_DIR ${PEX_DRIVER_OUT})

pex_add_module(km003c
    SOURCES
        ${_d}/km003c/km003c_app.c
        ${_d}/km003c/km003c_trigger.c
        ${_d}/km003c/km003c_dfu.c
        ${_d}/km003c/km_packet.c
        ${_d}/km003c/km_auth.c
        ${_d}/km003c/km_crypto.c
    INCLUDES ${_d}/km003c ${_d}/usb_meter
    TARGETS ${PEX_DRIVER_TARGETS}
    MODEL reloc
    KIND app
    VERSION 1.0.0
    DESCRIPTION "ChargerLAB POWER-Z KM003C USB meter driver"
    ${_drv_cflags}
    OUTPUT_DIR ${PEX_DRIVER_OUT})

pex_add_module(km001
    SOURCES
        ${_d}/km001/km001_app.c
        ${_d}/km001/km001_wire.c
    INCLUDES ${_d}/km001 ${_d}
    TARGETS ${PEX_DRIVER_TARGETS}
    MODEL reloc
    KIND app
    VERSION 1.0.0
    DESCRIPTION "ChargerLAB POWER-Z KM001/KM001C/Pro USB meter driver"
    ${_drv_cflags}
    OUTPUT_DIR ${PEX_DRIVER_OUT})
