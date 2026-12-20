add_library(transaction STATIC
    src/lock_manager.cpp
    src/transaction.cpp
    src/transaction_manager.cpp
    src/deadlock_detector.cpp
)
target_include_directories(transaction PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(transaction PUBLIC storage_common)
