# SPDX-FileCopyrightText: 2026 goonmux contributors
# SPDX-License-Identifier: AGPL-3.0-only

.PHONY: vm vm-check vm-kit vm-test
build/goonmux-vm: tests/macos/vm.mm tests/macos/vm.entitlements | build
	$(CXX) $(CXXFLAGS) -fobjc-arc -fblocks -mmacosx-version-min=13.0 $< -o $@ -framework AppKit -framework Virtualization
	codesign --force --sign - --entitlements tests/macos/vm.entitlements $@

build/reboot-test: tests/macos/boot_test.cpp tests/macos/boot.cpp tests/macos/boot.hpp build/os.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) tests/macos/boot_test.cpp tests/macos/boot.cpp build/os.o -o $@

build/goonmux-check: tests/macos/guest.cpp tests/macos/boot.cpp tests/macos/boot.hpp $(CORE)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) tests/macos/guest.cpp tests/macos/boot.cpp $(CORE) -o $@ $(LDLIBS)

vm-check: build/goonmux-vm
	codesign --verify --strict $<
	./build/goonmux-vm check

vm-kit: build/vm-kit

build/vm-kit: goonmux build/goonmux-check build/goonmux-tests tests/macos/vm.mk LICENSE $(shell command -v tmux)
	@set -eu; kit=$$(mktemp -d build/guest.XXXXXXXX); mkdir "$$kit/build"; \
	cp goonmux build/goonmux-check "$$kit"; cp build/goonmux-tests "$$kit/build"; \
	cp LICENSE "$$kit/LICENSE.goonmux"; \
	cp "$$(command -v tmux)" "$$kit/tmux"; \
	for exe in goonmux goonmux-check tmux build/goonmux-tests; do \
		chmod u+w "$$kit/$$exe"; location=@loader_path; if test "$$exe" = build/goonmux-tests; then location=@loader_path/..; fi; \
		for lib in $$(otool -L "$$kit/$$exe" | awk '/^[[:space:]]+\/(opt\/homebrew|usr\/local)\// {print $$1}'); do \
			file=$$(basename "$$lib"); test -f "$$kit/$$file" || cp -L "$$lib" "$$kit/$$file"; \
			install_name_tool -change "$$lib" "$$location/$$file" "$$kit/$$exe"; \
		done; \
		codesign --force --sign - "$$kit/$$exe"; \
		codesign --verify --strict "$$kit/$$exe"; \
	done; \
	"$$kit/tmux" -V; "$$kit/goonmux" --help >/dev/null; "$$kit/goonmux-check" --help; \
	ln -sfn "$$(basename "$$kit")" build/vm-kit

vm-test: build/reboot-test vm-kit build/goonmux-vm
	./build/reboot-test
	./build/vm-kit/build/goonmux-tests test
	codesign --verify --strict build/goonmux-vm

vm: vm-check vm-kit
	./build/goonmux-vm start "$(IPSW)"

.PHONY: rename-project rename-check rename-test
build/rename-project: tools/rename_project.cpp | build
	$(CXX) $(CXXFLAGS) $< -o $@

rename-project: build/rename-project
	./build/rename-project --wait

rename-check: build/rename-project
	./build/rename-project --check || test "$$?" = 2

build/rename-test: tests/macos/rename_test.cpp build/os.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $^ -o $@

rename-test: build/rename-project build/rename-test
	./build/rename-test
