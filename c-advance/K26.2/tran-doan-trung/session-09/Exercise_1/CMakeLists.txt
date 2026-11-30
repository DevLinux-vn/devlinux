cmake_minimum_required(VERSION 3.16)
project(L9_ex1
    VERSION 1.0.0
    DESCRIPTION "CRC Calc and Ring Buffer"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# 1. Static libraries
add_library(crc_lib STATIC src/crc_calc.c)
target_include_directories(crc_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(crc_lib PRIVATE -Wall -Wextra -pedantic -Werror)

add_library(ring_buf_lib STATIC src/ring_buffer.c)
target_include_directories(ring_buf_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(ring_buf_lib PRIVATE -Wall -Wextra -pedantic -Werror)

# 2. Executable
add_executable(hw_lab1 src/main.c)
target_link_libraries(hw_lab1 PRIVATE crc_lib ring_buf_lib)
target_compile_options(hw_lab1 PRIVATE -Wall -Wextra -pedantic -Werror)