if(LP_OFFLINE_TIMELINE)
    if(LP_HANNOVER_DATA OR LP_OPEN_BOARD OR LP_PRODUCTION_BOARD OR
       CONFIG_SECURE_BOOT OR CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT OR
       NOT lp_board STREQUAL "waveshare-c5-touch-lcd-169")
        message(FATAL_ERROR "Offline regression requires a separate development build")
    endif()
    idf_component_register(SRCS "../lab/offline/loop.c"
        PRIV_REQUIRES esp_driver_usb_serial_jtag PRIV_INCLUDE_DIRS "${LP_OFFLINE_TIMELINE}")
    return()
endif()

if(LP_HANNOVER_DATA)
    if(LP_OPEN_BOARD OR LP_PRODUCTION_BOARD OR CONFIG_SECURE_BOOT OR
       CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT OR CONFIG_LP_RX_ONLY OR
       NOT lp_board STREQUAL "waveshare-c5-touch-lcd-169")
        message(FATAL_ERROR "Simulator requires the standalone development fixture")
    endif()
    idf_component_register(SRCS "../lab/simulator.c" "tx_custom.c"
        PRIV_REQUIRES esp_driver_usb_serial_jtag esp_event esp_timer esp_wifi nvs_flash esp_hw_support
        INCLUDE_DIRS "." EMBED_FILES "${LP_HANNOVER_DATA}")
    return()
endif()

if(LP_LAB_BOARD AND CONFIG_LP_RX_ONLY)
    message(FATAL_ERROR "Lab configuration disagrees with receiver capabilities")
elseif((LP_PRODUCTION_BOARD OR LP_OPEN_BOARD) AND NOT LP_LAB_BOARD AND NOT CONFIG_LP_RX_ONLY)
    message(FATAL_ERROR "Community and Production must be receive-only")
endif()

if(LP_OPEN_BOARD AND (CONFIG_SECURE_BOOT OR CONFIG_SECURE_FLASH_ENC_ENABLED OR
   NOT CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT OR NOT CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME))
    message(FATAL_ERROR "Open OTA requires software RSA verification without hardware provisioning")
endif()
if(CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT AND NOT LP_OPEN_BOARD)
    message(FATAL_ERROR "Missing open OTA board identity")
endif()

if(CONFIG_SECURE_BOOT AND NOT LP_PRODUCTION_BOARD)
    message(FATAL_ERROR "Use the production board profile to set the signed OTA identity.")
endif()

idf_component_register(
    SRCS "platform.c" "lp_ble.c" "update.c" "settings.c"
    PRIV_REQUIRES efuse mbedtls app_update bootloader_support esp_driver_gpio esp_driver_usb_serial_jtag bt esp_event esp_timer esp_wifi nvs_flash esp_lcd esp_driver_i2c esp_driver_ledc esp_driver_spi esp_hw_support
    INCLUDE_DIRS "."
)

# The board catalog is shared with the Swift app. Unidentified builds expose no controls.
set(contract_script "${CMAKE_CURRENT_LIST_DIR}/../scripts/board_contract.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${contract_script}")
execute_process(COMMAND python3 "${contract_script}" header "${lp_board}"
    "${CMAKE_CURRENT_BINARY_DIR}/lp_controls.h" COMMAND_ERROR_IS_FATAL ANY)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
file(READ "${CMAKE_CURRENT_LIST_DIR}/../images.json" lp_catalog)
string(JSON lp_count LENGTH "${lp_catalog}" boards)
math(EXPR lp_last "${lp_count} - 1")
set(lp_code 0)
set(lp_flags 0)
foreach(i RANGE 0 ${lp_last})
    string(JSON entry GET "${lp_catalog}" boards ${i})
    string(JSON name GET "${entry}" id)
    if(name STREQUAL lp_board)
        string(JSON lp_code GET "${entry}" settings code)
        string(JSON lp_flags GET "${entry}" settings flags)
        string(JSON lp_version GET "${entry}" settings version)
        if(NOT lp_version EQUAL 1)
            message(FATAL_ERROR "Unsupported receiver settings contract")
        endif()
    endif()
endforeach()
if(lp_board AND NOT lp_code)
    message(FATAL_ERROR "Missing receiver settings profile")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    LP_SETTINGS_BOARD=${lp_code} LP_SETTINGS_FLAGS=${lp_flags})

target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,-u,lp_lab_credentials")
# Only developer builds contain the isolated laboratory authority client.
if(NOT CONFIG_SECURE_BOOT AND NOT CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT)
    target_sources(${COMPONENT_LIB} PRIVATE lab_credentials.c)
