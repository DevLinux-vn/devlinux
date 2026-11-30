cmake_minimum_required(VERSION 3.16)
project(L9_ex3
    VERSION 1.0.0
    DESCRIPTION "Hardware Mocking with FFF and Unity"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

include(FetchContent)

# Fetch Unity Test Framework
FetchContent_Declare(
    unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.0
)

# Fetch Fake Function Framework (FFF - header-only)
FetchContent_Declare(
    fff
    GIT_REPOSITORY https://github.com/meekrosoft/fff.git
    GIT_TAG        v1.1
)

FetchContent_MakeAvailable(unity fff)

# System Under Test (SUT) - strictly NO real uart_hal.c linked
add_library(cmd_handler_lib STATIC command_handler.c)
target_include_directories(cmd_handler_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(cmd_handler_lib PRIVATE -Wall -Wextra -pedantic -Werror)

# Test executable (Link Seam: links SUT against FFF fakes in test_handler.c)
add_executable(test_handler test_handler.c)
target_include_directories(test_handler SYSTEM PRIVATE ${fff_SOURCE_DIR})
target_link_libraries(test_handler PRIVATE cmd_handler_lib unity)
target_compile_options(test_handler PRIVATE -Wall -Wextra -pedantic -Werror)

# Register with CTest
enable_testing()
add_test(NAME HandlerMockTests COMMAND test_handler)
