# tests/CMakeLists.txt
include(GoogleTest)   # provides gtest_discover_tests; enable_testing() lives in the root

# add_gtest(<target> <sources>...)
# Builds one GoogleTest binary, links it against the storage/access_method
# libraries and GoogleTest, and registers its cases individually with CTest.
function(add_gtest target)
    add_executable(${target} ${ARGN})
    target_link_libraries(${target} PRIVATE storage access_method catalog execution GTest::gtest GTest::gtest_main)
    # So that test sources can include helpers like "fake_page_directory.h".
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/storage)
    gtest_discover_tests(${target})
endfunction()

add_gtest(disk_manager_test         storage/disk_manager_test.cpp)
add_gtest(page_directory_test       storage/page_directory_test.cpp)
add_gtest(page_guard_test           storage/page_guard_test.cpp)
add_gtest(buffer_pool_manager_test  storage/buffer_pool_manager_test.cpp)
add_gtest(schema_test               access_method/schema_test.cpp)
add_gtest(table_heap_test           access_method/table_heap_test.cpp)
add_gtest(system_catalog_test       catalog/system_catalog_test.cpp)
add_gtest(expression_test           execution/expression_test.cpp)
add_gtest(executor_test             execution/executor_test.cpp)
