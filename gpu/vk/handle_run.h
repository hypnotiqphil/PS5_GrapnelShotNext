// (Grapnel Shot Next, 28/12/2026) What a texture's handle program answers (shader_recompiler/shader_info.h, EvaluateHandleProgram) without
// clearing 1,280 bytes for each one. A draw asks for one or two (2,978 a frame in Castle Town), each some ten operations long, and the
// clearing was most of it; Oberon measured the same 0.4 ms of a frame on a PS5 (its handle_eval.h). That function is part of the
// translator, whose sources stay as they are (the shader stamp), so the draw path has its own.
//
// The same operations on the same words in the same order: a stack of 64 words that a push past its end leaves as it is and that gives 0
// when it is empty, 256 slots that are 0 until something is kept in them, and 0 for a program that is not one (an operation it does not
// know, or not one word left at its end). tests/test_handle_run.py runs both on programs made at random
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "shader_recompiler/shader_info.h"

namespace handle_run {

/// EvaluateHandleProgram(code, cbuf, storage, element).value_or(0)
template <class Cbuf, class Storage>
inline uint32_t run(std::span<const uint32_t> code, Cbuf&& cbuf, Storage&& storage, uint32_t element) {
    using Op = Shader::HandleOp;
    uint32_t stack[64], slots[256];
    uint64_t kept[4] = {};   // (the slots that something is kept in, a bit each)
    size_t n = 0;
    const uint32_t* at = code.data();
    const uint32_t* const end = at + code.size();
    const auto word = [&]() -> uint32_t { return at != end ? *at++ : 0u; };
    const auto pop = [&]() -> uint32_t { return n ? stack[--n] : 0u; };
    const auto push = [&](uint32_t v) {
        if (n < 64) [[likely]] stack[n++] = v;
    };
    while (at != end) {
        const Op op = static_cast<Op>(*at++);
        switch (op) {
        case Op::Immediate: push(word()); continue;
        case Op::Cbuf: {
            const uint32_t index = word(), offset = word();
            push(cbuf(index, offset));
            continue;
        }
        case Op::CbufDynamic: {
            const uint32_t index = word();
            push(cbuf(index, pop()));
            continue;
        }
        case Op::Storage: {
            const uint32_t binding = word();
            push(storage(binding, pop()));
            continue;
        }
        case Op::Neg: push(0u - pop()); continue;
        case Op::Not: push(~pop()); continue;
        case Op::LNot: push(pop() == 0); continue;
        case Op::Tee: {
            const uint32_t slot = word();
            if (slot < 256 && n) slots[slot] = stack[n - 1], kept[slot >> 6] |= 1ull << (slot & 63);
            continue;
        }
        case Op::Load: {
            const uint32_t slot = word();
            push(slot < 256 && (kept[slot >> 6] >> (slot & 63) & 1) ? slots[slot] : 0u);
            continue;
        }
        case Op::Index: push(element); continue;
        case Op::Select: {
            const uint32_t no = pop(), yes = pop(), which = pop();
            push(which ? yes : no);
            continue;
        }
        default: break;
        }
        const uint32_t b = pop(), a = pop();
        const int32_t sa = (int32_t)a, sb = (int32_t)b;
        switch (op) {
        case Op::Add: push(a + b); break;
        case Op::Sub: push(a - b); break;
        case Op::Mul: push(a * b); break;
        case Op::And: push(a & b); break;
        case Op::Or: push(a | b); break;
        case Op::Xor: push(a ^ b); break;
        case Op::Shl: push(b >= 32 ? 0u : a << b); break;
        case Op::Shr: push(b >= 32 ? 0u : a >> b); break;
        case Op::Sar: push((uint32_t)(sa >> (b >= 32 ? 31 : b))); break;
        case Op::UMin: push(a < b ? a : b); break;
        case Op::UMax: push(a > b ? a : b); break;
        case Op::SMin: push((uint32_t)(sa < sb ? sa : sb)); break;
        case Op::SMax: push((uint32_t)(sa > sb ? sa : sb)); break;
        case Op::SLt: push(sa < sb); break;
        case Op::SLe: push(sa <= sb); break;
        case Op::SGt: push(sa > sb); break;
        case Op::SGe: push(sa >= sb); break;
        case Op::ULt: push(a < b); break;
        case Op::ULe: push(a <= b); break;
        case Op::UGt: push(a > b); break;
        case Op::UGe: push(a >= b); break;
        case Op::Eq: push(a == b); break;
        case Op::Ne: push(a != b); break;
        case Op::LAnd: push(a != 0 && b != 0); break;
        case Op::LOr: push(a != 0 || b != 0); break;
        case Op::LXor: push((a != 0) != (b != 0)); break;
        default: return 0;
        }
    }
    return n == 1 ? stack[0] : 0;
}

}   // namespace handle_run
