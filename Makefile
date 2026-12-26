# SPDX-License-Identifier: Apache-2.0
# Timbre. Run "make" for help.
PYTHON ?= python3
CORE = $(wildcard firmware/src/*.c)
CWARN = -std=c11 -Wall -Wextra -Werror

help:
	@echo 'make firmware   build the DAC firmware (needs the Andes toolchain)'
	@echo 'make release    build it and copy it to release/'
	@echo 'make web        rebuild the web pages in docs/ from web/ and release/'
	@echo 'make cli        build the macOS command line tool, then run ./timbre'
	@echo 'make check      run the tests'

firmware:
	$(MAKE) -C firmware
release: firmware
	mkdir -p release
	cp firmware/build/Timbre.bin release/
	cd release && shasum -a 256 Timbre.bin > Timbre.bin.sha256
web: | build
	$(PYTHON) web/build.py
cli: build/energy | build
	cc $(CWARN) -Wno-unused-parameter host/hid.c -framework IOKit -framework CoreFoundation -o build/timbre-hid
build:
	mkdir -p build
build/energy: host/energy_main.c host/no_device.c web/energy.c web/energy.h $(CORE) | build
	cc $(CWARN) -O2 -Ifirmware/include host/energy_main.c host/no_device.c web/energy.c $(CORE) -lm -o $@

# Tests need clang or gcc, node and Python with numpy and pytest. No DAC.
TESTS = loudness settings phone space measured stream runtime capture boot recovery
SANITIZE = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
build/test_%: tests/test_%.c host/no_device.c $(CORE) $(wildcard firmware/include/timbre/*.h firmware/src/*.h) | build
	cc -std=c11 -Wall -Wextra $(SANITIZE) -Ifirmware/include $< host/no_device.c $(CORE) -lm -o $@
check-%: build/test_%
	./$<
check: $(addprefix check-,$(TESTS)) build/energy build/test_space
	node tests/rom.js
	node tests/flash_page.js
	node tests/saved_settings.js
	node tests/standalone_eq.js
	node tests/standalone_match.js
	node tests/standalone_arrange.js
	node tests/read_link.js build/test_phone
	node tests/sound_page.js build/test_phone
	node tests/usb_page.js
	$(PYTHON) tests/check_audio_link.py
	$(PYTHON) tests/check_phone.py build/test_phone
	$(PYTHON) -m pytest -q tests
clean:
	rm -rf build
	$(MAKE) -C firmware clean
.PHONY: help firmware release web cli check clean
