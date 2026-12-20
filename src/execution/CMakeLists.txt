# src/execution/CMakeLists.txt
#
# The query execution engine: scalar expressions, physical plan nodes, and the
# Volcano-style executors that run them.
#
# This is the first layer that talks to two layers below it: the catalog, to turn
# a table name into a location and a schema, and the heap access method, to read
# and write the rows themselves. It never touches the buffer pool's pages
# directly -- every read and write goes through TableHeap.
add_library(execution STATIC
    src/value_compare.cpp
    src/column_value_expression.cpp
    src/constant_expression.cpp
    src/comparison_expression.cpp
    src/logic_expression.cpp
    src/arithmetic_expression.cpp
    src/plan_common.cpp
    src/predicate.cpp
    src/seq_scan_plan_node.cpp
    src/filter_plan_node.cpp
    src/project_plan_node.cpp
    src/insert_plan_node.cpp
    src/update_plan_node.cpp
    src/delete_plan_node.cpp
    src/nested_loop_join_plan_node.cpp
    src/sort_plan_node.cpp
    src/group_by_plan_node.cpp
    src/create_table_plan_node.cpp
    src/execution_context.cpp
    src/seq_scan_executor.cpp
    src/filter_executor.cpp
    src/project_executor.cpp
    src/insert_executor.cpp
    src/update_executor.cpp
    src/delete_executor.cpp
    src/nested_loop_join_executor.cpp
    src/run_file.cpp
    src/sort_executor.cpp
    src/group_by_executor.cpp
    src/create_table_executor.cpp
    src/executor_factory.cpp
    src/execution_engine.cpp
)

target_include_directories(execution
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(execution PUBLIC catalog access_method_heap access_method_schema storage_buffer_pool)
