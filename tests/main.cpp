#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

#include "test.h"

int main(int argc, char** argv) {
    std::string onlySuite, onlyTest;
    bool list = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--list")) list = true;
        else if (!std::strcmp(argv[i], "--suite") && i + 1 < argc) onlySuite = argv[++i];
        else if (!std::strcmp(argv[i], "--test") && i + 1 < argc) onlyTest = argv[++i];
        else {
            std::fprintf(stderr, "usage: %s [--list] [--suite NAME] [--test SUITE.NAME]\n", argv[0]);
            return 2;
        }
    }
    int run = 0, failed = 0;
    for (const auto& c : testing::registry()) {
        std::string full = c.suite + "." + c.name;
        if (list) {
            std::printf("%s\n", full.c_str());
            continue;
        }
        if (!onlySuite.empty() && c.suite != onlySuite) continue;
        if (!onlyTest.empty() && full != onlyTest) continue;
        ++run;
        int before = testing::failures();
        try {
            c.fn();
        } catch (const testing::RequireFailed&) {
        } catch (const std::exception& e) {
            testing::report(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
        } catch (...) {
            testing::report(__FILE__, __LINE__, "unexpected non-standard exception");
        }
        bool ok = testing::failures() == before;
        if (!ok) ++failed;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", full.c_str());
    }
    if (list) return 0;
    if (run == 0) {
        std::fprintf(stderr, "no tests matched\n");
        return 1;
    }
    std::printf("%d test(s), %d failed\n", run, failed);
    return failed ? 1 : 0;
}
