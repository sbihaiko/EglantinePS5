# SPDX-License-Identifier: GPL-3.0-or-later
# Resident tile filter payload (spec #195, issues #203 and #229).
# Built with the pinned PS5 Payload SDK v0.42 (tools/deps.json), the pinned SQLite 3.55.0
# amalgamation and the pinned PacBrew v0.40.2 libcurl, OpenSSL, zlib, zstd and libpsl. The
# compiler options below are pinned build options.
ifdef PS5_PAYLOAD_SDK
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
include /opt/ps5-payload-sdk/toolchain/prospero.mk
endif

ROOT := ../..
SQLITE_DIR ?= $(ROOT)/.deps/sqlite-amalgamation-3550000
PACBREW_DIR ?= $(ROOT)/.deps/pacbrew-0.40.2/opt/ps5-payload-sdk/target/user/homebrew
OUTPUT ?= $(ROOT)/build/tile-filter/tile-filter.elf
RESTORE_OUTPUT ?= $(ROOT)/build/tile-filter/tile-filter-restore.elf
WORK := $(dir $(OUTPUT))
LLD ?= ld.lld-18
OBJCOPY ?= llvm-objcopy-18

ifeq ($(wildcard $(SQLITE_DIR)/sqlite3.c),)
$(error Missing pinned SQLite 3.55.0 amalgamation at $(SQLITE_DIR); run make deps)
endif
ifeq ($(wildcard $(PACBREW_DIR)/lib/libcurl.a),)
$(error Missing pinned PacBrew libcurl at $(PACBREW_DIR); run make deps)
endif
ifeq ($(wildcard $(PACBREW_DIR)/lib/libpsl.a),)
$(error Missing pinned PacBrew libpsl at $(PACBREW_DIR); run make deps)
endif

CURL_LIB := $(PACBREW_DIR)/lib/libcurl.a
PSL_LIB := $(PACBREW_DIR)/lib/libpsl.a

CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -I$(SQLITE_DIR) \
	-isystem $(PACBREW_DIR)/include
CURL_CFLAGS := -std=c11 -O2 -w -DCURL_STATICLIB=1 -isystem $(PACBREW_DIR)/include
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
LDLIBS := $(PACBREW_DIR)/lib/libssl.a $(PACBREW_DIR)/lib/libcrypto.a \
	$(PACBREW_DIR)/lib/libzstd.a $(PACBREW_DIR)/lib/libz.a

# The libc names console_curl.c stands in for. Each gets a console_curl_ name in the fetch
# object, so the SDK's own definitions (dladdr, for one) do not clash. fcntl goes through the
# wrapper for that object only; the inspect path keeps libc's fcntl. ZSTD_trace_* keep their
# names, so the zstd archive resolves them to console_curl.c.
CONSOLE_CURL_OWN := getaddrinfo freeaddrinfo gai_strerror gethostbyname getnameinfo fnmatch \
	getpwuid_r _setjmp _longjmp openlog closelog dladdr if_nametoindex pipe2 recvmmsg sendmmsg \
	popen pclose isatty mkstemp gmtime_r
CONSOLE_CURL_RENAMES := --redefine-sym fcntl=__wrap_fcntl --redefine-sym __real_fcntl=fcntl \
	$(foreach name,$(CONSOLE_CURL_OWN),--redefine-sym $(name)=console_curl_$(name))

OBJECTS := $(WORK)main.o $(WORK)inspect.o $(WORK)sqlite3.o $(WORK)sheet_ps5.o \
	$(WORK)curl_console.o $(WORK)self_update_sha256.o $(WORK)single_write.o $(WORK)apply_once.o \
	$(WORK)sync_once.o $(WORK)watch_loop.o
RESTORE_OBJECTS := $(WORK)restore_main.o $(WORK)single_write.o $(WORK)sqlite3.o

.PHONY: all clean

all: $(OUTPUT) $(RESTORE_OUTPUT)

$(WORK)main.o: main.cpp autoload.h ../visibility_autoload.h inspect.h sheet_elf.h sheet_ps5.h single_write.h switch.h apply_once.h sync_once.h watch_loop.h sheet_fetch.h plan_inputs.h tile_files.h ../env_file.h ../visibility_scan.h ../visibility_plan.h ../visibility_matrix.h ../visibility_write.h ../visibility_measure.h ../visibility_poll.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)single_write.o: single_write.cpp single_write.h switch.h tile_files.h ../visibility_write.h ../visibility_measure.h ../visibility_plan.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)apply_once.o: apply_once.cpp apply_once.h plan_inputs.h tile_files.h switch.h ../visibility_apply.h ../visibility_matrix.h ../visibility_plan.h ../visibility_write.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)sync_once.o: sync_once.cpp sync_once.h apply_once.h sheet_fetch.h sheet_log.h sheet_policy.h tile_files.h switch.h ../visibility_matrix.h ../visibility_plan.h ../visibility_poll.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)watch_loop.o: watch_loop.cpp watch_loop.h sync_once.h apply_once.h sheet_fetch.h sheet_log.h sheet_policy.h tile_files.h switch.h ../visibility_apply.h ../visibility_matrix.h ../visibility_plan.h ../visibility_poll.h ../visibility_reconcile.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)restore_main.o: restore_main.cpp single_write.h switch.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)inspect.o: inspect.cpp inspect.h switch.h plan_inputs.h tile_files.h ../visibility_scan.h ../visibility_plan.h ../visibility_matrix.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)sheet_ps5.o: sheet_ps5.cpp sheet_ps5.h sheet_fetch.h ../visibility_matrix.h ../visibility_poll.h sheet_log.h sheet_policy.h ../update_check/console_curl.h
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)console_curl.o: ../update_check/console_curl.c ../update_check/console_curl.h
	@mkdir -p -- $(@D)
	$(CC) $(CURL_CFLAGS) -c -o $@ $<

$(WORK)curl_console.o: $(WORK)console_curl.o $(CURL_LIB) $(PSL_LIB)
	$(LLD) -r -o $(WORK)curl_console.raw.o $(WORK)console_curl.o $(CURL_LIB) $(PSL_LIB)
	$(OBJCOPY) $(CONSOLE_CURL_RENAMES) $(WORK)curl_console.raw.o $@

$(WORK)self_update_sha256.o: ../update_check/self_update_sha256.c ../update_check/self_update_sha256.h
	@mkdir -p -- $(@D)
	$(CC) $(CURL_CFLAGS) -c -o $@ $<

$(WORK)sqlite3.o: $(SQLITE_DIR)/sqlite3.c $(SQLITE_DIR)/sqlite3.h
	@mkdir -p -- $(@D)
	$(CC) $(SQLITE_CFLAGS) -c -o $@ $<

$(OUTPUT): $(OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(RESTORE_OUTPUT): $(RESTORE_OBJECTS)
	$(CXX) $(LDFLAGS) -o $@ $^

clean:
	rm -rf -- $(WORK)
