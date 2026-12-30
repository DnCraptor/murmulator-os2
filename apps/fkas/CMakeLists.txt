cmake_minimum_required(VERSION 3.22)
option(FKAS_HOST "Build fkas as a host console program" OFF)
set(FKAS_FRANK_DEV_DIR "" CACHE PATH "Optional checkout of pinned frank-dev v1.00 (LF files)")

# Only the standalone GPL assembler is imported; never link it into firmware.
set(FKAS_REV ab53dbd596049701e0a99f84ee65feaacbfca550)
set(FKAS_CACHE "${CMAKE_CURRENT_BINARY_DIR}/frank-upstream")
file(MAKE_DIRECTORY "${FKAS_CACHE}")
function(fkas_source relative filename sha256)
    set(dst "${FKAS_CACHE}/${filename}")
    if(FKAS_FRANK_DEV_DIR)
        configure_file("${FKAS_FRANK_DEV_DIR}/${relative}" "${dst}" COPYONLY)
    elseif(NOT EXISTS "${dst}")
        file(DOWNLOAD "https://raw.githubusercontent.com/rh1tech/frank-dev/${FKAS_REV}/${relative}"
            "${dst}.tmp" EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON)
        file(RENAME "${dst}.tmp" "${dst}")
    endif()
    file(SHA256 "${dst}" actual)
    if(NOT actual STREQUAL sha256)
        message(FATAL_ERROR "Unexpected upstream ${relative}: ${actual}; use the pinned revision and LF line endings")
    endif()
endfunction()
fkas_source(src/cc/fkas.c fkas.c 84e0802d504698550271003845040cf211b5f70cab1bd789800263e0c9dc1760)
fkas_source(src/cc/fkas.h fkas.h dd45f704116337e09f8583893cc35ab7ef5e41db23fc19cf50078e24f24173fc)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${FKAS_CACHE}/LICENSE" COPYONLY)

# M-OS gives 4 KB of stack to an application, so the state of the assembler (4.3 KB)
# and the line buffer (1 KB) are static in the modified copy of fkas.c. Nothing else is changed.
file(READ "${FKAS_CACHE}/fkas.c" fkas_text)
foreach(local "    as_t a;\n    memset(&a" "    char buf[1024];\n    const char *p = src;")
    string(FIND "${fkas_text}" "${local}" first)
    string(FIND "${fkas_text}" "${local}" last REVERSE)
    if(first EQUAL -1 OR NOT first EQUAL last)
        message(FATAL_ERROR "fkas.c: unable to find a large local variable")
    endif()
    string(REGEX REPLACE "^    " "    static " moved "${local}")
    string(REPLACE "${local}" "${moved}" fkas_text "${fkas_text}")
endforeach()
file(CONFIGURE OUTPUT "${FKAS_CACHE}/fkas_static.c" CONTENT
    "/* Modified for M-OS: large local variables are static, see apps/fkas/CMakeLists.txt */\n@fkas_text@" @ONLY)

if(FKAS_HOST)
    project(fkas C)
    set(CMAKE_C_STANDARD 11)
    set(CMAKE_C_STANDARD_REQUIRED ON)
    add_executable(fkas main.c fkas_port.c standalone.c)
    target_compile_definitions(fkas PRIVATE FKAS_HOST=1)
    target_include_directories(fkas PRIVATE "${FKAS_CACHE}")
    return()
endif()

# M-OS relocatable application, modelled on apps/tcc.
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.2.0)
set(toolchainVersion 14_2_Rel1)
set(picotoolVersion 2.2.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if(EXISTS ${picoVscode})
    include(${picoVscode})
endif()
set(PICO_BOARD pico CACHE STRING "Board type")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../pico_sdk_import.cmake")
project(fkas C CXX ASM)
pico_sdk_init()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(MOS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_executable(fkas main.c fkas_port.c standalone.c "${MOS_ROOT}/libs/runtime/__aeabi.c")
target_include_directories(fkas PRIVATE
    "${FKAS_CACHE}"
    "${MOS_ROOT}/api/libc"
    "${MOS_ROOT}/api/posix"
    "${MOS_ROOT}/freertos_config"
    "${MOS_ROOT}/api/FreeRTOS"
    "${MOS_ROOT}/api"
)
# Separate functions take less of the stack, than inlined ones.
target_compile_options(fkas PRIVATE -fno-jump-tables -fno-inline-functions-called-once)
target_link_options(fkas PRIVATE -Xlinker --print-memory-usage -r)
pico_set_program_name(fkas "Murmulator OS Applications: fkas")
pico_set_program_version(fkas "fkas-v1.00")
pico_enable_stdio_uart(fkas 0)
pico_enable_stdio_usb(fkas 0)
include(${CMAKE_CURRENT_LIST_DIR}/../../tools/mez.cmake)
add_custom_command(TARGET fkas POST_BUILD
    COMMAND ${CMAKE_COMMAND} "-DNM=${CMAKE_NM}" "-DELF=$<TARGET_FILE:fkas>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/../tcc/check_undefined.cmake"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/../compiled/bin"
    VERBATIM)
add_mez_output(fkas "${CMAKE_CURRENT_SOURCE_DIR}/../compiled/bin/fkas")
