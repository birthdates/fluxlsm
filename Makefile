CXX      ?= clang++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -Iinclude
LDFLAGS  ?= -pthread

BUILD_DIR := build

CORE_SRCS := \
	src/crc32.cpp \
	src/hlc.cpp \
	src/wal.cpp \
	src/sstable.cpp \
	src/merkle.cpp \
	src/lsm_engine.cpp \
	src/cluster.cpp \
	src/config.cpp \
	src/script.cpp \
	src/tui.cpp

CORE_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(CORE_SRCS))

.PHONY: all demo test bench clean run

all: $(BUILD_DIR)/fluxlsm $(BUILD_DIR)/fluxlsm_tests $(BUILD_DIR)/fluxlsm_bench

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/main.o: src/main.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/fluxlsm: $(CORE_OBJS) $(BUILD_DIR)/main.o
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/fluxlsm_tests: $(CORE_OBJS) tests/test_main.cpp
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/fluxlsm_bench: $(CORE_OBJS) bench/bench_main.cpp
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

demo: $(BUILD_DIR)/fluxlsm
	./$(BUILD_DIR)/fluxlsm --demo

run: demo

test: $(BUILD_DIR)/fluxlsm_tests
	./$(BUILD_DIR)/fluxlsm_tests

bench: $(BUILD_DIR)/fluxlsm_bench
	./$(BUILD_DIR)/fluxlsm_bench

clean:
	rm -rf $(BUILD_DIR) data .fluxlsm
