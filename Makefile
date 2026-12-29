# Kaizen camera code. The host and ARM checks compile the same sources.
.DEFAULT_GOAL := check
.DELETE_ON_ERROR:
PYTHON ?= python3
CLANG ?= clang
OUT := build/kaizen
SOURCES := camera/xe2/input.c camera/menu.c camera/strip.c camera/views.c
TESTS := camera/tests/main.c camera/tests/sd_bus.c camera/tests/input.c camera/tests/menu.c camera/tests/strip.c camera/tests/views.c camera/tests/media.c camera/tests/dng.c camera/tests/photo.c camera/tests/meter.c camera/tests/balance.c camera/tests/write.c camera/tests/repair.c camera/tests/shutter.c camera/tests/lens.c
HEADER := $(OUT)/xe2_keys.generated.h
COMMON := -std=c11 -Wall -Wextra -Werror -pedantic -Icamera -I$(OUT)
HOST_OBJECTS := $(patsubst camera/%.c,$(OUT)/host/%.o,$(SOURCES) $(TESTS) $(patsubst %,camera/media/%.c,card write settings dng baseline jpeg encode photo))
ARM_OBJECTS := $(patsubst camera/%.c,$(OUT)/arm/%.o,$(SOURCES))

.PHONY: check test arm arm-run demo verify-firmware clean help
check: test
	@$(PYTHON) -m unittest discover -s camera/tests -p 'test_*.py'

test: $(OUT)/host/tests-runner
	@$<

$(OUT)/host/tests-runner: $(HOST_OBJECTS)
	$(CC) $(LDFLAGS) $^ -o $@

$(OUT)/host/%.o: camera/%.c Makefile $(HEADER)
	@mkdir -p $(@D)
	$(CC) $(COMMON) $(CFLAGS) -MMD -MP -c $< -o $@

arm: $(ARM_OBJECTS)
	@echo "ARMv7-R objects ready in $(OUT)/arm (no firmware linked)"

ARM_FLAGS := --target=armv7r-none-eabi -marm -mfloat-abi=soft
$(OUT)/arm/%.o: camera/%.c Makefile $(HEADER)
	@mkdir -p $(@D)
	$(CLANG) $(COMMON) $(ARM_FLAGS) \
		-ffreestanding -Os -MMD -MP -c $< -o $@

# Optional single-file preview. Keep Node and the WebAssembly tools off the
# default path. Prefer PATH, then the optional mise tools profile's linker.
NODE ?= node
MISE_DATA_DIR ?= $(HOME)/.local/share/mise
LLD_BIN := $(MISE_DATA_DIR)/installs/conda-lld/latest/bin
WASM_LD ?= $(or $(shell command -v wasm-ld),$(wildcard $(LLD_BIN)/wasm-ld),wasm-ld)
WASM_OBJECTS := $(patsubst camera/%.c,$(OUT)/wasm/%.o,$(SOURCES) camera/host/bridge.c)
PHOTO := apps/web/public/features/playback/img/85.webp

