// A tiny self-registering test framework.
//
//   TEST(suite, name) { CHECK(x); CHECK_EQ(a, b); REQUIRE(ptr != nullptr); }
//
// The runner (tests/main.cpp) takes --list, --suite <name> and --test <suite.name>.
#pragma once

#include <cmath>
#include <cstdio>
#include <type_traits>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace testing {

struct Case {
    std::string suite;
    std::string name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* suite, const char* name, std::function<void()> fn) {
        registry().push_back({suite, name, std::move(fn)});
    }
};

struct RequireFailed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline int& failures() {
    static int n = 0;
    return n;
}

inline void report(const char* file, int line, const std::string& msg) {
    ++failures();
    std::ostringstream ss;
    ss << "  " << file << ":" << line << ": " << msg << "\n";
    std::fputs(ss.str().c_str(), stderr);
}

template <typename T>
std::string show(const T& v) {
    if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, const char*>) {
        return "\"" + std::string(v) + "\"";
    } else if constexpr (std::is_same_v<T, bool>) {
        return v ? "true" : "false";
    } else if constexpr (requires(std::ostream& os, const T& x) { os << x; }) {
        std::ostringstream ss;
        ss << v;
        return ss.str();
    } else {
        return "<value>";
    }
}

}  // namespace testing

#define TEST_CONCAT2(a, b) a##b
#define TEST_CONCAT(a, b) TEST_CONCAT2(a, b)

#define TEST(suite, name)                                                                       \
    static void TEST_CONCAT(test_##suite##_, name)();                                           \
    static ::testing::Registrar TEST_CONCAT(reg_##suite##_, name)(#suite, #name,                \
                                                                   TEST_CONCAT(test_##suite##_, name)); \
    static void TEST_CONCAT(test_##suite##_, name)()

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) ::testing::report(__FILE__, __LINE__, "CHECK(" #cond ") failed"); \
    } while (0)

#define REQUIRE(cond)                                                                    \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            ::testing::report(__FILE__, __LINE__, "REQUIRE(" #cond ") failed");          \
            throw ::testing::RequireFailed("require");                                   \
        }                                                                                \
    } while (0)

#define CHECK_EQ(a, b)                                                                              \
    do {                                                                                            \
        auto _va = (a);  /* copies: (a) may refer into a temporary */                         \
        auto _vb = (b);                                                                             \
        if (!(_va == _vb))                                                                          \
            ::testing::report(__FILE__, __LINE__,                                                   \
                              "CHECK_EQ(" #a ", " #b ") failed: " + ::testing::show(_va) + " vs " + \
                                  ::testing::show(_vb));                                            \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                           \
    do {                                                                                                \
        double _va = (a), _vb = (b);                                                                    \
        if (!(std::fabs(_va - _vb) <= (eps)))                                                           \
            ::testing::report(__FILE__, __LINE__,                                                       \
                              "CHECK_NEAR(" #a ", " #b ") failed: " + ::testing::show(_va) + " vs " +   \
                                  ::testing::show(_vb));                                                \
    } while (0)

#define CHECK_THROWS(expr)                                                                  \
    do {                                                                                    \
        bool _threw = false;                                                                \
        try {                                                                               \
            (void)(expr);                                                                   \
        } catch (...) {                                                                     \
            _threw = true;                                                                  \
        }                                                                                   \
        if (!_threw) ::testing::report(__FILE__, __LINE__, "CHECK_THROWS(" #expr ") did not throw"); \
    } while (0)
