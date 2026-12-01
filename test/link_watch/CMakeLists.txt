cmake_minimum_required(VERSION 3.20)
project(hmi_link_watch_test CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The RTPS rebuild backstop's decision (main/link_watch.hpp), natively: header-only,
# no espp, no IDF.
#   cmake -S test/link_watch -B build/link_watch && cmake --build build/link_watch && ctest --test-dir build/link_watch
enable_testing()
add_executable(test_link_watch test_link_watch.cpp)
target_include_directories(test_link_watch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../main)
target_compile_options(test_link_watch PRIVATE -Wall -Wextra -Werror)
add_test(NAME link_watch COMMAND test_link_watch)