ALBUM := $(wildcard apps/web/public/features/playback/img/*.webp)

demo: $(OUT)/q-menu.html
	@echo "Open $< in your browser"

$(OUT)/q-menu.html: $(OUT)/menu.wasm $(ALBUM) camera/host/build.ts camera/host/demo.ts camera/host/demo.html camera/host/demo.css
	@$(NODE) camera/host/build.ts $@ $< $(PHOTO) $(ALBUM)

$(OUT)/menu.wasm: $(WASM_OBJECTS)
	$(WASM_LD) --no-entry --strip-all $^ -o $@

$(OUT)/wasm/%.o: camera/%.c Makefile $(HEADER)
	@mkdir -p $(@D)
	$(CLANG) $(COMMON) --target=wasm32 -ffreestanding -Oz -MMD -MP -c $< -o $@

# CPU-only experiment. Firmware, submodules and the full emulator are optional.
ARM_LD ?= $(or $(shell command -v ld.lld),$(wildcard $(LLD_BIN)/ld.lld),ld.lld)
UV ?= uv
GUEST := $(OUT)/arm/experiment/guest.o
REFERENCE := $(OUT)/host/experiment/reference.o

arm-run: $(OUT)/arm/kaizen.elf $(OUT)/host/reference
	$(UV) run --no-project camera/experiment/run.py $^

$(OUT)/arm/experiment/start.o: camera/experiment/start.S Makefile
	@mkdir -p $(@D)
	$(CLANG) $(ARM_FLAGS) -c $< -o $@

$(OUT)/arm/kaizen.elf: $(OUT)/arm/experiment/start.o $(GUEST) $(ARM_OBJECTS) camera/experiment/image.ld
	$(ARM_LD) --nmagic -T camera/experiment/image.ld $(filter %.o,$^) -o $@

$(OUT)/host/reference: $(REFERENCE) $(OUT)/host/strip.o $(OUT)/host/menu.o
	$(CC) $(LDFLAGS) $^ -o $@

$(HEADER): camera/xe2/target.py catalog/bodies/xe2/body.json \
		catalog/firmware/xe2/4.11/firmware.json \
		catalog/firmware/xe2/4.11/control-ids.generated.json \
		configurations/emulator/xe2-411/run.json
	@mkdir -p $(@D)
	@$(PYTHON) $< --header $@

FIRMWARE ?= .local/FWUP0004.DAT
export FIRMWARE
verify-firmware:
	@$(PYTHON) camera/xe2/target.py --firmware "$$FIRMWARE"

clean:
	rm -rf build/kaizen

help:
	@echo "make prism-run        Test the manual-focus microprism on the emulated X-E2"
	@echo "make session-run      X-E2 capture and Review with local 4.11 reference inputs"
	@echo "make check            Host tests and target checks (default, offline)"
	@echo "make test             Compile and run only the camera tests"
	@echo "make demo             Build the standalone camera demo"
	@echo "make arm              Cross-compile objects with Clang"
	@echo "make arm-run          Link and verify the independent ARM experiment"
	@echo "make capture-run      Develop seven TIFFs on ARM without Fuji firmware"
	@echo "make review-run       Verify Review and Setup on the emulated ARM CPU"
	@echo "make card-run         ARM FAT32, JPEG and preference checks with mtools"
	@echo "make first-start      Build the careful versions for the first starts on a camera"
	@echo "make verify-firmware  Check FIRMWARE=path against the catalog, read only"
	@echo "make clean            Remove only build/kaizen"

-include $(HOST_OBJECTS:.o=.d) $(ARM_OBJECTS:.o=.d) $(WASM_OBJECTS:.o=.d) $(GUEST:.o=.d) $(REFERENCE:.o=.d)

.PHONY: review-run
review-run: $(OUT)/arm/kaizen.elf
	$(UV) run --no-project camera/experiment/review.py $<

MEDIA := media/card media/dng media/jpeg media/baseline
MEDIA_OBJECTS := $(addprefix $(OUT)/arm/,$(addsuffix .o,$(MEDIA))) $(OUT)/arm/experiment/card_guest.o
$(OUT)/arm/experiment/card_guest.o: camera/experiment/guest.c Makefile $(HEADER)
	@mkdir -p $(@D)
	$(CLANG) $(COMMON) $(ARM_FLAGS) -DKZ_CARD_BOARD -ffreestanding -Os -MMD -MP -c $< -o $@

$(OUT)/arm/card.elf: $(OUT)/arm/experiment/start.o $(MEDIA_OBJECTS) $(ARM_OBJECTS) camera/experiment/image.ld
	$(ARM_LD) --nmagic -T camera/experiment/image.ld $(filter %.o,$^) -o $@

.PHONY: card-run
card-run: $(OUT)/arm/card.elf
	$(UV) run --no-project camera/experiment/card.py $<

-include $(MEDIA_OBJECTS:.o=.d)

# Full 4.11 rehearsal requires the separate local reference checkout and its inputs.
REFERENCE_ROOT ?= ../mod-source
SESSION := $(OUT)/session
SESSION_MODES ?= jpeg raw both sequence review review-shapes review-others brightness settings restart long preview auto-iso metering metering-scenes light-changes look-range handoff timers electronic burst-low burst-high \
	still still-shutter still-shutter-slow still-endless still-review still-jpeg still-hardware-low still-hardware-high still-repair still-burst still-long still-press still-leave still-off off still-card still-failure still-locked cold cold-card cold-long cold-burst cold-halation cold-roundtrip cold-fast cold-crash cold-flash cold-balance cold-power cold-exfat cold-erase cold-prepare cold-finder cold-frames cold-lens cold-focus cold-focus-zoom cold-focus-steps \
	cold-first cold-ram cold-broken cold-retry cold-swap cold-contacts cold-safety cold-faults
.PHONY: prism-run prism-build
prism-build:
	@mkdir -p $(SESSION)
	$(PYTHON) camera/usb-dev/build.py --linked=0x398000 -DKZ_PRISM=1 camera/experiment/cold.c $(SESSION)/prism.bin

prism-run: prism-build
	cd "$(REFERENCE_ROOT)" && .venv/bin/python -B "$(CURDIR)/camera/experiment/session.py" cold-prism

.PHONY: session-run session-build
session-build:
	@mkdir -p $(SESSION)
	$(PYTHON) camera/usb-dev/build.py --linked=0x391000 camera/experiment/launch.c $(SESSION)/launch.bin
	$(PYTHON) camera/usb-dev/build.py --linked=0x398000 camera/experiment/resident.c $(SESSION)/resident.bin
	$(PYTHON) camera/usb-dev/build.py --linked=0x398000 camera/experiment/cold.c $(SESSION)/FM_EXR2.BIN

# For the first starts on a camera, one step after the other: docs/first-start.md. Only builds.
FIRST = $(OUT)/first-start
.PHONY: first-start
first-start:
	@mkdir -p $(FIRST)/1-look $(FIRST)/2-photos $(FIRST)/3-shutter
	$(PYTHON) camera/usb-dev/build.py --linked=0x398000 -DKZ_MAY=1 camera/experiment/cold.c $(FIRST)/1-look/FM_EXR2.BIN
	$(PYTHON) camera/usb-dev/build.py --linked=0x398000 -DKZ_MAY=2 camera/experiment/cold.c $(FIRST)/2-photos/FM_EXR2.BIN
	$(PYTHON) camera/usb-dev/build.py --linked=0x398000 -DKZ_MAY=3 camera/experiment/cold.c $(FIRST)/3-shutter/FM_EXR2.BIN

session-run: session-build first-start
	cd "$(REFERENCE_ROOT)" && .venv/bin/python -B "$(CURDIR)/camera/experiment/session.py" $(SESSION_MODES)

.PHONY: capture-run
capture-run: $(OUT)/arm/capture.elf
	$(UV) run --no-project camera/experiment/capture.py $<

$(OUT)/arm/capture.elf: $(OUT)/arm/experiment/start.o $(OUT)/arm/experiment/capture.o $(OUT)/arm/xe2/input.o $(OUT)/arm/menu.o camera/experiment/image.ld
	$(ARM_LD) --nmagic -T camera/experiment/image.ld $(filter %.o,$^) -o $@

-include $(OUT)/arm/experiment/capture.d
