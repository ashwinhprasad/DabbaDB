# src/planner/CMakeLists.txt
#
# The semantic front end between the parser and the physical plan: the binder resolves
# names and types against the catalog, and the logical planner turns a bound statement
# into a tree of relational operators.
#
# It depends on the parser (its input) and the catalog (to resolve tables). The binder
# and logical planner deliberately know nothing of execution: the logical plan is
# engine-neutral. Only the physical planner (physical_planner.cpp) is allowed to use
# execution's plan nodes.
add_library(planner STATIC
    src/plan_error.cpp
    src/logical_expr.cpp
    src/logical_plan.cpp
    src/catalog_reader.cpp
    src/binder.cpp
    src/logical_planner.cpp
    src/plan_rewrite.cpp
    src/predicate_pushdown.cpp
    src/projection_pushdown.cpp
    src/logical_optimizer.cpp
    src/physical_planner.cpp
)

target_include_directories(planner
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(planner PUBLIC parser catalog access_method_schema execution)
