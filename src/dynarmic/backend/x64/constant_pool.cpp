/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/constant_pool.h"

#ifdef _WIN32
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#endif

#include <algorithm>
#include <cstring>

#include <mcl/assert.hpp>

#include "dynarmic/backend/x64/block_of_code.h"

namespace Dynarmic::Backend::X64 {

ConstantPool::ConstantPool(BlockOfCode& code, u8* pool_base, size_t size)
        : code(code), insertion_point(0) {
    const uintptr_t aligned_addr = (reinterpret_cast<uintptr_t>(pool_base) + align_size - 1) & ~(align_size - 1);
    const size_t skew = static_cast<size_t>(aligned_addr - reinterpret_cast<uintptr_t>(pool_base));
    const size_t usable = size > skew ? (size - skew) & ~(align_size - 1) : 0;
    pool = std::span<ConstantT>(
        reinterpret_cast<ConstantT*>(aligned_addr), usable / align_size);
}

Xbyak::Address ConstantPool::GetConstant(const Xbyak::AddressFrame& frame, u64 lower, u64 upper) {
    const auto constant = ConstantT(lower, upper);
    auto iter = constant_info.find(constant);
    if (iter == constant_info.end()) {
        ASSERT(insertion_point < pool.size());
#ifdef _WIN32
        const size_t needed_bytes = (insertion_point + 1) * align_size;
        if (needed_bytes > committed_bytes) {
            constexpr size_t page_size = 4096;
            const size_t pool_bytes = pool.size() * align_size;
            const size_t next_commit = std::min(pool_bytes, (needed_bytes + page_size - 1) & ~(page_size - 1));
            if (next_commit > committed_bytes) {
                void* ok = VirtualAlloc(
                    reinterpret_cast<u8*>(pool.data()) + committed_bytes,
                    next_commit - committed_bytes,
                    MEM_COMMIT,
                    PAGE_READWRITE);
                ASSERT(ok != nullptr);
                committed_bytes = next_commit;
            }
        }
#endif
        ConstantT& target_constant = pool[insertion_point];
        target_constant = constant;
        iter = constant_info.insert({constant, &target_constant}).first;
        ++insertion_point;
    }
    return frame[code.rip + iter->second];
}

}  // namespace Dynarmic::Backend::X64
