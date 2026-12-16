# Plain Makefile so the project builds with only a C++20 compiler.
# (CMakeLists.txt provides the same targets for CMake users / IDEs / CI.)
#
#   make            build everything
#   make test       unit tests (sanitizers, see SAN below)
#   make stress     randomized differential + invariant stress test (sanitizers)
#   make bench      latency benchmark: optimized build vs std-container baseline
#   make demo       run the replay tool on examples/demo.txt

CXX      ?= c++
BUILD    := build
WARN     := -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast
BASE     := -std=c++20 $(WARN) -Iinclude
RELEASE  := $(BASE) -O3 -DNDEBUG
# AddressSanitizer hangs at startup with Apple clang 17 on macOS 26, so macOS
# defaults to UBSan only; Linux (and CI) run ASan + UBSan. Override with SAN=...
ifeq ($(shell uname -s),Darwin)
SAN      ?= undefined
else
SAN      ?= address,undefined
endif
SANITIZE := $(BASE) -O1 -g -fno-omit-frame-pointer -fsanitize=$(SAN) -fno-sanitize-recover=all

LIB_SRCS   := src/pool.cpp src/order_book.cpp src/matching_engine.cpp src/format.cpp
HEADERS    := $(wildcard include/ob/*.hpp)
TEST_SRCS  := tests/test_main.cpp tests/test_pool.cpp tests/test_id_map.cpp \
              tests/test_matching.cpp tests/test_balances.cpp
TEST_HDRS  := $(wildcard tests/*.hpp)
BENCH_SRCS := bench/bench.cpp

.PHONY: all test stress stress-release bench demo clean

all: $(BUILD)/unit_tests $(BUILD)/stress_test $(BUILD)/stress_test_release \
     $(BUILD)/bench $(BUILD)/bench_baseline $(BUILD)/replay

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/unit_tests: $(LIB_SRCS) $(TEST_SRCS) $(HEADERS) $(TEST_HDRS) | $(BUILD)
	$(CXX) $(SANITIZE) -Itests $(LIB_SRCS) $(TEST_SRCS) -o $@

$(BUILD)/stress_test: $(LIB_SRCS) tests/stress_test.cpp $(HEADERS) $(TEST_HDRS) | $(BUILD)
	$(CXX) $(SANITIZE) -Itests $(LIB_SRCS) tests/stress_test.cpp -o $@

$(BUILD)/stress_test_release: $(LIB_SRCS) tests/stress_test.cpp $(HEADERS) $(TEST_HDRS) | $(BUILD)
	$(CXX) $(RELEASE) -Itests $(LIB_SRCS) tests/stress_test.cpp -o $@

$(BUILD)/bench: $(LIB_SRCS) $(BENCH_SRCS) $(HEADERS) | $(BUILD)
	$(CXX) $(RELEASE) $(LIB_SRCS) $(BENCH_SRCS) -o $@

$(BUILD)/bench_baseline: $(LIB_SRCS) $(BENCH_SRCS) $(HEADERS) | $(BUILD)
	$(CXX) $(RELEASE) -DOB_BASELINE $(LIB_SRCS) $(BENCH_SRCS) -o $@

$(BUILD)/replay: $(LIB_SRCS) tools/replay.cpp $(HEADERS) | $(BUILD)
	$(CXX) $(RELEASE) $(LIB_SRCS) tools/replay.cpp -o $@

test: $(BUILD)/unit_tests
	./$(BUILD)/unit_tests

stress: $(BUILD)/stress_test
	./$(BUILD)/stress_test

stress-release: $(BUILD)/stress_test_release
	./$(BUILD)/stress_test_release --diff-ops 2000000 --big-ops 5000000

bench: $(BUILD)/bench $(BUILD)/bench_baseline
	@echo "=== optimized (pools + flat hash map) ==="
	./$(BUILD)/bench
	@echo
	@echo "=== baseline (std::allocator + new/delete + std::unordered_map) ==="
	./$(BUILD)/bench_baseline

demo: $(BUILD)/replay
	./$(BUILD)/replay examples/demo.txt

clean:
	rm -rf $(BUILD)
