include(${CMAKE_CURRENT_LIST_DIR}/../../sdk/cmake/pex.cmake)

set(_ef_dir ${CMAKE_CURRENT_LIST_DIR})
if(NOT ESP_FLASHER_OUT)
    set(ESP_FLASHER_OUT "${CMAKE_BINARY_DIR}/pex-esp-flasher")
endif()
if(NOT ESP_FLASHER_TARGETS)
    set(ESP_FLASHER_TARGETS m33 m0p)
endif()

set(_ef_srcs
    ${_ef_dir}/esp_md5.c
    ${_ef_dir}/pio_uart.c
    ${_ef_dir}/esp_slip.c
    ${_ef_dir}/esp_flasher_app.c
)

pex_add_module(esp_flasher
    SOURCES ${_ef_srcs}
    TARGETS ${ESP_FLASHER_TARGETS}
    MODEL reloc
    KIND app
    VERSION 0.1.0
    DESCRIPTION "Autonomous high-bitrate PIO UART Espressif ROM SLIP flasher with A/B rollback"
    CFLAGS -Wall -Wextra -Werror
    INCLUDES ${_ef_dir}
    OUTPUT_DIR ${ESP_FLASHER_OUT}
)

set(ESP_FLASHER_PEX_FILES ${esp_flasher_PEX_FILES})
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(ESP_FLASHER_PEX_FILES ${esp_flasher_PEX_FILES} PARENT_SCOPE)
endif()
