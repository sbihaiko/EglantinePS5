#!/usr/bin/env python3
"""Check the tile filter HTTPS CSV fetch policy, parser, logging and polling (#204).

Compiles and runs the host C++ test for headless/tile_filter/sheet_*.h, then pins the
PS5 libcurl adapter, the switch, the docs and the CI hook. The client never disables
TLS verification, and nothing in the new code writes live visibility data.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def find_compiler(names: tuple[str, ...]) -> str:
    env = os.environ.get("CXX")
    if env and shutil.which(env):
        return env
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    raise SystemExit("no C/C++ compiler found")


REQUIRED = [
    "headless/visibility_matrix.h",
    "headless/tile_filter/sheet_policy.h",
    "headless/tile_filter/sheet_log.h",
    "headless/tile_filter/sheet_fetch.h",
    "headless/tile_filter/sheet_elf.h",
    "headless/tile_filter/sheet_ps5.h",
    "headless/tile_filter/sheet_ps5.cpp",
]

missing = [rel for rel in REQUIRED if not (ROOT / rel).is_file()]
if missing:
    for rel in missing:
        print(f"RED: missing required file {rel}")
    sys.exit(1)

TEST = r"""
#include "tile_filter/sheet_policy.h"
#include "visibility_matrix.h"
#include "tile_filter/sheet_log.h"
#include "tile_filter/sheet_fetch.h"
#include "tile_filter/sheet_elf.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace Eden::TileFilter;
namespace VisibilityMatrix = Eden::VisibilityMatrix;

#define CHECK(cond)                                                                                 \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            std::exit(1);                                                                           \
        }                                                                                           \
    } while (0)

namespace {

const char* kValidCsv =
    "\xEF\xBB\xBFschema_version,revision,game_key,system_or_core,\"Alice, A | alice\",Bob | bob\r\n"
    "1,1,zelda,switch,1,0\r\n"
    "1,1,mario,snes,0,1";

const char* kValidCsv2 =
    "schema_version,revision,game_key,system_or_core,Alice | alice,Bob | bob\r\n"
    "1,1,zelda,switch,0,1";

const std::string kHead =
    "schema_version,revision,game_key,system_or_core,user:alice,user:bob\r\n";

const char* kOwnerCsv =
    "schema_version,revision,game_key,system_or_core,Alice | alice,Bob | bob\r\n"
    "1,1,mario,snes,0,1\r\n"
    "1,1,zelda,switch,1,0";

VisibilityMatrix::Matrix ExpectedMatrix() {
    VisibilityMatrix::Matrix m;
    m.revision = 1;
    m.users = {{"alice", "Alice, A"}, {"bob", "Bob"}};
    m.games = {{"mario", "snes", {0, 1}}, {"zelda", "switch", {1, 0}}};
    return m;
}

struct Fixture {
    SheetConfig config;
    Runtime runtime;
    std::vector<std::string> logs;
    std::vector<TransportRequest> requests;
    std::deque<TransportResponse> replies;
    std::int64_t now_unix = kMinValidClockUnix + 1000000;
    std::int64_t monotonic = 1000;
    CaState ca{true, true};
    int active = 0;
    int max_active = 0;
    std::function<void()> on_request;

    Fixture() {
        config.fetch_enabled = true;
        config.export_url = BuildExportUrl("1AbCdEfGhIjKlMnOpQrStUvWxYz0123456789_-", "0");
        config.elf_sha256 =
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        config.ca_source = "/system/common/cert/CA_LIST.cer";
        runtime.transport = [this](const TransportRequest& req) {
            requests.push_back(req);
            ++active;
            if (active > max_active) {
                max_active = active;
            }
            if (on_request) {
                on_request();
            }
            TransportResponse r;
            if (!replies.empty()) {
                r = replies.front();
                replies.pop_front();
            } else {
                r.code = TransportCode::Other;
                r.detail = "no_reply";
            }
            --active;
            return r;
        };
        runtime.ca_probe = [this]() { return ca; };
        runtime.now_unix = [this]() { return now_unix; };
        runtime.monotonic_ms = [this]() { return monotonic; };
        runtime.log = [this](const std::string& line) { logs.push_back(line); };
    }

