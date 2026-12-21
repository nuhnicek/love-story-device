cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(keychain_v3)

target_sources(app PRIVATE src/main.c src/io.c)
# the line protocol is shared with the v1/v2 firmware and unit-tested on the host
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../firmware/keychain)
