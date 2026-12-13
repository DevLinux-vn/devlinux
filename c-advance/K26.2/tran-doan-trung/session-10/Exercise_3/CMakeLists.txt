cmake_minimum_required(VERSION 3.14)
project(exercise_3 C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(exercise_3 src/main.c src/safe_string.c)
target_include_directories(exercise_3 PRIVATE include)
target_compile_options(exercise_3 PRIVATE -Wall -Wextra -pedantic -Werror -std=c11)

include(FetchContent)
FetchContent_Declare(unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.0
)
FetchContent_MakeAvailable(unity)

enable_testing()
add_executable(test_exercise_3 test/test_safe_string.c src/safe_string.c)
target_include_directories(test_exercise_3 PRIVATE include)
target_compile_options(test_exercise_3 PRIVATE -Wall -Wextra -pedantic -Werror -std=c11)
target_link_libraries(test_exercise_3 PRIVATE unity)
add_test(NAME test_exercise_3 COMMAND test_exercise_3)

add_custom_target(check
    COMMAND cppcheck --enable=all --suppress=missingIncludeSystem --inline-suppr --inconclusive --std=c11
            -I ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src
    COMMAND clang-tidy ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c -p ${CMAKE_BINARY_DIR}
            -checks=clang-analyzer-*,cert-*,bugprone-*,-bugprone-easily-swappable-parameters
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running cppcheck and clang-tidy..."
)