    TransportResponse ValidReply(const std::string& csv = kValidCsv) const {
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 200;
        r.body = csv;
        return r;
    }
};

FetchOutcome RunOnce(Fixture& f) {
    SheetClient client(f.config, f.runtime);
    return client.Fetch();
}

void CheckLogShape(const std::string& line, const std::string& elf, const std::string& ca) {
    CHECK(line.rfind("TILE_FILTER_FETCH ", 0) == 0);
    CHECK(line.find('\n') == std::string::npos);
    CHECK(line.find('\r') == std::string::npos);
    const char* fields[] = {" ts=",     " elf_sha256=", " ca_source=", " event=",
                            " error=",  " status=",     " attempt=",   " retry_after_ms=",
                            " detail=", " bytes=",      " validation="};
    std::size_t pos = 0;
    for (const char* field : fields) {
        const std::size_t at = line.find(field, pos);
        CHECK(at != std::string::npos);
        pos = at + std::strlen(field);
    }
    CHECK(line.find(" elf_sha256=" + elf + " ") != std::string::npos);
    CHECK(line.find(" ca_source=" + ca + " ") != std::string::npos);
}

void BadCsv(const std::string& csv, VisibilityMatrix::Error expected, const char* label) {
    const VisibilityMatrix::Result result = VisibilityMatrix::Parse(csv);
    if (result.ok || result.error != expected) {
        std::fprintf(stderr, "FAIL %s: ok=%d error=%s expected=%s\n", label, (int)result.ok,
                     VisibilityMatrix::ErrorName(result.error),
                     VisibilityMatrix::ErrorName(expected));
        std::exit(1);
    }
}

void TestSwitchAndConfig() {
    char value[] = "1";
    const SheetConfig enabled = ReadSheetConfig(value);
    CHECK(enabled.fetch_enabled);
    value[0] = '0';
    CHECK(enabled.fetch_enabled); // copied once; later changes do not flip it
    CHECK(!ReadSheetConfig(nullptr).fetch_enabled);
    CHECK(!ReadSheetConfig("").fetch_enabled);
    CHECK(!ReadSheetConfig("0").fetch_enabled);
    CHECK(ReadSheetConfig("true").fetch_enabled);
    CHECK(ReadSheetConfig("yes").fetch_enabled);
    CHECK(ReadSheetConfig("on").fetch_enabled);
    CHECK(!SheetConfig{}.fetch_enabled);
    CHECK(std::string(kFetchSwitch) == "EDEN_TILE_FILTER_FETCH");
    CHECK(kConnectTimeoutMs == 5000);
    CHECK(kTotalTimeoutMs == 15000);
    CHECK(kMaxRedirects == 3);
    CHECK(kMaxResponseBytes == 256u * 1024u);
    CHECK(kTlsVerifyPeer);
    CHECK(kTlsVerifyHost);
    CHECK(kTlsVerifyHostValue == 2L);
}

void TestUrlPolicy() {
    CHECK(BuildExportUrl("1AbCdEfGhIjKlMnOpQrStUvWxYz0123456789_-", "0") ==
          "https://docs.google.com/spreadsheets/d/"
          "1AbCdEfGhIjKlMnOpQrStUvWxYz0123456789_-/export?format=csv&gid=0");
    CHECK(BuildExportUrl("", "0").empty());
    CHECK(BuildExportUrl("bad/id", "0").empty());
    CHECK(BuildExportUrl("abc", "x").empty());
    CHECK(BuildExportUrl("abc", "").empty());
    CHECK(BuildExportUrl("abc", "1234567890123456").empty());
    CHECK(IsGoogleHost("docs.google.com"));
    CHECK(IsGoogleHost("accounts.google.com"));
    CHECK(IsGoogleHost("doc-0s-abc-docs.googleusercontent.com"));
    CHECK(!IsGoogleHost("docs.google.com."));
    CHECK(!IsGoogleHost("google.com.evil.example"));
    CHECK(!IsGoogleHost("evilgoogle.com"));
    CHECK(!IsGoogleHost("evil.example"));

    const std::string good = BuildExportUrl("abc", "0");
    CHECK(IsExportUrl(good));
    CHECK(!IsExportUrl("http://docs.google.com/spreadsheets/d/abc/export?format=csv&gid=0"));
    CHECK(!IsExportUrl("https://docs.google.com/spreadsheets/d/abc/export?format=html&gid=0"));
    CHECK(IsExportUrl("https://docs.google.com/spreadsheets/d/abc/export?gid=0&format=csv"));
    CHECK(!IsExportUrl("https://evil.example/spreadsheets/d/abc/export?format=csv&gid=0"));
    CHECK(!IsExportUrl("https://docs.google.com/spreadsheets/d/abc/export?format=csv&gid=x"));

    std::string out;
    CHECK(ResolveRedirect(good, "/spreadsheets/d/abc/export?format=csv&gid=1", out));
    CHECK(out == "https://docs.google.com/spreadsheets/d/abc/export?format=csv&gid=1");
    CHECK(ResolveRedirect(good, "https://doc-0s-abc-docs.googleusercontent.com/foo", out));
    CHECK(out == "https://doc-0s-abc-docs.googleusercontent.com/foo");
    CHECK(!ResolveRedirect(good, "http://docs.google.com/foo", out));
    CHECK(!ResolveRedirect(good, "https://evil.example/foo", out));
    CHECK(!ResolveRedirect(good, "https://docs.google.com.evil.example/foo", out));
    CHECK(!ResolveRedirect(good, "https://evilgoogle.com/foo", out));
    CHECK(!ResolveRedirect(good, "https://docs.google.com@evil.example/foo", out));
    CHECK(!ResolveRedirect(good, "https://docs.google.com:8443/foo", out));
    CHECK(!ResolveRedirect(good, "//evil.example/foo", out));
    CHECK(!ResolveRedirect(good, "relative/path", out));
    CHECK(!ResolveRedirect(good, "", out));
    CHECK(!ResolveRedirect(good, "https://docs.google.com/foo\r\nX: y", out));
}

void TestCsv() {
    const VisibilityMatrix::Result good = VisibilityMatrix::Parse(kValidCsv);
    CHECK(good.ok);
    CHECK(good.matrix == ExpectedMatrix());
    CHECK(good.matrix.sheet_revision == 1);
    CHECK(good.matrix.users.size() == 2);
    CHECK(good.matrix.users[0].id == "alice");
    CHECK(good.matrix.users[0].label == "Alice, A");
    CHECK(good.matrix.users[1].id == "bob");

    const char* reordered =
        "schema_version,revision,game_key,system_or_core,Bob | bob,\"Alice, A | alice\"\r\n"
        "1,1,mario,snes,1,0\r\n"
        "1,1,zelda,switch,0,1";
    const VisibilityMatrix::Result re = VisibilityMatrix::Parse(reordered);
    CHECK(re.ok);
    CHECK(re.matrix == ExpectedMatrix());

    const char* user_form =
        "schema_version,revision,game_key,system_or_core,user:bob,user:alice\r\n"
        "1,1,mario,snes,1,0\r\n"
        "1,1,zelda,switch,0,1\r\n";
    CHECK(VisibilityMatrix::Parse(user_form).matrix == ExpectedMatrix());

    BadCsv("", VisibilityMatrix::Error::empty_document, "empty");
    std::string bad_utf8 = kHead + "1,1,key,switch,1,";
    bad_utf8.push_back(static_cast<char>(0xFF));
    bad_utf8 += "\r\n";
    BadCsv(bad_utf8, VisibilityMatrix::Error::invalid_utf8, "invalid_utf8");
    std::string nul = kHead + "1,1,key,switch,1,";
    nul.push_back('\0');
    nul += "\r\n";
    BadCsv(nul, VisibilityMatrix::Error::malformed_csv, "nul");
    BadCsv("<!DOCTYPE html><html><body>login</body></html>", VisibilityMatrix::Error::html_response,
           "html");
    BadCsv(kHead + "1,1,key,switch,\"1,0\r\n", VisibilityMatrix::Error::truncated, "unterminated");
    BadCsv(kHead + "1,1,key,switch,\"1\"x,0\r\n", VisibilityMatrix::Error::malformed_csv,
           "trailing");
    BadCsv(kHead + "1,1,key,switch,1\r\n", VisibilityMatrix::Error::malformed_row, "short_row");
    BadCsv(kHead + "1,1,key,switch,1,0,9\r\n", VisibilityMatrix::Error::malformed_row, "long_row");
    BadCsv(kHead + "1,1,key,switch,1,0\r\n\r\n", VisibilityMatrix::Error::malformed_row,
           "blank_row");
    BadCsv("ver,revision,game_key,system_or_core,user:alice\r\n1,1,key,switch,1\r\n",
           VisibilityMatrix::Error::malformed_header, "header");
    BadCsv("schema_version,revision,game_key,system_or_core\r\n1,1,key,switch\r\n",
           VisibilityMatrix::Error::malformed_header, "no_users");
    BadCsv("schema_version,revision,game_key,system_or_core,rom_locator,user:alice\r\n"
           "1,1,key,switch,rom,1\r\n",
           VisibilityMatrix::Error::malformed_header, "rom_locator");
    BadCsv(kHead + "2,1,key,switch,1,0\r\n", VisibilityMatrix::Error::unsupported_version,
           "version");
    BadCsv(kHead, VisibilityMatrix::Error::empty_document, "no_rows");
    BadCsv(kHead + "1,0,key,switch,1,0\r\n", VisibilityMatrix::Error::invalid_revision,
           "revision_zero");
    BadCsv(kHead + "1,1,a,switch,1,0\r\n1,2,b,switch,0,1\r\n",
           VisibilityMatrix::Error::revision_mismatch, "revision_mismatch");
    BadCsv("schema_version,revision,game_key,system_or_core,user:a,user:a\r\n"
           "1,1,key,switch,1,0\r\n",
           VisibilityMatrix::Error::duplicate_column, "duplicate_user");
    BadCsv("schema_version,revision,game_key,system_or_core,user:bad/id\r\n"
           "1,1,key,switch,1\r\n",
           VisibilityMatrix::Error::malformed_header, "invalid_user_char");
    BadCsv("schema_version,revision,game_key,system_or_core,user:\r\n"
           "1,1,key,switch,1\r\n",
           VisibilityMatrix::Error::malformed_header, "empty_user");
    BadCsv("schema_version,revision,game_key,system_or_core,user:" +
               std::string(VisibilityMatrix::kMaxFieldLength + 1, 'u') +
               "\r\n1,1,key,switch,1\r\n",
           VisibilityMatrix::Error::field_too_long, "long_user");

    std::string wide = "schema_version,revision,game_key,system_or_core";
    for (int i = 0; i < 61; ++i) {
        wide += ",user:u" + std::to_string(i);
    }
    wide += "\r\n1,1,key,switch";
    for (int i = 0; i < 61; ++i) {
        wide += ",1";
    }
    wide += "\r\n";
    BadCsv(wide, VisibilityMatrix::Error::too_many_columns, "many_columns");

    std::string tall = kHead;
    for (std::size_t i = 0; i <= VisibilityMatrix::kMaxRows; ++i) {
        tall += "1,1,key" + std::to_string(i) + ",switch,1,0\r\n";
    }
    BadCsv(tall, VisibilityMatrix::Error::too_many_rows, "many_rows");

    BadCsv(kHead + "1,1,key," + std::string(VisibilityMatrix::kMaxFieldLength + 1, 's') +
               ",1,0\r\n",
           VisibilityMatrix::Error::field_too_long, "field_long");
    BadCsv(kHead + "1,1,key,switch,,0\r\n", VisibilityMatrix::Error::blank_cell, "blank_cell");
    BadCsv(kHead + "1,1,key,switch,2,0\r\n", VisibilityMatrix::Error::invalid_cell_value,
           "invalid_cell");
    BadCsv(kHead + "1,1,key,switch,#REF!,0\r\n", VisibilityMatrix::Error::formula_error,
           "formula_cell");
    BadCsv(kHead + "1,1,=A1,switch,1,0\r\n", VisibilityMatrix::Error::formula_error,
           "formula_meta");
    BadCsv(kHead + "1,1,key,switch,1,0\r\n1,1,key,switch,0,1\r\n",
           VisibilityMatrix::Error::duplicate_game_key, "duplicate_key");
    BadCsv(kHead + "1,1,bad key,switch,1,0\r\n", VisibilityMatrix::Error::invalid_game_key,
           "game_key");
    BadCsv(kHead + "1,1,key,bad system,1,0\r\n",
           VisibilityMatrix::Error::invalid_system_or_core, "system");
    BadCsv(std::string(kMaxResponseBytes + 1, 'a'), VisibilityMatrix::Error::response_too_large,
           "too_large");
}

void TestOwnerShapedExport() {
    Fixture f;
    f.replies.push_back(f.ValidReply(kOwnerCsv));
    const FetchOutcome o = RunOnce(f);
    CHECK(o.ok);
    CHECK(o.failure == Failure::None);
    CHECK(o.matrix == ExpectedMatrix());
    CHECK(f.logs.size() == 1);
    CHECK(f.logs[0].find(" error=none ") != std::string::npos);
}

void TestFetchSuccessAndLimits() {
    {
        Fixture f;
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(o.ok);
        CHECK(o.failure == Failure::None);
        CHECK(o.matrix == ExpectedMatrix());
        CHECK(f.requests.size() == 1);
        const TransportRequest& req = f.requests[0];
        CHECK(req.url == f.config.export_url);
        CHECK(req.connect_timeout_ms == 5000);
        CHECK(req.total_timeout_ms == 15000);
        CHECK(req.max_response_bytes == kMaxResponseBytes);
        CHECK(req.user_agent == kUserAgent);
        CHECK(f.logs.size() == 1);
        CheckLogShape(f.logs[0], f.config.elf_sha256, f.config.ca_source);
        CHECK(f.logs[0].find(" event=fetched ") != std::string::npos);
        CHECK(f.logs[0].find(" error=none ") != std::string::npos);
        CHECK(f.logs[0].find(" status=200 ") != std::string::npos);
        CHECK(f.logs[0].find(" attempt=1 ") != std::string::npos);
        CHECK(f.logs[0].find(" retry_after_ms=0 ") != std::string::npos);
        CHECK(f.logs[0].find(" ts=" + std::to_string(f.now_unix) + " ") != std::string::npos);
        CHECK(f.logs[0].find(" bytes=" + std::to_string(std::strlen(kValidCsv)) +
                             " validation=ok") != std::string::npos);
    }
    {
        // Disabled is the default and sends nothing.
        Fixture f;
        f.config.fetch_enabled = false;
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::Disabled);
        CHECK(f.requests.empty());
        CHECK(f.logs.size() == 1);
        CheckLogShape(f.logs[0], f.config.elf_sha256, f.config.ca_source);
        CHECK(f.logs[0].find(" event=skipped ") != std::string::npos);
        CHECK(f.logs[0].find(" error=disabled ") != std::string::npos);
    }
    {
        // Invalid export URL is refused before any request.
        Fixture f;
        f.config.export_url = "http://docs.google.com/spreadsheets/d/abc/export?format=csv&gid=0";
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::InvalidUrl);
        CHECK(f.requests.empty());
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=invalid_url ") != std::string::npos);
    }
    {
        ResponseBuffer buffer;
        buffer.limit = 8;
        CHECK(buffer.Append("12345", 5));
        CHECK(buffer.Append("678", 3));
        CHECK(buffer.bytes == "12345678");
        CHECK(!buffer.Append("9", 1));
        CHECK(buffer.overflow);
        CHECK(buffer.bytes.size() == 8);
        CHECK(!buffer.Append("x", static_cast<std::size_t>(-1)));
    }
    {
        Fixture f;
        TransportResponse r = f.ValidReply();
        r.body.assign(kMaxResponseBytes + 1, 'x');
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::ResponseTooLarge);
        CHECK(o.matrix.games.empty());
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=response_too_large ") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 200;
        r.too_large = true;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::ResponseTooLarge);
    }
    {
        Fixture f;
        f.on_request = [&f]() { f.monotonic += kTotalTimeoutMs + 1; };
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::DeadlineExceeded);
        CHECK(f.requests.size() == 1);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=deadline_exceeded ") != std::string::npos);
    }
}

