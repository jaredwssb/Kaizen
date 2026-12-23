# Kaizen camera code. The host and ARM checks compile the same sources.
.DEFAULT_GOAL := check
.DELETE_ON_ERROR:
PYTHON ?= python3
CLANG ?= clang
OUT := build/kaizen
SOURCES := camera/xe2/input.c
TESTS := camera/tests/input.c
HEADER := $(OUT)/xe2_keys.generated.h
COMMON := -std=c11 -Wall -Wextra -Werror -pedantic -Icamera -I$(OUT)
HOST_OBJECTS := $(patsubst camera/%.c,$(OUT)/host/%.o,$(SOURCES) $(TESTS))
ARM_OBJECTS := $(patsubst camera/%.c,$(OUT)/arm/%.o,$(SOURCES))

.PHONY: check test arm verify-firmware clean help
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

$(OUT)/arm/%.o: camera/%.c Makefile $(HEADER)
	@mkdir -p $(@D)
	$(CLANG) $(COMMON) --target=armv7r-none-eabi -marm -mfloat-abi=soft \
		-ffreestanding -Oz -MMD -MP -c $< -o $@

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
	@echo "make check            Host tests and target checks (default, offline)"
	@echo "make test             Compile and run only the camera tests"
	@echo "make arm              Cross-compile objects with Clang"
	@echo "make verify-firmware  Check FIRMWARE=path against the catalog, read only"
	@echo "make clean            Remove only build/kaizen"

-include $(HOST_OBJECTS:.o=.d) $(ARM_OBJECTS:.o=.d)
