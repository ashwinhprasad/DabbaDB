#pragma once
#include <cstdio>
#include <cstdlib>

// Debug logging — off by default.
// Enable at runtime without recompiling:
//
//   DABBADB_DEBUG=1 ./build/tests/buffer_pool_manager_test
//
// The enabled flag is cached after the first call so there is no repeated
// getenv() overhead in hot paths.

namespace dabbadb {

inline bool debug_logging_enabled() {
    static bool enabled = (std::getenv("DABBADB_DEBUG") != nullptr);
    return enabled;
}

} // namespace dabbadb

#define DLOG(fmt, ...)                                                      \
    do {                                                                    \
        if (dabbadb::debug_logging_enabled()) {                             \
            std::fprintf(stderr, "[DEBUG %s:%d] " fmt "\n",                \
                         __FILE__, __LINE__, ##__VA_ARGS__);                \
        }                                                                   \
    } while (0)