void TestRedirects() {
    const std::string base = BuildExportUrl("abc", "0");
    const std::string next_path = "/spreadsheets/d/abc/export?format=csv&gid=1";
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 302;
        r.location = next_path;
        f.replies.push_back(r);
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(o.ok);
        CHECK(o.redirects == 1);
        CHECK(f.requests.size() == 2);
        CHECK(f.requests[1].url == "https://docs.google.com" + next_path);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" event=fetched ") != std::string::npos);
    }
    const char* bad_locations[] = {
        "http://docs.google.com/foo",
        "https://evil.example/foo",
        "https://docs.google.com.evil.example/foo",
        "https://evilgoogle.com/foo",
        "https://docs.google.com@evil.example/foo",
        "https://docs.google.com:8443/foo",
        "//evil.example/foo",
        "relative/path",
        "",
    };
    for (const char* location : bad_locations) {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 302;
        r.location = location;
        f.replies.push_back(r);
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::RedirectRejected);
        CHECK(f.requests.size() == 1);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=redirect_rejected ") != std::string::npos);
    }
    {
        Fixture f;
        f.config.export_url = base;
        for (int i = 0; i < 4; ++i) {
            TransportResponse r;
            r.code = TransportCode::Ok;
            r.status = 302;
            r.location = "https://docs.google.com/spreadsheets/d/abc/export?format=csv&gid=1";
            f.replies.push_back(r);
        }
        const FetchOutcome o = RunOnce(f);
        CHECK(!o.ok);
        CHECK(o.failure == Failure::RedirectLimit);
        CHECK(f.requests.size() == 1 + kMaxRedirects);
        CHECK(f.requests[0].url == base);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=redirect_limit ") != std::string::npos);
    }
    {
        Fixture f;
        for (int i = 0; i < kMaxRedirects; ++i) {
            TransportResponse r;
            r.code = TransportCode::Ok;
            r.status = 302;
            r.location = "https://docs.google.com/spreadsheets/d/abc/export?format=csv&gid=1";
            f.replies.push_back(r);
        }
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(o.ok);
        CHECK(o.redirects == kMaxRedirects);
        CHECK(f.requests.size() == 1 + kMaxRedirects);
    }
    {
        // A redirect hop gets only the time left for the whole fetch.
        Fixture f;
        int calls = 0;
        f.on_request = [&f, &calls]() {
            if (calls++ == 0) {
                f.monotonic += 12000;
            }
        };
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 302;
        r.location = next_path;
        f.replies.push_back(r);
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(o.ok);
        CHECK(f.requests.size() == 2);
        CHECK(f.requests[0].connect_timeout_ms == 5000);
        CHECK(f.requests[0].total_timeout_ms == 15000);
        CHECK(f.requests[1].connect_timeout_ms == 3000);
        CHECK(f.requests[1].total_timeout_ms == 3000);
    }
}

