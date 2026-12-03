cmake_minimum_required(VERSION 3.25)
project(gta6_xbox_360 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(gta6_xbox_360
    src/main.cpp
)
target_include_directories(gta6_xbox_360 PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/xsdk/tests"
)
target_compile_options(gta6_xbox_360 PRIVATE -Wall -Wextra)

xsdk_add_xex(gta6_xbox_360
    TITLE_ID 0x47544136
    NAME "GTA VI Video Player"
)
