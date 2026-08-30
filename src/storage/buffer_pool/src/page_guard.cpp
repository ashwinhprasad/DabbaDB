// src/storage/buffer_pool/src/page_guard.cpp
#include "storage/buffer_pool/page_guard.h"

#include "storage/buffer_pool/buffer_pool_manager.h"

namespace storage {

// ─── ReadPageGuard ────────────────────────────────────────────────────────────

ReadPageGuard::ReadPageGuard(ReadPageGuard&& other) noexcept
    : bpm_(other.bpm_),
      frame_index_(other.frame_index_),
      page_id_(other.page_id_),
      page_(other.page_) {
    // Clearing bpm_ is what makes the source a no-op on destruction.
    other.bpm_         = nullptr;
    other.frame_index_ = INVALID_FRAME_ID;
    other.page_id_     = INVALID_LOGICAL_PAGE_ID;
    other.page_        = nullptr;
}

ReadPageGuard& ReadPageGuard::operator=(ReadPageGuard&& other) noexcept {
    // Self-move must NOT release the latch we still own.
    if (this == &other) {
        return *this;
    }

    drop(); // release whatever we currently hold

    bpm_         = other.bpm_;
    frame_index_ = other.frame_index_;
    page_id_     = other.page_id_;
    page_        = other.page_;

    other.bpm_         = nullptr;
    other.frame_index_ = INVALID_FRAME_ID;
    other.page_id_     = INVALID_LOGICAL_PAGE_ID;
    other.page_        = nullptr;
    return *this;
}

void ReadPageGuard::drop() {
    if (bpm_ == nullptr) {
        return; // invalid or already dropped — idempotent
    }

    BufferPoolManager* bpm         = bpm_;
    const FrameId      frame_index = frame_index_;

    // Invalidate before calling out, so a reentrant destruction cannot
    // double-release.
    bpm_         = nullptr;
    frame_index_ = INVALID_FRAME_ID;
    page_id_     = INVALID_LOGICAL_PAGE_ID;
    page_        = nullptr;

    bpm->releaseRead(frame_index);
}

ReadPageGuard::~ReadPageGuard() { drop(); }

// ─── WritePageGuard ───────────────────────────────────────────────────────────

WritePageGuard::WritePageGuard(WritePageGuard&& other) noexcept
    : bpm_(other.bpm_),
      frame_index_(other.frame_index_),
      page_id_(other.page_id_),
      page_(other.page_),
      is_dirty_(other.is_dirty_) {
    other.bpm_         = nullptr;
    other.frame_index_ = INVALID_FRAME_ID;
    other.page_id_     = INVALID_LOGICAL_PAGE_ID;
    other.page_        = nullptr;
    other.is_dirty_    = nullptr;
}

WritePageGuard& WritePageGuard::operator=(WritePageGuard&& other) noexcept {
    if (this == &other) {
        return *this;
    }

    drop();

    bpm_         = other.bpm_;
    frame_index_ = other.frame_index_;
    page_id_     = other.page_id_;
    page_        = other.page_;
    is_dirty_    = other.is_dirty_;

    other.bpm_         = nullptr;
    other.frame_index_ = INVALID_FRAME_ID;
    other.page_id_     = INVALID_LOGICAL_PAGE_ID;
    other.page_        = nullptr;
    other.is_dirty_    = nullptr;
    return *this;
}

void WritePageGuard::drop() {
    if (bpm_ == nullptr) {
        return;
    }

    BufferPoolManager* bpm         = bpm_;
    const FrameId      frame_index = frame_index_;

    bpm_         = nullptr;
    frame_index_ = INVALID_FRAME_ID;
    page_id_     = INVALID_LOGICAL_PAGE_ID;
    page_        = nullptr;
    is_dirty_    = nullptr;

    bpm->releaseWrite(frame_index);
}

WritePageGuard::~WritePageGuard() { drop(); }

} // namespace storage
