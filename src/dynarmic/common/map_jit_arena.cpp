/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/common/map_jit_arena.h"

#include <array>
#include <mutex>

#if defined(_WIN32)
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <sys/mman.h>
#    include <unistd.h>
#endif

namespace Dynarmic::Common {

std::size_t HostPageSize() {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize ? static_cast<std::size_t>(info.dwPageSize) : 4096u;
#else
    const long page = sysconf(_SC_PAGESIZE);
    return page > 0 ? static_cast<std::size_t>(page) : 4096u;
#endif
}

#if defined(__APPLE__) && !TARGET_OS_IPHONE

namespace {

std::mutex& ArenaMutex() {
    // Immortal so static-storage users (e.g. SpinLock) can safely return their
    // slices during process teardown.
    static auto* mutex = new std::mutex();
    return *mutex;
}

}  // namespace

SharedMapJitArena& SharedMapJitArena::Instance() {
    static auto* arena = new SharedMapJitArena();
    return *arena;
}

bool SharedMapJitArena::EnsureInitializedLocked() {
    if (base_ != nullptr) {
        return true;
    }
    page_size_ = HostPageSize();
    constexpr std::array<std::size_t, 3> kArenaCandidates{
        std::size_t{4} << 30,
        std::size_t{2} << 30,
        std::size_t{1} << 30,
    };
    for (const std::size_t candidate : kArenaCandidates) {
        void* raw = mmap(nullptr, candidate, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
        if (raw != MAP_FAILED) {
            base_ = static_cast<std::uint8_t*>(raw);
            allocator_.Reset(candidate);
            return true;
        }
    }
    return false;
}

bool SharedMapJitArena::Allocate(std::size_t size, void*& out_ptr, std::size_t& out_offset, std::size_t& out_allocated) {
    std::lock_guard<std::mutex> lock{ArenaMutex()};
    if (!EnsureInitializedLocked()) {
        return false;
    }
    const auto range = allocator_.Allocate(size, page_size_);
    if (!range) {
        return false;
    }
    // Transition pages previously released with MADV_FREE_REUSABLE back to
    // active accounting before the caller writes into them.
    (void)madvise(base_ + range->offset, range->size, MADV_FREE_REUSE);
    out_ptr = base_ + range->offset;
    out_offset = range->offset;
    out_allocated = range->size;
    return true;
}

void SharedMapJitArena::Free(std::size_t offset, std::size_t allocated) {
    std::lock_guard<std::mutex> lock{ArenaMutex()};
    if (!base_ || allocated == 0) {
        return;
    }
    (void)madvise(base_ + offset, allocated, MADV_FREE_REUSABLE);
    allocator_.Free(offset, allocated);
}

void SharedMapJitArena::MarkReusable(void* ptr, std::size_t size) {
    if (!ptr || size == 0) {
        return;
    }
    (void)madvise(ptr, size, MADV_FREE_REUSABLE);
}

void SharedMapJitArena::MarkReuse(void* ptr, std::size_t size) {
    if (!ptr || size == 0) {
        return;
    }
    (void)madvise(ptr, size, MADV_FREE_REUSE);
}

#endif

}  // namespace Dynarmic::Common
