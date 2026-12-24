PROJECT := TurboAPU.xcodeproj
SCHEME  := TurboAPU
DERIVED := build/DerivedData

.PHONY: gen-patches debug release test verify-kc verify-dyld audit firmware firmware-verify firmware-dry-run

gen-patches:
	python3 Tests/gen_patches.py

debug: gen-patches
	xcodebuild -project $(PROJECT) -scheme $(SCHEME) -configuration Debug -derivedDataPath $(DERIVED) CONFIGURATION_BUILD_DIR=$(CURDIR)/build/Debug build

release: gen-patches
	xcodebuild -project $(PROJECT) -scheme $(SCHEME) -configuration Release -derivedDataPath $(DERIVED) CONFIGURATION_BUILD_DIR=$(CURDIR)/build/Release build

test: gen-patches
	@mkdir -p build/Tests
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_hardware_profile.cpp TurboAPU/Core/HardwareProfile.cpp -o build/Tests/test_hardware_profile
	./build/Tests/test_hardware_profile
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_pattern_match.cpp -o build/Tests/test_pattern_match
	./build/Tests/test_pattern_match
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_vega_regs.cpp TurboAPU/Core/HardwareProfile.cpp TurboAPU/Backends/VegaGfx9/FirmwareStore.cpp -o build/Tests/test_vega_regs
	./build/Tests/test_vega_regs
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_backlight_vram.cpp TurboAPU/Core/HardwareProfile.cpp -o build/Tests/test_backlight_vram
	./build/Tests/test_backlight_vram
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_topology_vrr_dualgpu.cpp TurboAPU/Core/HardwareProfile.cpp -o build/Tests/test_topology_vrr_dualgpu
	./build/Tests/test_topology_vrr_dualgpu
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_subsystems.cpp TurboAPU/Core/HardwareProfile.cpp -o build/Tests/test_subsystems
	./build/Tests/test_subsystems
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_display_patches.cpp TurboAPU/Subsystems/UserSpace/DisplayPatches.cpp -o build/Tests/test_display_patches
	./build/Tests/test_display_patches
	clang++ -std=c++17 -Wall -Wextra -ITurboAPU Tests/test_memory_fallback.cpp -o build/Tests/test_memory_fallback
	./build/Tests/test_memory_fallback
	clang++ -std=c++17 -Wall -Wextra -Werror -ITurboAPU Tests/test_memory_policy.cpp -o build/Tests/test_memory_policy
	./build/Tests/test_memory_policy

verify-kc:
	python3 Tests/verify_kc_symbols.py

verify-dyld:
	python3 Tests/verify_dyld_signatures.py

audit:
	python3 Tests/gen_patches.py --check
	python3 Tests/audit_compliance.py

firmware:
	python3 TurboAPU/Firmware/fetch_firmware.py

firmware-verify:
	python3 TurboAPU/Firmware/fetch_firmware.py --verify-only

firmware-dry-run:
	python3 TurboAPU/Firmware/fetch_firmware.py --dry-run
