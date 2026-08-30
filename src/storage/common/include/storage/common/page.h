// src/storage/common/include/storage/common/page.h
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace storage {

// The fundamental unit of I/O. Every read and write moves exactly one Page.
// Changing this value invalidates all existing data files.
inline constexpr std::size_t PAGE_SIZE = 4096; // 4 KB — matches most OS page sizes

using PageId = uint32_t;

class Page {
public:
    using Data = std::array<std::byte, PAGE_SIZE>;

    Page() { data_.fill(std::byte{0}); }

    // Raw access for DiskManager serialisation
          Data& data()       { return data_; }
    const Data& data() const { return data_; }

    // Convenience helpers for reading/writing typed values at a byte offset.
    // The caller is responsible for ensuring offset + sizeof(T) <= PAGE_SIZE.
    template <typename T>
    void write(std::size_t offset, const T& value) {
        std::memcpy(data_.data() + offset, &value, sizeof(T));
    }

    template <typename T>
    T read(std::size_t offset) const {
        T value;
        std::memcpy(&value, data_.data() + offset, sizeof(T));
        return value;
    }

          std::byte* raw()       { return data_.data(); }
    const std::byte* raw() const { return data_.data(); }

private:
    Data data_;
};

} // namespace storage