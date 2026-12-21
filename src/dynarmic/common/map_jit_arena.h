/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#if defined(__APPLE__)
#    include <TargetConditionals.h>
#endif

namespace Dynarmic::Common {

/// Free-list range suballocator backing the process-wide MAP_JIT arena on macOS.
/// Exposed in the header so host-independent unit tests can verify alignment,
/// splitting, coalescing, and exhaustion directly on any host architecture.
class MapJitRangeAllocator {
public:
    struct Range {
        std::size_t offset;
        std::size_t size;
    };

    explicit MapJitRangeAllocator(std::size_t total_size = 0)
            : total_size_(total_size) {
        if (total_size_ > 0) {
            free_ranges_.push_back(Range{0, total_size_});
        }
    }

    void Reset(std::size_t total_size) {
        total_size_ = total_size;
        used_bytes_ = 0;
        free_ranges_.clear();
        if (total_size_ > 0) {
            free_ranges_.push_back(Range{0, total_size_});
        }
    }

    static std::size_t AlignUp(std::size_t value, std::size_t alignment) {
        if (alignment <= 1) {
            return value;
        }
        const std::size_t rem = value % alignment;
        if (rem == 0) {
            return value;
        }
        if (value > SIZE_MAX - (alignment - rem)) {
            return 0;
        }
        return value + (alignment - rem);
    }

    std::optional<Range> Allocate(std::size_t size, std::size_t alignment) {
        if (size == 0) {
            return std::nullopt;
        }
        const std::size_t aligned_size = AlignUp(size, alignment);
        if (aligned_size == 0 || aligned_size > total_size_) {
            return std::nullopt;
        }
        for (auto it = free_ranges_.begin(); it != free_ranges_.end(); ++it) {
            const std::size_t aligned_offset = AlignUp(it->offset, alignment);
            if (aligned_offset < it->offset) {
                continue;
            }
            const std::size_t pad = aligned_offset - it->offset;
            if (it->size < pad || it->size - pad < aligned_size) {
                continue;
            }
            const std::size_t tail = it->size - pad - aligned_size;
            const std::size_t tail_offset = aligned_offset + aligned_size;
            if (pad > 0 && tail > 0) {
                it->size = pad;
                free_ranges_.insert(std::next(it), Range{tail_offset, tail});
            } else if (pad > 0) {
                it->size = pad;
            } else if (tail > 0) {
                it->offset = tail_offset;
                it->size = tail;
            } else {
                free_ranges_.erase(it);
            }
            used_bytes_ += aligned_size;
            return Range{aligned_offset, aligned_size};
        }
        return std::nullopt;
    }

    void Free(std::size_t offset, std::size_t size) {
        if (size == 0 || offset > total_size_ || size > total_size_ - offset) {
            return;
        }
        auto it = std::lower_bound(
            free_ranges_.begin(), free_ranges_.end(), offset,
            [](const Range& r, std::size_t off) { return r.offset < off; });
        it = free_ranges_.insert(it, Range{offset, size});
        if (it != free_ranges_.begin()) {
            auto prev = std::prev(it);
            if (prev->offset + prev->size == it->offset) {
                prev->size += it->size;
                it = free_ranges_.erase(it);
                it = prev;
            }
        }
        auto next = std::next(it);
        if (next != free_ranges_.end() && it->offset + it->size == next->offset) {
            it->size += next->size;
            free_ranges_.erase(next);
        }
        if (used_bytes_ >= size) {
            used_bytes_ -= size;
        } else {
            used_bytes_ = 0;
        }
    }

    std::size_t TotalBytes() const { return total_size_; }
    std::size_t UsedBytes() const { return used_bytes_; }
    std::size_t FreeBlockCount() const { return free_ranges_.size(); }

private:
    std::size_t total_size_ = 0;
    std::size_t used_bytes_ = 0;
    std::vector<Range> free_ranges_;
};

std::size_t HostPageSize();

#if defined(__APPLE__) && !TARGET_OS_IPHONE

/// Apple Hardened Runtime with com.apple.security.cs.allow-jit permits only one
/// MAP_JIT region per process on both Apple Silicon and Intel macOS. Reserve a
/// single demand-paged virtual arena and suballocate all JIT code caches and
/// SpinLock stubs from it.
class SharedMapJitArena {
public:
    static SharedMapJitArena& Instance();

    bool Allocate(std::size_t size, void*& out_ptr, std::size_t& out_offset, std::size_t& out_allocated);
    void Free(std::size_t offset, std::size_t allocated);
    void MarkReusable(void* ptr, std::size_t size);
    void MarkReuse(void* ptr, std::size_t size);

private:
    bool EnsureInitializedLocked();

    std::uint8_t* base_ = nullptr;
    std::size_t page_size_ = 16384;
    MapJitRangeAllocator allocator_;
};

#endif

}  // namespace Dynarmic::Common
