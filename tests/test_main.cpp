#include <cstdio>
#include <cstring>
#include <exception>

#include "test_framework.hpp"

// Usage: unit_tests [substring-filter]
int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    int failed = 0;
    for (const tf::Case& c : tf::registry()) {
        if (filter != nullptr && std::strstr(c.name, filter) == nullptr) continue;
        ++run;
        const int before = tf::failure_count();
        try {
            c.fn();
        } catch (const tf::AbortTest&) {
            // already reported
        } catch (const std::exception& e) {
            tf::fail(__FILE__, __LINE__, std::string("uncaught exception: ") + e.what());
        }
        const bool ok = tf::failure_count() == before;
        if (!ok) ++failed;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
        std::fflush(stdout);
    }
    std::printf("\n%d/%d tests passed\n", run - failed, run);
    return failed == 0 ? 0 : 1;
}
