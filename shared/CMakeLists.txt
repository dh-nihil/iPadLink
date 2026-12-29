cmake_minimum_required(VERSION 3.20)
project(ipadlink_shared LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ipadlink_protocol STATIC
    src/protocol.cpp
)

target_include_directories(ipadlink_protocol PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(ipadlink_protocol PRIVATE /W4 /permissive-)
else()
    target_compile_options(ipadlink_protocol PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(IPADLINK_BUILD_TESTS "Build shared protocol unit tests" ON)
if(IPADLINK_BUILD_TESTS)
    include(CTest)
    enable_testing()
    add_executable(ipadlink_protocol_tests tests/protocol_tests.cpp)
    target_link_libraries(ipadlink_protocol_tests PRIVATE ipadlink_protocol)
    add_test(NAME ipadlink_protocol_tests COMMAND ipadlink_protocol_tests)
endif()
