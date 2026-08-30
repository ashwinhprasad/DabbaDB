// src/access_method/heap/include/access_method/heap/rid.h
#pragma once

#include "storage/page_directory/page_directory.h" // for LogicalPageId

#include <cstdint>

namespace access_method {

// Identifies one record: the logical page it lives on, plus its slot number
// within that page's slot directory.
struct RID {
    storage::LogicalPageId page_id  = storage::INVALID_LOGICAL_PAGE_ID;
    uint16_t                slot_num = 0;

    bool operator==(const RID& other) const {
        return page_id == other.page_id && slot_num == other.slot_num;
    }
};

} // namespace access_method
