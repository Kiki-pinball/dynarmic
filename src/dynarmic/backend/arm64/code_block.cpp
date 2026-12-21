/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD AND MIT
 *
 * Portions derived from Oaknut (code_block_mmap.hpp):
 * MIT License
 *
 * Copyright (c) 2022 merryhime <https://mary.rs>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "dynarmic/backend/arm64/code_block.h"

#include <algorithm>
#include <atomic>
#include <new>

#if defined(_WIN32)
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#elif defined(__APPLE__)
#    include <TargetConditionals.h>
#    include <libkern/OSCacheControl.h>
#    include <pthread.h>
#    include <sys/mman.h>
#    include <unistd.h>
#else
#    include <sys/mman.h>
#    include <unistd.h>
#endif

namespace Dynarmic::Backend::Arm64 {

CodeBlock::CodeBlock(std::size_t size)
        : m_size(size) {
    if (size == 0) {
        throw std::bad_alloc{};
    }
    const std::size_t page_size = Dynarmic::Common::HostPageSize();
    const std::size_t aligned_size = MapJitRangeAllocator::AlignUp(size, page_size);
    if (aligned_size == 0) {
        throw std::bad_alloc{};
    }

#if defined(_WIN32)
    void* raw = VirtualAlloc(nullptr, aligned_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (raw == nullptr) {
        throw std::bad_alloc{};
    }
    m_memory = static_cast<std::uint32_t*>(raw);
    m_allocated_size = aligned_size;
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
    void* raw = nullptr;
    if (!Dynarmic::Common::SharedMapJitArena::Instance().Allocate(aligned_size, raw, m_arena_offset, m_allocated_size)) {
        throw std::bad_alloc{};
    }
    m_memory = static_cast<std::uint32_t*>(raw);
    m_from_shared_arena = true;
#else
#    if defined(__APPLE__) && TARGET_OS_IPHONE
    void* raw = mmap(nullptr, aligned_size, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#    elif defined(__NetBSD__)
    void* raw = mmap(nullptr, aligned_size, PROT_MPROTECT(PROT_READ | PROT_WRITE | PROT_EXEC), MAP_ANON | MAP_PRIVATE, -1, 0);
#    elif defined(__OpenBSD__)
    void* raw = mmap(nullptr, aligned_size, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#    else
    void* raw = mmap(nullptr, aligned_size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#    endif
    if (raw == MAP_FAILED || raw == nullptr) {
        throw std::bad_alloc{};
    }
    m_memory = static_cast<std::uint32_t*>(raw);
    m_allocated_size = aligned_size;
#endif
    m_reusable_from = m_allocated_size;
}

CodeBlock::~CodeBlock() {
    if (m_memory == nullptr) {
        return;
    }
#if defined(_WIN32)
    VirtualFree(static_cast<void*>(m_memory), 0, MEM_RELEASE);
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
    if (m_from_shared_arena) {
        Dynarmic::Common::SharedMapJitArena::Instance().Free(m_arena_offset, m_allocated_size);
    }
#else
    munmap(static_cast<void*>(m_memory), m_allocated_size);
#endif
}

void CodeBlock::protect() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    pthread_jit_write_protect_np(1);
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
    mprotect(static_cast<void*>(m_memory), m_allocated_size, PROT_READ | PROT_EXEC);
#endif
}

void CodeBlock::unprotect() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    pthread_jit_write_protect_np(0);
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
    mprotect(static_cast<void*>(m_memory), m_allocated_size, PROT_READ | PROT_WRITE);
#endif
}

void CodeBlock::invalidate(std::uint32_t* mem, std::size_t size) {
    if (!mem || size == 0) {
        return;
    }
#if defined(__APPLE__)
    sys_icache_invalidate(mem, size);
#elif defined(_WIN32)
    FlushInstructionCache(GetCurrentProcess(), mem, size);
#else
    static std::atomic<std::size_t> icache_line_size{0x10000};
    static std::atomic<std::size_t> dcache_line_size{0x10000};

    std::uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0"
                     : "=r"(ctr));

    auto atomic_min = [](std::atomic<std::size_t>& target, std::size_t candidate) {
        std::size_t cur = target.load(std::memory_order_relaxed);
        while (candidate < cur &&
               !target.compare_exchange_weak(cur, candidate, std::memory_order_relaxed)) {
        }
        return std::min(cur, candidate);
    };

    const std::size_t isize = atomic_min(icache_line_size, std::size_t{4} << ((ctr >> 0) & 0xf));
    const std::size_t dsize = atomic_min(dcache_line_size, std::size_t{4} << ((ctr >> 16) & 0xf));

    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(mem) + size;

    for (std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(mem) & ~(dsize - 1); addr < end; addr += dsize) {
        __asm__ volatile("dc cvau, %0"
                         :
                         : "r"(addr)
                         : "memory");
    }
    __asm__ volatile("dsb ish\n"
                     :
                     :
                     : "memory");

    for (std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(mem) & ~(isize - 1); addr < end; addr += isize) {
        __asm__ volatile("ic ivau, %0"
                         :
                         : "r"(addr)
                         : "memory");
    }
    __asm__ volatile("dsb ish\n"
                     "isb\n"
                     :
                     :
                     : "memory");
#endif
}

void CodeBlock::invalidate_all() {
    invalidate(m_memory, m_size);
}

void CodeBlock::decommit_unused(std::size_t used_bytes) {
    if (!m_memory || used_bytes >= m_allocated_size) {
        return;
    }
    const std::size_t page_size = Dynarmic::Common::HostPageSize();
    const std::size_t keep = MapJitRangeAllocator::AlignUp(used_bytes, page_size);
    if (keep == 0 || keep >= m_allocated_size) {
        return;
    }
    auto* tail = reinterpret_cast<std::uint8_t*>(m_memory) + keep;
    const std::size_t drop = m_allocated_size - keep;
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    Dynarmic::Common::SharedMapJitArena::Instance().MarkReusable(tail, drop);
    m_reusable_from = std::min(m_reusable_from, keep);
#elif defined(__APPLE__)
    (void)madvise(tail, drop, MADV_FREE_REUSABLE);
    m_reusable_from = std::min(m_reusable_from, keep);
#elif !defined(_WIN32)
    (void)madvise(tail, drop, MADV_DONTNEED);
#else
    (void)tail;
    (void)drop;
#endif
}

void CodeBlock::reclaim_for_write() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    if (m_reusable_from < m_allocated_size) {
        auto* tail = reinterpret_cast<std::uint8_t*>(m_memory) + m_reusable_from;
        Dynarmic::Common::SharedMapJitArena::Instance().MarkReuse(tail, m_allocated_size - m_reusable_from);
        m_reusable_from = m_allocated_size;
    }
#elif defined(__APPLE__)
    if (m_reusable_from < m_allocated_size) {
        auto* tail = reinterpret_cast<std::uint8_t*>(m_memory) + m_reusable_from;
        (void)madvise(tail, m_allocated_size - m_reusable_from, MADV_FREE_REUSE);
        m_reusable_from = m_allocated_size;
    }
#endif
}

}  // namespace Dynarmic::Backend::Arm64
