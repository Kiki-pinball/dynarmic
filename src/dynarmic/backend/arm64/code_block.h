/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <cstddef>
#include <cstdint>

#include "dynarmic/common/map_jit_arena.h"

namespace Dynarmic::Backend::Arm64 {

using MapJitRangeAllocator = Dynarmic::Common::MapJitRangeAllocator;

/// Executable code memory block for the ARM64 backend.
/// - Checks MAP_FAILED properly on all POSIX platforms.
/// - On macOS desktop, suballocates every engine (and SpinLock) out of a single
///   process-wide MAP_JIT arena so Hardened Runtime with allow-jit works with
///   many concurrent engines.
class CodeBlock {
public:
    explicit CodeBlock(std::size_t size);
    ~CodeBlock();

    CodeBlock(const CodeBlock&) = delete;
    CodeBlock& operator=(const CodeBlock&) = delete;
    CodeBlock(CodeBlock&&) = delete;
    CodeBlock& operator=(CodeBlock&&) = delete;

    std::uint32_t* ptr() const {
        return m_memory;
    }

    std::size_t size() const {
        return m_size;
    }

    void protect();
    void unprotect();
    void invalidate(std::uint32_t* mem, std::size_t size);
    void invalidate_all();
    void decommit_unused(std::size_t used_bytes);
    void reclaim_for_write();

private:
    std::uint32_t* m_memory = nullptr;
    std::size_t m_size = 0;
    std::size_t m_allocated_size = 0;
    std::size_t m_arena_offset = 0;
    std::size_t m_reusable_from = 0;
    bool m_from_shared_arena = false;
};

}  // namespace Dynarmic::Backend::Arm64