void TestFailures() {
    {
        Fixture f;
        f.ca = {false, false};
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::CaMissing);
        CHECK(f.requests.empty());
        CHECK(f.logs.size() == 1);
        CheckLogShape(f.logs[0], f.config.elf_sha256, f.config.ca_source);
        CHECK(f.logs[0].find(" error=ca_missing ") != std::string::npos);
    }
    {
        Fixture f;
        f.ca = {true, false};
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::CaMissing);
        CHECK(f.requests.empty());
    }
    {
        Fixture f;
        f.now_unix = kMinValidClockUnix - 1;
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::ClockInvalid);
        CHECK(f.requests.empty());
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=clock_invalid ") != std::string::npos);
    }
    {
        Fixture f;
        f.now_unix = 0;
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::ClockInvalid);
        CHECK(f.requests.empty());
        CHECK(f.logs[0].find(" ts=0 ") != std::string::npos);
    }
    {
        Fixture f;
        f.now_unix = kMaxValidClockUnix;
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::ClockInvalid);
        CHECK(f.requests.empty());
    }
    {
        Fixture f;
        f.now_unix = kMinValidClockUnix;
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(o.ok);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::TlsVerifyFailed;
        r.ssl_verify_result = 20;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::CaOutdated);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=ca_outdated ") != std::string::npos);
        CHECK(f.logs[0].find(" detail=") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::TlsVerifyFailed;
        r.ssl_verify_result = 10;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::ClockInvalid);
        CHECK(f.logs[0].find(" error=clock_invalid ") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::TlsVerifyFailed;
        r.ssl_verify_result = 62; // hostname mismatch
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::TlsFailure);
        CHECK(f.logs[0].find(" error=tls_failure ") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::SslConnectError;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::TlsFailure);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::SslCacertBadfile;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::CaMissing);
        CHECK(f.logs[0].find(" error=ca_missing ") != std::string::npos);
    }
    for (const TransportCode code : {TransportCode::CouldNotConnect,
                                     TransportCode::CouldNotResolveHost, TransportCode::Timeout,
                                     TransportCode::RecvError, TransportCode::SendError}) {
        Fixture f;
        TransportResponse r;
        r.code = code;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::NetworkLost);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=network_lost ") != std::string::npos);
    }
    for (const int status : {403, 404}) {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = status;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::SharingRevoked);
        CHECK(o.status == status);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=sharing_revoked ") != std::string::npos);
        CHECK(f.logs[0].find(" status=" + std::to_string(status) + " ") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 429;
        r.retry_after = "7";
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::Throttled);
        CHECK(o.retry_after_ms == 7000);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=throttled ") != std::string::npos);
        CHECK(f.logs[0].find(" status=429 ") != std::string::npos);
        CHECK(f.logs[0].find(" retry_after_ms=7000 ") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 503;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::Throttled);
        CHECK(o.retry_after_ms == 0);
        CHECK(f.logs[0].find(" status=503 ") != std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::Ok;
        r.status = 500;
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::HttpStatus);
        CHECK(f.logs[0].find(" error=http_status ") != std::string::npos);
    }
    {
        Fixture f;
        const std::string html = "<!DOCTYPE html><html>login</html>";
        f.replies.push_back(f.ValidReply(html));
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::CsvInvalid);
        CHECK(o.matrix.games.empty());
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" error=csv_invalid ") != std::string::npos);
        CHECK(f.logs[0].find(" detail=html_response") != std::string::npos);
        CHECK(f.logs[0].find(" bytes=" + std::to_string(html.size()) + " validation=html_response") !=
              std::string::npos);
    }
    {
        Fixture f;
        f.replies.push_back(f.ValidReply(kHead + "1,1,key,switch,,0\r\n"));
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::CsvInvalid);
        CHECK(f.logs[0].find(" detail=blank_cell") != std::string::npos);
        CHECK(!o.ok);
    }
    // Name table is distinct and stable.
    CHECK(std::string(FailureName(Failure::CaMissing)) == "ca_missing");
    CHECK(std::string(FailureName(Failure::CaOutdated)) == "ca_outdated");
    CHECK(std::string(FailureName(Failure::ClockInvalid)) == "clock_invalid");
    CHECK(std::string(FailureName(Failure::TlsFailure)) == "tls_failure");
    CHECK(std::string(FailureName(Failure::SharingRevoked)) == "sharing_revoked");
    CHECK(std::string(FailureName(Failure::Throttled)) == "throttled");
    CHECK(std::string(FailureName(Failure::NetworkLost)) == "network_lost");
}

