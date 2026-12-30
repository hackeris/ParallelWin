// Minimal Windows PCH for MiniEngine's two queue translation units.
// The engine-wide PCH brings in unrelated PPL and SIMD dependencies.
#pragma once
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>

#define MY_IID_PPV_ARGS IID_PPV_ARGS
#define ASSERT(x, ...)                                                                                         \
    do {                                                                                                       \
        if (!(x)) {                                                                                            \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                                          \
            std::exit(2);                                                                                      \
        }                                                                                                      \
    } while (0)
#define ASSERT_SUCCEEDED(expr)                                                                                 \
    do {                                                                                                       \
        HRESULT hr_ = (expr);                                                                                  \
        if (FAILED(hr_)) {                                                                                     \
            std::fprintf(stderr, "FAIL line %d %s hr=%08lx\n", __LINE__, #expr, (unsigned long)hr_);           \
            std::exit(2);                                                                                      \
        }                                                                                                      \
    } while (0)
