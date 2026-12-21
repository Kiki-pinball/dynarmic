/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <cstring>
#include <mutex>

#include <xbyak/xbyak.h>

#if defined(__APPLE__)
#    include <TargetConditionals.h>
#endif

#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/hostloc.h"
#include "dynarmic/common/map_jit_arena.h"
#include "dynarmic/common/spin_lock.h"

namespace Dynarmic {

void EmitSpinLockLock(Xbyak::CodeGenerator& code, Xbyak::Reg64 ptr, Xbyak::Reg32 tmp) {
    Xbyak::Label start, loop;

    code.jmp(start);
    code.L(loop);
    code.pause();
    code.L(start);
    code.mov(tmp, 1);
    code.lock();
    code.xchg(code.dword[ptr], tmp);
    code.test(tmp, tmp);
    code.jnz(loop);
}

void EmitSpinLockUnlock(Xbyak::CodeGenerator& code, Xbyak::Reg64 ptr, Xbyak::Reg32 tmp) {
    code.xor_(tmp, tmp);
    code.xchg(code.dword[ptr], tmp);
    code.mfence();
}

namespace {

#if defined(__APPLE__) && !TARGET_OS_IPHONE
class SpinLockMacAllocator final : public Xbyak::Allocator {
public:
    struct Header {
        std::size_t offset;
        std::size_t allocated;
    };

    std::uint8_t* alloc(std::size_t size) override {
        const std::size_t page_size = Dynarmic::Common::HostPageSize();
        if (size > SIZE_MAX - page_size) {
            throw Xbyak::Error(Xbyak::ERR_CANT_ALLOC);
        }
        void* raw = nullptr;
        std::size_t offset = 0;
        std::size_t allocated = 0;
        if (!Dynarmic::Common::SharedMapJitArena::Instance().Allocate(size + page_size, raw, offset, allocated)) {
            throw Xbyak::Error(Xbyak::ERR_CANT_ALLOC);
        }
        const Header header{offset, allocated};
        std::memcpy(raw, &header, sizeof(header));
        return static_cast<std::uint8_t*>(raw) + page_size;
    }

    void free(std::uint8_t* p) override {
        if (!p) {
            return;
        }
        const std::size_t page_size = Dynarmic::Common::HostPageSize();
        Header header{};
        std::memcpy(&header, p - page_size, sizeof(header));
        Dynarmic::Common::SharedMapJitArena::Instance().Free(header.offset, header.allocated);
    }

    bool useProtect() const override { return false; }
};

SpinLockMacAllocator spin_lock_mac_allocator;
#endif

struct SpinLockImpl {
    void Initialize();

#if defined(__APPLE__) && !TARGET_OS_IPHONE
    Xbyak::CodeGenerator code{4096, nullptr, &spin_lock_mac_allocator};
#else
    Xbyak::CodeGenerator code;
#endif

    void (*lock)(volatile int*);
    void (*unlock)(volatile int*);
};

std::once_flag flag;
SpinLockImpl impl;

void SpinLockImpl::Initialize() {
    const Xbyak::Reg64 ABI_PARAM1 = Backend::X64::HostLocToReg64(Backend::X64::ABI_PARAM1);

    code.align();
    lock = code.getCurr<void (*)(volatile int*)>();
    EmitSpinLockLock(code, ABI_PARAM1, code.eax);
    code.ret();

    code.align();
    unlock = code.getCurr<void (*)(volatile int*)>();
    EmitSpinLockUnlock(code, ABI_PARAM1, code.eax);
    code.ret();
}

}  // namespace

void SpinLock::Lock() {
    std::call_once(flag, &SpinLockImpl::Initialize, impl);
    impl.lock(&storage);
}

void SpinLock::Unlock() {
    std::call_once(flag, &SpinLockImpl::Initialize, impl);
    impl.unlock(&storage);
}

}  // namespace Dynarmic
