#pragma once
// thread_own.h (ps5, Grapnel Shot Next, 2026-12-28): a file's variables of a thread in one object, asked for once a function.
//
// The PS5's build has emulated thread_locals: each use of one is a call (host/posix/ps5_tls.c). In Castle Town the render thread made
// 494,000 of them a frame, 196 a draw, most in functions that need a dozen of the variables together (build_descriptors 31). THREAD_OWN(Type,
// name) makes name(), the calling thread's Type. Which object that is never changes in a thread's life, so on the PS5 the function is const
// to the compiler: one call serves a whole function, its loops and what is inlined into it. Elsewhere it is the thread_local it was,
// reached directly.
//
// Type's members have constant initial values and no destructor (constinit: neither a guard nor an init function). An object that needs
// either is a pointer in it: OWN_OBJECT in vk_draw.cpp.
#ifdef __PROSPERO__
#define THREAD_OWN(type, name)                 \
    constinit thread_local type name##_tls{};  \
    [[gnu::const, gnu::noinline]] type& name() { return name##_tls; }
#else
#define THREAD_OWN(type, name)                 \
    constinit thread_local type name##_tls{};  \
    inline type& name() { return name##_tls; }
#endif