void TestLogging() {
    LogRecord rec;
    rec.timestamp = 123;
    rec.elf_sha256 = std::string(64, 'a');
    rec.ca_source = "/path with space\nnew";
    rec.event = "failed";
    rec.error = "network_lost";
    rec.status = 0;
    rec.attempt = 7;
    rec.retry_after_ms = 0;
    rec.detail = "bad\nline";
    const std::string line = FormatLogLine(rec);
    CHECK(line.find('\n') == std::string::npos);
    CHECK(line.find(" ca_source=/path_with_space_new ") != std::string::npos);
    CHECK(line.find(" detail=bad_line") != std::string::npos);
    CHECK(line.find(" attempt=7 ") != std::string::npos);
    CHECK(line.find(" ts=123 ") != std::string::npos);
    CheckLogShape(line, rec.elf_sha256, "/path_with_space_new");
    rec.bytes = 1234;
    rec.validation = "ok";
    const std::string sized = FormatLogLine(rec);
    CHECK(sized.find(" detail=bad_line bytes=1234 validation=ok") != std::string::npos);
    CheckLogShape(sized, rec.elf_sha256, "/path_with_space_new");
    const LogRecord empty;
    CHECK(FormatLogLine(empty).find(" detail=- bytes=0 validation=not_run") != std::string::npos);
}

void TestTransportDiagnostics() {
    // Issue #249: a transport failure appends peer, os_errno and curl_error after validation.
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::CouldNotConnect;
        r.peer = "203.0.113.7:443";
        r.os_errno = 61;
        r.curl_error = "Failed to connect to docs.google.com port 443: Connection refused";
        f.replies.push_back(r);
        const FetchOutcome o = RunOnce(f);
        CHECK(o.failure == Failure::NetworkLost);
        CHECK(f.logs.size() == 1);
        CheckLogShape(f.logs[0], f.config.elf_sha256, f.config.ca_source);
        const std::string tail =
            " detail=connect bytes=0 validation=not_run peer=203.0.113.7:443 os_errno=61"
            " curl_error=Failed_to_connect_to_docs.google.com_port_443:_Connection_refused";
        CHECK(f.logs[0].size() >= tail.size());
        CHECK(f.logs[0].compare(f.logs[0].size() - tail.size(), tail.size(), tail) == 0);
    }
    {
        Fixture f;
        TransportResponse r;
        r.code = TransportCode::CouldNotResolveHost;
        f.replies.push_back(r);
        (void)RunOnce(f);
        CHECK(f.logs.size() == 1);
        const std::string tail = " validation=not_run peer=- os_errno=0 curl_error=-";
        CHECK(f.logs[0].compare(f.logs[0].size() - tail.size(), tail.size(), tail) == 0);
    }
    {
        Fixture f;
        f.replies.push_back(f.ValidReply());
        const FetchOutcome o = RunOnce(f);
        CHECK(o.ok);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" peer=") == std::string::npos);
        CHECK(f.logs[0].find(" os_errno=") == std::string::npos);
        CHECK(f.logs[0].find(" curl_error=") == std::string::npos);
    }
    {
        Fixture f;
        TransportResponse r;
        r.status = 404;
        f.replies.push_back(r);
        (void)RunOnce(f);
        CHECK(f.logs.size() == 1);
        CHECK(f.logs[0].find(" peer=") == std::string::npos);
    }
}

void TestRetryAndJitter() {
    CHECK(ParseRetryAfterMs("7") == 7000);
    CHECK(ParseRetryAfterMs(" 12 ") == 12000);
    CHECK(ParseRetryAfterMs("0") == 0);
    CHECK(ParseRetryAfterMs("") == 0);
    CHECK(ParseRetryAfterMs("abc") == 0);
    CHECK(ParseRetryAfterMs("-1") == 0);
    CHECK(ParseRetryAfterMs("999999") == kRetryAfterCapMs);
    CHECK(PollDelayMs(0) == 60000);
    CHECK(PollDelayMs(100) == 66000);
    CHECK(PollDelayMs(-100) == 54000);
    CHECK(PollDelayMs(500) == 66000);
    CHECK(PollDelayMs(-500) == 54000);
    CHECK(ThrottleDelayMs(1, 0) == 1000);
    CHECK(ThrottleDelayMs(2, 0) == 2000);
    CHECK(ThrottleDelayMs(3, 0) == 4000);
    CHECK(ThrottleDelayMs(2, 7000) == 7000);
    CHECK(ThrottleDelayMs(2, kRetryAfterCapMs) == kRetryAfterCapMs);
    CHECK(ThrottleDelayMs(99, 0) <= kRetryAfterCapMs);
}

