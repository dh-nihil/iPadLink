cmake_minimum_required(VERSION 3.22)
project(iPadLinkWindows LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "The windows/ target must be configured on Windows (MSVC).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Reuse shared protocol library without duplicating tests here.
set(IPADLINK_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../shared ${CMAKE_BINARY_DIR}/shared)

option(IPADLINK_ENABLE_AMF "Enable AMD AMF SDK hardware encode/decode (header-only dynamic load)" ON)

add_executable(iPadLink WIN32
    src/main.cpp
    src/logger.cpp
    src/config.cpp
    src/usbmux_client.cpp
    src/parsec_vdd.cpp
    src/dxgi_capture.cpp
    src/amf_encoder.cpp
    src/mf_encoder.cpp
    src/amf_decoder.cpp
    src/mf_decoder.cpp
    src/input_injector.cpp
    src/wasapi_audio.cpp
    src/ble_hid_peripheral.cpp
    src/viewer_window.cpp
    src/session_manager.cpp
    src/tray_ui.cpp
    resources/ipadlink.manifest
)

target_include_directories(iPadLink PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(iPadLink PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)

if(IPADLINK_ENABLE_AMF)
    include(FetchContent)
    FetchContent_Declare(
        amf
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git
        GIT_TAG v1.5.3
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(amf)
    # Header-only usage: we dynamically load amfrt64.dll via LoadLibraryW.
    target_include_directories(iPadLink PRIVATE ${amf_SOURCE_DIR}/amf/public/include)
    target_compile_definitions(iPadLink PRIVATE IPADLINK_HAS_AMF=1)
else()
    target_compile_definitions(iPadLink PRIVATE IPADLINK_HAS_AMF=0)
endif()

if(MSVC)
    target_compile_options(iPadLink PRIVATE /W4 /EHsc /permissive- /utf-8 /bigobj)
    target_link_options(iPadLink PRIVATE /MANIFEST:EMBED)
endif()

target_link_libraries(iPadLink PRIVATE
    ipadlink_protocol
    d3d11
    dxgi
    d3dcompiler
    mfplat
    mfuuid
    mf
    wmcodecdspuuid
    strmiids
    ws2_32
    setupapi
    cfgmgr32
    ole32
    oleaut32
    windowscodecs
    shell32
    comctl32
    dwmapi
    avrt
    user32
    gdi32
    advapi32
    windowsapp
)
