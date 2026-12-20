# SPDX-License-Identifier: GPL-3.0-or-later
# Resident tile filter payload (spec #195, issue #203).
# Built with the pinned PS5 Payload SDK v0.42 (tools/deps.json) and the pinned SQLite 3.55.0
# amalgamation. The compiler options below are pinned build options.
ifdef PS5_PAYLOAD_SDK
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
include /opt/ps5-payload-sdk/toolchain/prospero.mk
endif

ROOT := ../..
SQLITE_DIR ?= $(ROOT)/.deps/sqlite-amalgamation-3550000
OUTPUT ?= $(ROOT)/build/tile-filter/tile-filter.elf
WORK := $(dir $(OUTPUT))

ifeq ($(wildcard $(SQLITE_DIR)/sqlite3.c),)
$(error Missing pinned SQLite 3.55.0 amalgamation at $(SQLITE_DIR); run make deps)
endif

CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -I$(SQLITE_DIR)
SQLITE_CFLAGS := -std=c11 -O2 -w \
	-DSQLITE_THREADSAFE=0 \
	-DSQLITE_OMIT_LOAD_EXTENSION=1 \
	-DSQLITE_OMIT_SHARED_CACHE=1 \
	-DSQLITE_OMIT_DEPRECATED=1 \
	-DSQLITE_OMIT_TRACE=1 \
	-DSQLITE_DQS=0 \
	-DSQLITE_DEFAULT_MEMSTATUS=0 \
	-DSQLITE_TEMP_STORE=3 \
	-DSQLITE_USE_URI=1
LDFLAGS := -Wl,--build-id=none
OBJECTS := $(WORK)main.o $(WORK)inspect.o $(WORK)sqlite3.o

.PHONY: all clean

all: $(OUTPUT)

$(WORK)main.o: main.cpp inspect.h switch.h ../env_file.h ../visibility_scan.h ../visibility_plan.h ../visibility_matrix.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)inspect.o: inspect.cpp inspect.h switch.h ../visibility_scan.h ../visibility_plan.h ../visibility_matrix.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)sqlite3.o: $(SQLITE_DIR)/sqlite3.c $(SQLITE_DIR)/sqlite3.h
	@mkdir -p -- $(@D)
	$(CC) $(SQLITE_CFLAGS) -c -o $@ $<

$(OUTPUT): $(OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $^

clean:
	rm -rf -- $(WORK)