void TestPollerRecoveryAndLeaks() {
    {
        Fixture f;
        SheetPoller poller(f.config, f.runtime);
        f.replies.push_back(f.ValidReply(kValidCsv));
        TransportResponse down;
        down.code = TransportCode::CouldNotConnect;
        f.replies.push_back(down);
        f.replies.push_back(f.ValidReply(kValidCsv2));
        f.replies.push_back(f.ValidReply(kValidCsv2));

        const PollResult r1 = poller.Poll(0);
        CHECK(r1.fetch.ok);
        CHECK(r1.fetch.recovered == false);
        CHECK(r1.next_delay_ms == kPollIntervalMs);
        CHECK(poller.HasMatrix());
        CHECK(poller.LastMatrix() == ExpectedMatrix());
        CHECK(!poller.HadFailure());

        const PollResult r2 = poller.Poll(0);
        CHECK(!r2.fetch.ok);
        CHECK(r2.fetch.failure == Failure::NetworkLost);
        CHECK(r2.next_delay_ms == kPollIntervalMs);
        CHECK(poller.HasMatrix());
        CHECK(poller.LastMatrix() == ExpectedMatrix());
        CHECK(poller.HadFailure());
        CHECK(poller.LastFailure() == Failure::NetworkLost);

        const PollResult r3 = poller.Poll(0);
        CHECK(r3.fetch.ok);
        CHECK(r3.fetch.recovered == true);
        CHECK(r3.next_delay_ms == kPollIntervalMs);
        CHECK(!poller.HadFailure());
        CHECK(poller.LastMatrix() == VisibilityMatrix::Parse(kValidCsv2).matrix);

        const PollResult r4 = poller.Poll(0);
        CHECK(r4.fetch.ok);
        CHECK(r4.fetch.recovered == false);
        CHECK(f.logs.size() == 4);
        CHECK(f.logs[0].find(" event=fetched ") != std::string::npos);
        CHECK(f.logs[1].find(" error=network_lost ") != std::string::npos);
        CHECK(f.logs[2].find(" event=recovered ") != std::string::npos);
        CHECK(f.logs[3].find(" event=fetched ") != std::string::npos);
        for (const std::string& line : f.logs) {
            CheckLogShape(line, f.config.elf_sha256, f.config.ca_source);
            CHECK(line.find(" elf_sha256=" + f.config.elf_sha256 + " ") != std::string::npos);
        }
    }
    {
        // No valid matrix yet: a failure stores nothing.
        Fixture f;
        SheetPoller poller(f.config, f.runtime);
        TransportResponse down;
        down.code = TransportCode::CouldNotConnect;
        f.replies.push_back(down);
        const PollResult r = poller.Poll(0);
        CHECK(!r.fetch.ok);
        CHECK(!poller.HasMatrix());
        CHECK(poller.LastMatrix().games.empty());
    }
    {
        // Repeated polling: one request at a time, one log line per poll, bounded delay.
        Fixture f;
        for (int i = 0; i < 1000; ++i) {
            if (i % 3 == 0) {
                TransportResponse down;
                down.code = TransportCode::CouldNotConnect;
                f.replies.push_back(down);
            } else {
                f.replies.push_back(f.ValidReply((i % 2 == 0) ? kValidCsv : kValidCsv2));
            }
        }
        SheetPoller poller(f.config, f.runtime);
        for (int i = 0; i < 1000; ++i) {
            const int jitter = (i % 201) - 100;
            const PollResult r = poller.Poll(jitter);
            CHECK(r.next_delay_ms >= 54000);
            CHECK(r.next_delay_ms <= 66000);
            CHECK(poller.Attempts() == i + 1);
        }
        CHECK(f.requests.size() == 1000);
        CHECK(f.max_active == 1);
        CHECK(f.active == 0);
        CHECK(f.logs.size() == 1000);
        CHECK(poller.HasMatrix());
    }
    {
        // Re-entrant poll while a request is in flight is refused and starts no request.
        Fixture f;
        auto poller = std::make_unique<SheetPoller>(f.config, f.runtime);
        bool reentered = false;
        PollResult inner;
        f.on_request = [&]() {
            if (!reentered) {
                reentered = true;
                inner = poller->Poll(0);
            }
        };
        f.replies.push_back(f.ValidReply());
        const PollResult outer = poller->Poll(0);
        CHECK(reentered);
        CHECK(inner.busy);
        CHECK(inner.fetch.failure == Failure::Busy);
        CHECK(outer.fetch.ok);
        CHECK(f.requests.size() == 1);
        CHECK(f.max_active == 1);
        CHECK(f.active == 0);
        CHECK(f.logs.size() == 2);
        CHECK(f.logs[0].find(" error=busy ") != std::string::npos);
        CHECK(f.logs[1].find(" event=fetched ") != std::string::npos);
        f.on_request = nullptr;
        f.replies.push_back(f.ValidReply());
        CHECK(poller->Poll(0).fetch.ok);
        CHECK(f.requests.size() == 2);
    }
    {
        // Throttling: Retry-After and exponential backoff, capped, resets after max retries.
        Fixture f;
        SheetPoller poller(f.config, f.runtime);
        auto push_throttle = [&](int status, const char* retry_after) {
            TransportResponse r;
            r.code = TransportCode::Ok;
            r.status = status;
            if (retry_after != nullptr) {
                r.retry_after = retry_after;
            }
            f.replies.push_back(r);
        };
        push_throttle(429, "7");
        PollResult r = poller.Poll(0);
        CHECK(r.fetch.failure == Failure::Throttled);
        CHECK(r.fetch.retry_after_ms == 7000);
        CHECK(r.next_delay_ms == 7000);
        push_throttle(503, nullptr);
        r = poller.Poll(0);
        CHECK(r.next_delay_ms == 2000);
        push_throttle(429, "999999");
        r = poller.Poll(0);
        CHECK(r.fetch.retry_after_ms == kRetryAfterCapMs);
        CHECK(r.next_delay_ms == kRetryAfterCapMs);
        push_throttle(429, nullptr);
        r = poller.Poll(0);
        CHECK(r.next_delay_ms == kPollIntervalMs);
        push_throttle(429, nullptr);
        r = poller.Poll(0);
        CHECK(r.next_delay_ms == 1000);
        CHECK(f.requests.size() == 5);
        for (const std::string& line : f.logs) {
            CheckLogShape(line, f.config.elf_sha256, f.config.ca_source);
            CHECK(line.find(" error=throttled ") != std::string::npos);
        }
    }
    {
        // Always failing polls stay one request per poll (no internal retry loop).
        Fixture f;
        for (int i = 0; i < 50; ++i) {
            TransportResponse r;
            r.code = TransportCode::Ok;
            r.status = 500;
            f.replies.push_back(r);
        }
        SheetPoller poller(f.config, f.runtime);
        for (int i = 0; i < 50; ++i) {
            const PollResult out = poller.Poll(0);
            CHECK(out.next_delay_ms == kPollIntervalMs);
        }
        CHECK(f.requests.size() == 50);
        CHECK(f.logs.size() == 50);
    }
}

void TestElfHash(const char* argv0) {
    CHECK(IsSha256Hex(std::string(64, 'a')));
    CHECK(IsSha256Hex(std::string(64, 'F')));
    CHECK(!IsSha256Hex(""));
    CHECK(!IsSha256Hex(std::string(63, 'a')));
    CHECK(!IsSha256Hex(std::string(64, 'z')));
    std::string digest;
    CHECK(ElfHashFile(argv0, digest));
    CHECK(digest.size() == 64);
    CHECK(IsSha256Hex(digest));
    std::string digest2;
    CHECK(ElfHashFile(argv0, digest2));
    CHECK(digest == digest2);
    CHECK(!ElfHashFile("/nonexistent/eglantineps5-elf", digest));
}

} // namespace

// Issue #249: EDEN_TILE_FILTER_SHEET_ENDPOINT picks the export or the gviz CSV endpoint.
void TestSheetEndpoint() {
    CHECK(std::string(kSheetEndpointSwitch) == "EDEN_TILE_FILTER_SHEET_ENDPOINT");
    SheetEndpoint endpoint = SheetEndpoint::Gviz;
    CHECK(ParseSheetEndpoint(nullptr, endpoint));
    CHECK(endpoint == SheetEndpoint::Export);
    endpoint = SheetEndpoint::Gviz;
    CHECK(ParseSheetEndpoint("", endpoint));
    CHECK(endpoint == SheetEndpoint::Export);
    CHECK(ParseSheetEndpoint("gviz", endpoint));
    CHECK(endpoint == SheetEndpoint::Gviz);
    // Every other value is refused and leaves the output alone.
    for (const char* bad : {"GVIZ", "gviz ", "export", "1", "0", "tq", "https://evil.example/"}) {
        endpoint = SheetEndpoint::Gviz;
        CHECK(!ParseSheetEndpoint(bad, endpoint));
        CHECK(endpoint == SheetEndpoint::Gviz);
    }

    const std::string id = "1AbCdEfGhIjKlMnOpQrStUvWxYz0123456789_-";
    CHECK(BuildSheetUrl(SheetEndpoint::Export, id, "0") == BuildExportUrl(id, "0"));
    CHECK(BuildSheetUrl(SheetEndpoint::Gviz, id, "0") ==
          "https://docs.google.com/spreadsheets/d/" + id + "/gviz/tq?tqx=out:csv&gid=0");
    CHECK(BuildGvizUrl(id, "123") ==
          "https://docs.google.com/spreadsheets/d/" + id + "/gviz/tq?tqx=out:csv&gid=123");
    CHECK(BuildGvizUrl("", "0").empty());
    CHECK(BuildGvizUrl("bad/id", "0").empty());
    CHECK(BuildGvizUrl("abc", "x").empty());
    CHECK(BuildGvizUrl("abc", "").empty());
    CHECK(BuildSheetUrl(SheetEndpoint::Gviz, "abc", "1234567890123456").empty());

    // The same host allowlist: only https://docs.google.com with the pinned path and query.
    CHECK(IsSheetUrl(BuildExportUrl("abc", "0")));
    CHECK(IsSheetUrl(BuildGvizUrl("abc", "0")));
    CHECK(IsGvizUrl(BuildGvizUrl("abc", "0")));
    CHECK(!IsGvizUrl(BuildExportUrl("abc", "0")));
    CHECK(!IsExportUrl(BuildGvizUrl("abc", "0")));
    CHECK(IsGvizUrl("https://docs.google.com/spreadsheets/d/abc/gviz/tq?gid=0&tqx=out:csv"));
    CHECK(!IsSheetUrl("http://docs.google.com/spreadsheets/d/abc/gviz/tq?tqx=out:csv&gid=0"));
    CHECK(!IsSheetUrl("https://evil.example/spreadsheets/d/abc/gviz/tq?tqx=out:csv&gid=0"));
    CHECK(!IsSheetUrl("https://docs.google.com:444/spreadsheets/d/abc/gviz/tq?tqx=out:csv&gid=0"));
    CHECK(!IsSheetUrl("https://docs.google.com/spreadsheets/d/abc/gviz/tq?tqx=out:json&gid=0"));
    CHECK(!IsSheetUrl("https://docs.google.com/spreadsheets/d/abc/gviz/tq?tqx=out:csv&gid=x"));
    CHECK(!IsSheetUrl("https://docs.google.com/spreadsheets/d/abc/gviz/tq?tqx=out:csv"));
    CHECK(!IsSheetUrl("https://docs.google.com/spreadsheets/d/abc/gviz/tqx?tqx=out:csv&gid=0"));
    CHECK(!IsSheetUrl("https://docs.google.com/spreadsheets/d/a$c/gviz/tq?tqx=out:csv&gid=0"));
}

