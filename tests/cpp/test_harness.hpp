#pragma once

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace aidu::test {

struct TestCase {
    std::string name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}

struct Registrar {
    Registrar(std::string name, void (*fn)()) {
        registry().push_back({std::move(name), fn});
    }
};

#define AIDU_TEST(name)                                                       \
    static void test_##name();                                                \
    static ::aidu::test::Registrar reg_##name(#name, &test_##name);           \
    static void test_##name()

#define AIDU_ASSERT(cond)                                                     \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::ostringstream _oss;                                          \
            _oss << __FILE__ << ":" << __LINE__ << " assertion failed: " << #cond; \
            throw std::runtime_error(_oss.str());                             \
        }                                                                     \
    } while (0)

} // namespace aidu::test
