# SPDX-FileCopyrightText: 2026 goonmux contributors
# SPDX-License-Identifier: AGPL-3.0-only

CXX ?= c++
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic
CPPFLAGS += -Isrc $(shell pkg-config --cflags simdjson)
LDLIBS += $(shell pkg-config --libs simdjson)
ifeq ($(shell uname -s),Linux)
LDLIBS += -lcrypto -lutil
endif

CORE = build/os.o build/workspace.o build/json.o build/tmux.o build/ssh.o
.PHONY: all test timed integration terminal-test clean
all: goonmux

goonmux: $(CORE) build/main.o
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/goonmux-tests: $(CORE) build/test.o
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/%.o: src/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

build/test.o: tests/test.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

build:
	mkdir -p $@

test timed integration: goonmux build/goonmux-tests
	./build/goonmux-tests $@

build/terminal-test: tests/terminal.cpp $(CORE)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $^ -o $@ $(LDLIBS)

terminal-test: goonmux build/terminal-test
	./build/terminal-test

clean:
	rm -f goonmux build/*.o build/*.d build/goonmux-tests build/terminal-test
	rm -f build/reboot-test build/goonmux-check build/goonmux-vm build/vm-kit
	rm -f build/rename-project build/rename-test

-include $(wildcard build/*.d)

ifeq ($(shell uname -s),Darwin)
include tests/macos/vm.mk
endif
