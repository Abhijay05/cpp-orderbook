#pragma once

// Minimal self-registering unit-test framework, so the project builds with
// nothing but a C++20 compiler (no GoogleTest download needed).

#include <cstdio>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace tf {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

inline int& failure_count() {
    static int n = 0;
    return n;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

struct AbortTest {};

template <class T>
std::string show(const T& v) {
    std::ostringstream os;
    if constexpr (std::is_enum_v<T>) {
        os << static_cast<long long>(static_cast<std::underlying_type_t<T>>(v));
    } else if constexpr (requires { os << v; }) {
        os << v;
    } else {
        os << "<unprintable>";
    }
    return os.str();
}

inline void fail(const char* file, int line, const std::string& msg) {
    ++failure_count();
    std::fprintf(stderr, "    FAIL %s:%d: %s\n", file, line, msg.c_str());
}

}  // namespace tf

#define TEST(name)                                                  \
    static void name();                                             \
    static const ::tf::Registrar name##_registrar(#name, &name);    \
    static void name()

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) ::tf::fail(__FILE__, __LINE__, "CHECK(" #cond ")");       \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        const auto tf_a_ = (a);                                                        \
        const auto tf_b_ = (b);                                                        \
        if (!(tf_a_ == tf_b_)) {                                                        \
            ::tf::fail(__FILE__, __LINE__,                                              \
                       "CHECK_EQ(" #a ", " #b "): " + ::tf::show(tf_a_) + " != " +      \
                           ::tf::show(tf_b_));                                          \
        }                                                                               \
    } while (0)

#define REQUIRE(cond)                                                          \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ::tf::fail(__FILE__, __LINE__, "REQUIRE(" #cond ")");              \
            throw ::tf::AbortTest{};                                           \
        }                                                                      \
    } while (0)