// Issue #249: gviz quotes every field. The parsed matrix equals the unquoted export.
const char* kOwnerGvizCsv =
    "\"schema_version\",\"revision\",\"game_key\",\"system_or_core\",\"Alice | alice\","
    "\"Bob | bob\"\n"
    "\"1\",\"1\",\"mario\",\"snes\",\"0\",\"1\"\n"
    "\"1\",\"1\",\"zelda\",\"switch\",\"1\",\"0\"";

void TestGvizQuotedCsv() {
    const VisibilityMatrix::Result plain = VisibilityMatrix::Parse(kOwnerCsv);
    const VisibilityMatrix::Result quoted = VisibilityMatrix::Parse(kOwnerGvizCsv);
    CHECK(plain.ok);
    CHECK(quoted.ok);
    CHECK(quoted.matrix == plain.matrix);

    Fixture f;
    f.config.export_url = BuildSheetUrl(SheetEndpoint::Gviz, "abc", "0");
    f.replies.push_back(f.ValidReply(kOwnerGvizCsv));
    const FetchOutcome o = RunOnce(f);
    CHECK(o.ok);
    CHECK(o.failure == Failure::None);
    CHECK(o.matrix == plain.matrix);
    CHECK(f.requests.size() == 1);
    CHECK(f.requests[0].url ==
          "https://docs.google.com/spreadsheets/d/abc/gviz/tq?tqx=out:csv&gid=0");
}