endif()

if((CONFIG_LP_BOARD_WAVESHARE_TOUCH_169 AND NOT lp_board STREQUAL "waveshare-c5-touch-lcd-169") OR
   (lp_board STREQUAL "waveshare-c5-touch-lcd-169" AND NOT CONFIG_LP_BOARD_WAVESHARE_TOUCH_169))
    message(FATAL_ERROR "Display configuration and board profile disagree. Use a fresh build directory.")
endif()
if(NOT CONFIG_LP_RX_ONLY)
    target_sources(${COMPONENT_LIB} PRIVATE tx_custom.c)
endif()

if(CONFIG_LP_BOARD_WAVESHARE_TOUCH_169)
    target_sources(${COMPONENT_LIB} PRIVATE boards/waveshare_touch_169.c)
endif()
if(CONFIG_LP_UI)
    if(NOT CONFIG_LV_TXT_ENC_UTF8)
        message(FATAL_ERROR "Display catalogs require LVGL UTF-8. Regenerate the board sdkconfig or enable LV_TXT_ENC_UTF8.")
    endif()
    idf_build_get_property(python PYTHON)
    set(catalog_dir "${CMAKE_CURRENT_BINARY_DIR}/ui_catalog")
    file(GLOB translations CONFIGURE_DEPENDS "ui/locales/*.json")
    file(GLOB glyphs CONFIGURE_DEPENDS "ui/fonts/lp_*.c")
    set(generator "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/ui_catalog.py")
    set(tables "${catalog_dir}/languages.inc" "${catalog_dir}/translations.inc")
    add_custom_command(OUTPUT ${tables}
        COMMAND "${python}" "${generator}" --out "${catalog_dir}"
        DEPENDS "${generator}" ${translations} ${glyphs} "ui/fonts/advances.json"
        VERBATIM)
    target_sources(${COMPONENT_LIB} PRIVATE ${tables})
    target_include_directories(${COMPONENT_LIB} PRIVATE "${catalog_dir}")
    target_sources(${COMPONENT_LIB} PRIVATE ui/model.c ui/ui.c
        ui/fonts/lp_12.c ui/fonts/lp_14.c ui/fonts/lp_16.c ui/fonts/lp_20.c ui/fonts/lp_24.c)
    target_add_binary_data(${COMPONENT_LIB} "ui/lanephase_mark.rgb565" BINARY)
endif()

find_program(CARGO cargo REQUIRED)
get_filename_component(RUST_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(RUST_TARGET "riscv32imac-unknown-none-elf")
set(RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/rust-target")
# Larger configured packets need larger async task storage. The default packet
# bound fits in 16 KiB, covered by the task-layout host test.
if(CONFIG_LP_MAX_PACKET_BYTES GREATER 2352)
    set(TASK_ARENA_BYTES 32768)
else()
    set(TASK_ARENA_BYTES 16384)
endif()
set(RUST_ARCHIVE "${RUST_TARGET_DIR}/${RUST_TARGET}/release/liblanephase_firmware.a")
idf_build_get_property(SDKCONFIG SDKCONFIG)
file(GLOB_RECURSE RUST_SOURCES CONFIGURE_DEPENDS "${RUST_ROOT}/src/*.rs")
add_custom_command(
    OUTPUT "${RUST_ARCHIVE}"
    COMMAND ${CMAKE_COMMAND} -E env "CARGO_TARGET_DIR=${RUST_TARGET_DIR}"
            "LP_SDKCONFIG=${SDKCONFIG}"
            "EMBASSY_EXECUTOR_TASK_ARENA_SIZE=${TASK_ARENA_BYTES}" ${CARGO} build --locked
            --manifest-path "${RUST_ROOT}/Cargo.toml" --release
            --target "${RUST_TARGET}" --features firmware
    DEPENDS ${RUST_SOURCES} "${RUST_ROOT}/Cargo.toml" "${RUST_ROOT}/Cargo.lock"
            "${RUST_ROOT}/build.rs" "${RUST_ROOT}/rust-toolchain.toml" "${SDKCONFIG}"
    WORKING_DIRECTORY "${RUST_ROOT}"
    VERBATIM
)
add_custom_target(lp_rust_build DEPENDS "${RUST_ARCHIVE}")
add_prebuilt_library(lp_rust "${RUST_ARCHIVE}")
add_dependencies(lp_rust lp_rust_build)
target_link_libraries(${COMPONENT_LIB} PRIVATE lp_rust)
