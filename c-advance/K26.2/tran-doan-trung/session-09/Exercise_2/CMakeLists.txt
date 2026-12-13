cmake_minimum_required(VERSION 3.16)
project(L9_ex2
    VERSION 1.0.0
    DESCRIPTION "TDD with Unity - Sensor Driver"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Fetch Unity Test Framework
include(FetchContent)
FetchContent_Declare(
    unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.0
)
FetchContent_MakeAvailable(unity)

# Sensor production library
add_library(sensor_lib STATIC sensor.c)
target_include_directories(sensor_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(sensor_lib PRIVATE -Wall -Wextra -pedantic -Werror)

# Test executable
add_executable(test_sensor test_sensor.c)
target_link_libraries(test_sensor PRIVATE sensor_lib unity)
target_compile_options(test_sensor PRIVATE -Wall -Wextra -pedantic -Werror)

# Register with CTest
enable_testing()
add_test(NAME SensorUnitTests COMMAND test_sensor)