int main(int argc, char** argv) {
    CHECK(argc >= 1);
    TestSwitchAndConfig();
    TestUrlPolicy();
    TestCsv();
    TestOwnerShapedExport();
    TestSheetEndpoint();
    TestGvizQuotedCsv();
    TestFetchSuccessAndLimits();
    TestRedirects();
    TestFailures();
    TestLogging();
    TestTransportDiagnostics();
    TestRetryAndJitter();
    TestPollerRecoveryAndLeaks();
    TestElfHash(argv[0]);
    std::puts("tile filter sheet fetch PASS");
    return 0;
}
"""


def run(cmd: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, cwd=cwd, text=True, capture_output=True, timeout=180)


def main() -> int:
    cxx = find_compiler(("clang++-18", "clang++", "g++"))
    cc = find_compiler(("clang-18", "clang", "gcc"))
    with tempfile.TemporaryDirectory(prefix="eglantineps5-sheet-fetch-") as tmp:
        work = Path(tmp)
        test_file = work / "check.cpp"
        test_file.write_text(TEST)
        sha_obj = work / "self_update_sha256.o"
        result = run(
            [
                cc,
                "-std=c11",
                "-O1",
                "-c",
                str(ROOT / "headless/update_check/self_update_sha256.c"),
                "-o",
                str(sha_obj),
            ]
        )
        if result.returncode != 0:
            print(result.stdout)
            print(result.stderr)
            return result.returncode
        binary = work / "check"
        result = run(
            [
                cxx,
                "-std=c++20",
                "-O1",
                "-g",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                "-I",
                str(ROOT / "headless"),
                str(test_file),
                str(sha_obj),
                "-o",
                str(binary),
            ]
        )
        if result.returncode != 0:
            print(result.stdout)
            print(result.stderr)
            return result.returncode
        env = dict(os.environ)
        if sys.platform.startswith("linux"):
            env.setdefault("ASAN_OPTIONS", "detect_leaks=1")
        result = subprocess.run(
            [str(binary)], text=True, capture_output=True, timeout=180, env=env
        )
        print(result.stdout, end="")
        if result.stderr:
            print(result.stderr, end="", file=sys.stderr)
        if result.returncode != 0:
            return result.returncode
        if "tile filter sheet fetch PASS" not in result.stdout:
            print("RED: test binary did not print the PASS marker")
            return 1

    policy = (ROOT / "tools/check-sheet-fetch.py").read_text()  # keep script path stable
    assert policy

    # Source checks: the PS5 adapter pins libcurl and OpenSSL verification.
    ps5 = (ROOT / "headless/tile_filter/sheet_ps5.cpp").read_text()
    for needle in (
        "console_curl_setup(easy)",
        "console_curl_ca_file()",
        "CURLOPT_SSL_VERIFYPEER",
        "CURLOPT_SSL_VERIFYHOST",
        "CURLOPT_PROTOCOLS_STR, \"https\"",
        "CURLOPT_REDIR_PROTOCOLS_STR, \"https\"",
        "CURLOPT_FOLLOWLOCATION, 0L",
        "CURLOPT_CONNECTTIMEOUT_MS",
        "CURLOPT_TIMEOUT_MS",
        "CURLOPT_MAXFILESIZE_LARGE",
        "CURLOPT_WRITEFUNCTION",
        "CURLOPT_HEADERFUNCTION",
        "std::getenv(kFetchSwitch)",
        "CURLOPT_OPENSOCKETFUNCTION",
        "CURLOPT_ERRORBUFFER",
        "CURLINFO_OS_ERRNO",
    ):
        assert needle in ps5, f"sheet_ps5.cpp must contain {needle!r}"
    assert re.search(r"CURLOPT_SSL_VERIFYPEER\s*,\s*1L", ps5)
    assert re.search(r"CURLOPT_SSL_VERIFYHOST\s*,\s*2L", ps5)
    assert "CURLOPT_SSL_VERIFYPEER" in ps5 and not re.search(
        r"CURLOPT_SSL_VERIFYPEER\s*,\s*(?:0|false)", ps5
    )
    assert not re.search(r"CURLOPT_SSL_VERIFYHOST\s*,\s*(?:0|1)\b", ps5)
    assert "SSL_VERIFY_NONE" not in ps5
    assert not re.search(r"verify_peer\s*=\s*false|verify_host\s*=\s*false", ps5)
    assert ps5.count("std::getenv") == 1
    assert "CURLOPT_FOLLOWLOCATION, 0L" in ps5
    assert not re.search(r"CURLOPT_FOLLOWLOCATION\s*,\s*1", ps5)
    assert not re.search(r"CURLOPT_PROTOCOLS_STR\s*,\s*\"(?!https\")", ps5)
    assert not re.search(r"CURLOPT_REDIR_PROTOCOLS_STR\s*,\s*\"(?!https\")", ps5)

    # One parser: the fetch hands the body to the matrix parser, and no second CSV parser exists.
    assert not (ROOT / "headless/tile_filter/sheet_csv.h").exists()
    fetch = (ROOT / "headless/tile_filter/sheet_fetch.h").read_text()
    assert '#include "../visibility_matrix.h"' in fetch
    assert "VisibilityMatrix::Parse(response.body)" in fetch
    assert "Csv::" not in fetch

    # Core headers are pure, do not read the environment, and write no live visibility.
    core = [
        "headless/tile_filter/sheet_policy.h",
        "headless/tile_filter/sheet_log.h",
        "headless/tile_filter/sheet_fetch.h",
        "headless/tile_filter/sheet_elf.h",
        "headless/tile_filter/sheet_ps5.h",
        "headless/tile_filter/sheet_ps5.cpp",
    ]
    for rel in core:
        text = (ROOT / rel).read_text()
        for banned in ("tbl_iconinfo", "app.db", "sqlite3_", "EDEN_TILE_FILTER_APPLY"):
            assert banned not in text, f"{rel} must not touch live visibility ({banned})"
        if rel != "headless/tile_filter/sheet_ps5.cpp":
            assert "getenv" not in text, f"{rel} must not read the environment"

    # CI and host test hook.
    workflow = (ROOT / ".github/workflows/release.yml").read_text()
    assert workflow.count("tools/check-sheet-fetch.py") >= 2, (
        "release.yml must run tools/check-sheet-fetch.py in both check jobs"
    )
    host_script = (ROOT / "tools/build-headless-host.sh").read_text()
    assert "tools/check-sheet-fetch.py" in host_script

    # The CA source never disables verification in the shared console shim.
    console_curl = (ROOT / "headless/update_check/console_curl.c").read_text()
    assert "CURLOPT_CAINFO" in console_curl
    assert "CURLOPT_SSL_VERIFYPEER" not in console_curl
    assert "CURLOPT_SSL_VERIFYHOST" not in console_curl

    # Documentation records the decision and the console evidence still owed.
    doc = (ROOT / "docs/TILE_FILTER_FETCH.md").read_text()
    for needle in (
        "libcurl",
        "OpenSSL",
        "CA_LIST.cer",
        "EDEN_TILE_FILTER_FETCH",
        "https://docs.google.com/spreadsheets/d/",
        "console",
        "Partial",
        "VisibilityMatrix::Parse",
        "schema_version",
        "docs/VISIBILITY-MATRIX.md",
    ):
        assert needle in doc, f"docs/TILE_FILTER_FETCH.md must mention {needle!r}"

    main_cpp = (ROOT / "headless/tile_filter/main.cpp").read_text()
    assert "kFetchMode" in main_cpp and "RunFetchMode(" in main_cpp
    # Issue #249: the endpoint switch is read next to the sheet id and gid, once per fetch
    # path, and refused when it holds any value other than gviz.
    # Issue #298: the watch start parses the endpoint switch in CheckWatchStart, before its refusal line.
    sync_body = main_cpp[main_cpp.index("int RunSyncMode") : main_cpp.index("int RunAutoloadMode")]
    assert sync_body.count("CheckWatchStart(") == 1, "int RunSyncMode must run CheckWatchStart once"
    assert sync_body.index("CheckWatchStart(") < sync_body.index("SheetPs5Config("), "int RunSyncMode"
    fetch_body = main_cpp[main_cpp.index("int RunFetchMode") : main_cpp.index("int main(")]
    assert fetch_body.count("ReadSheetEndpointSwitch(") == 1, "int RunFetchMode must read the endpoint switch once"
    assert fetch_body.index("ReadSheetEndpointSwitch(") < fetch_body.index("SheetPs5Config("), "int RunFetchMode"
    assert main_cpp.count("std::getenv(Eden::TileFilter::kSheetEndpointSwitch)") == 2
    watch_start = (ROOT / "headless/tile_filter/watch_start.h").read_text()
    check_body = watch_start[watch_start.index("inline WatchStart CheckWatchStart") :]
    assert check_body.count("ParseSheetEndpoint(") == 1, "CheckWatchStart must parse the endpoint switch once"
    assert check_body.index("ParseSheetEndpoint(") < check_body.index("ReadSheetConfig("), "CheckWatchStart"
    assert "ParseSheetEndpoint(" in watch_start
    for rel in ("docs/TILE_FILTER_FETCH.md", "docs/TILE-FILTER.md"):
        text = (ROOT / rel).read_text()
        for needle in ("EDEN_TILE_FILTER_SHEET_ENDPOINT", "gviz/tq?tqx=out:csv"):
            assert needle in text, f"{rel} must mention {needle!r}"

    # Issue #249: a 0.0.0.0 answer, or no address written, is a failed lookup.
    lookup = console_curl[console_curl.index("static int console_curl_lookup") :]
    lookup = lookup[: lookup.index("\n}\n") + 3]
    assert "address->s_addr = 0;" in lookup
    assert lookup.index("address->s_addr = 0;") < lookup.index("sceNetResolverStartNtoa(")
    assert "htonl(INADDR_ANY)" in lookup and "EAI_NONAME" in lookup
    fetch_mode = main_cpp[main_cpp.index("int RunFetchMode") : main_cpp.index("int main(")]
    for banned in ("Inspect", "kDefaultDatabase", "kDatabaseSwitch", "sqlite", "app.db"):
        assert banned not in fetch_mode, f"the fetch mode must not touch app.db ({banned})"

    makefile = (ROOT / "headless/tile_filter/Makefile").read_text()
    for needle in (
        "../update_check/console_curl.c",
        "../update_check/self_update_sha256.c",
        "sheet_ps5.cpp",
        "libcurl.a",
        "libzstd.a",
        "=console_curl_$(name)",
        "fcntl=__wrap_fcntl",
    ):
        assert needle in makefile, f"headless/tile_filter/Makefile must link {needle!r}"
    assert "libcurl.a" in (ROOT / "tools/build-tile-filter.sh").read_text()

    print("tile filter sheet fetch source checks PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
