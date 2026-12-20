# SPDX-License-Identifier: GPL-3.0-or-later
# Resident primary-user probe payload (spec #195, issue #228). Built with the pinned PS5 Payload
# SDK v0.42 (tools/deps.json), like the tile filter payload. The compiler options are pinned.
ifdef PS5_PAYLOAD_SDK
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
include /opt/ps5-payload-sdk/toolchain/prospero.mk
endif

ROOT := ../..
OUTPUT ?= $(ROOT)/build/primary-user-probe/primary-user-probe.elf
WORK := $(dir $(OUTPUT))

CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti
LDFLAGS := -Wl,--build-id=none
LDLIBS := -lSceUserService -lScePad
OBJECTS := $(WORK)main.o

.PHONY: all clean

all: $(OUTPUT)

$(WORK)main.o: main.cpp ../primary_user_probe.h ../primary_user_probe_payload.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(OUTPUT): $(OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

clean:
	rm -rf -- $(WORK)
