#pragma once

#include <cstdint>
#include <cstring>
#include <tuple>
#include <type_traits>

namespace pntgl {

enum class Scalar : uint32_t {
#define GL11_ENTRY(name) name,
#include "gl11_commands.inc"
};

// The Windows x86, x64 and ARM64 clients and the ARM64 renderer are all
// little-endian. Pack each GL scalar separately, without ABI padding.
// MapGrid2d has the largest payload (two GLint and four GLdouble).
struct GL11Command {
    Scalar function;
    unsigned char data[40];

    template<typename... Args>
    static GL11Command pack(Scalar function, Args... args)
    {
        check<Args...>();
        GL11Command command{function, {}};
        auto* dst = command.data;
        ((std::memcpy(dst, &args, sizeof(args)), dst += sizeof(args)), ...);
        return command;
    }

    template<typename R, typename... Args>
    uint32_t invoke(R (*fn)(Args...)) const
    {
        check<Args...>();
        const auto* src = data;
        // Braced initialization sequences the reads in parameter order.
        std::tuple<Args...> args{read<Args>(src)...};
        if constexpr (std::is_void_v<R>) {
            std::apply(fn, args);
            return 0;
        } else {
            static_assert(std::is_integral_v<R> && sizeof(R) <= sizeof(uint32_t));
            return std::apply(fn, args);
        }
    }

private:
    template<typename... Args>
    static constexpr void check()
    {
        static_assert((std::is_arithmetic_v<Args> && ...));
        static_assert((0 + ... + sizeof(Args)) <= sizeof(data));
    }

    template<typename T>
    static T read(const unsigned char*& src)
    {
        T value;
        std::memcpy(&value, src, sizeof(value));
        src += sizeof(value);
        return value;
    }
};

static_assert(sizeof(GL11Command) == 44);
constexpr uint32_t kMaxGL11Commands = 1024;

} // namespace pntgl
