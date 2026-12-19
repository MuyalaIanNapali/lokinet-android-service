// Compatibility shim for libc++ 19 and newer (Android NDK r28+), force-included into every C++
// translation unit of the Android build (see CMakeLists.txt).
//
// libc++ 19 removed the generic std::char_traits<T> base template, so std::basic_string_view<T> and
// std::basic_string<T> no longer compile for T = unsigned char, signed char or std::byte.
// Lokinet 0.9.16 uses those (llarp/util/buffer.hpp byte_view_t, llarp/quic/*.hpp bstring_view,
// std::basic_string_view<uint8_t> in llarp/quic/connection.*), as do some Oxen dependencies.
//
// This header provides the specialisations libc++ used to supply implicitly.  Specialising
// std::char_traits for these types is formally not allowed by the standard (they are not
// program-defined types), but it is what libc++ itself did before 19 and is the established
// stop-gap.  The real fix is moving those views to std::span, which would touch protocol code
// shared with the server daemon, so it is deferred.  The daemon (GCC/libstdc++) does not need this.
#pragma once

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <ios>
#include <string>

#if defined(_LIBCPP_VERSION) && _LIBCPP_VERSION >= 190000

namespace lokinet_compat
{
    template <class CharT, class IntT>
    struct byte_char_traits
    {
        using char_type = CharT;
        using int_type = IntT;
        using off_type = std::streamoff;
        using pos_type = std::streampos;
        using state_type = std::mbstate_t;

        static constexpr void assign(char_type& r, const char_type& a) noexcept { r = a; }
        static constexpr bool eq(char_type a, char_type b) noexcept { return a == b; }
        static constexpr bool lt(char_type a, char_type b) noexcept
        {
            return static_cast<unsigned char>(a) < static_cast<unsigned char>(b);
        }

        static constexpr int compare(const char_type* a, const char_type* b, size_t n) noexcept
        {
            for (; n; --n, ++a, ++b)
            {
                if (lt(*a, *b))
                    return -1;
                if (lt(*b, *a))
                    return 1;
            }
            return 0;
        }

        static constexpr size_t length(const char_type* s) noexcept
        {
            size_t n = 0;
            while (!eq(s[n], char_type{}))
                ++n;
            return n;
        }

        static constexpr const char_type* find(const char_type* s, size_t n, const char_type& a) noexcept
        {
            for (; n; --n, ++s)
                if (eq(*s, a))
                    return s;
            return nullptr;
        }

        static constexpr char_type* move(char_type* d, const char_type* s, size_t n) noexcept
        {
            if (n == 0)
                return d;
            if (__builtin_is_constant_evaluated())
            {
                if (d < s)
                    for (size_t i = 0; i < n; ++i)
                        d[i] = s[i];
                else
                    for (size_t i = n; i > 0; --i)
                        d[i - 1] = s[i - 1];
                return d;
            }
            std::memmove(d, s, n);
            return d;
        }

        static constexpr char_type* copy(char_type* d, const char_type* s, size_t n) noexcept
        {
            if (n == 0)
                return d;
            if (__builtin_is_constant_evaluated())
            {
                for (size_t i = 0; i < n; ++i)
                    d[i] = s[i];
                return d;
            }
            std::memcpy(d, s, n);
            return d;
        }

        static constexpr char_type* assign(char_type* s, size_t n, char_type a) noexcept
        {
            for (size_t i = 0; i < n; ++i)
                s[i] = a;
            return s;
        }

        static constexpr int_type not_eof(int_type c) noexcept { return eq_int_type(c, eof()) ? ~eof() : c; }
        static constexpr char_type to_char_type(int_type c) noexcept { return static_cast<char_type>(c); }
        static constexpr int_type to_int_type(char_type c) noexcept
        {
            return static_cast<int_type>(static_cast<unsigned char>(c));
        }
        static constexpr bool eq_int_type(int_type a, int_type b) noexcept { return a == b; }
        static constexpr int_type eof() noexcept { return static_cast<int_type>(-1); }
    };
}  // namespace lokinet_compat

namespace std
{
    template <>
    struct char_traits<unsigned char> : lokinet_compat::byte_char_traits<unsigned char, unsigned int>
    {};
    template <>
    struct char_traits<signed char> : lokinet_compat::byte_char_traits<signed char, int>
    {};
    template <>
    struct char_traits<std::byte> : lokinet_compat::byte_char_traits<std::byte, unsigned int>
    {
        // std::byte has no implicit conversions; override the helpers that cast.
        static constexpr bool lt(std::byte a, std::byte b) noexcept { return a < b; }
        static constexpr int compare(const std::byte* a, const std::byte* b, size_t n) noexcept
        {
            for (; n; --n, ++a, ++b)
            {
                if (*a < *b)
                    return -1;
                if (*b < *a)
                    return 1;
            }
            return 0;
        }
        static constexpr std::byte to_char_type(unsigned int c) noexcept { return static_cast<std::byte>(c); }
        static constexpr unsigned int to_int_type(std::byte c) noexcept { return std::to_integer<unsigned int>(c); }
    };
}  // namespace std

#endif  // libc++ >= 19
#endif  // __cplusplus
