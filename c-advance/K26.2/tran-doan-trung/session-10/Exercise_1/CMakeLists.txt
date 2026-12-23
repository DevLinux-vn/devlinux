cmake_minimum_required(VERSION 3.14)
project(exercise_1 C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
add_compile_options(-Wall -Wextra -pedantic -Werror -std=c11)

# Main executable
add_executable(exercise_1 src/main.c src/string_memory.c)
target_include_directories(exercise_1 PRIVATE include)

# Unity test framework
include(FetchContent)
FetchContent_Declare(unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.0
)
FetchContent_MakeAvailable(unity)

# Test executable
enable_testing()
add_executable(test_exercise_1 test/test_string_memory.c src/string_memory.c)
target_include_directories(test_exercise_1 PRIVATE include)
target_link_libraries(test_exercise_1 PRIVATE unity)
add_test(NAME test_exercise_1 COMMAND test_exercise_1)

add_custom_target(check
    COMMAND cppcheck --enable=all --suppress=missingIncludeSystem --inline-suppr --inconclusive --std=c11
            -I ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src
    COMMAND clang-tidy ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c -p ${CMAKE_BINARY_DIR}
            -checks=clang-analyzer-*,cert-*,bugprone-*,-bugprone-easily-swappable-parameters
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running cppcheck and clang-tidy..."
)