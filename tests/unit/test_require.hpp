#pragma once

#include <cstdlib>
#include <iostream>

namespace q512::test {

[[noreturn]] inline void Fail(
    const char* expression,
    const char* file,
    int line)
{
    std::cerr
        << std::dec
        << file
        << ':'
        << line
        << ": requirement failed: "
        << expression
        << '\n';

    std::abort();
}

} // namespace q512::test

#define Q512_REQUIRE(...)                                         \
    do {                                                            \
        if (!(__VA_ARGS__)) {                                       \
            ::q512::test::Fail(#__VA_ARGS__, __FILE__, __LINE__); \
        }                                                           \
    } while (false)
