// SPDX-License-Identifier: GPL-3.0-or-later
#include "forwarder_tile.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace Eden::Forwarder {
namespace fs = std::filesystem;
namespace {

std::string Quote(std::string_view text)
{
    std::string out = "\"";
    for (const char c : text)
    {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\')
        {
            out += '\\';
            out += c;
        }
        else if (byte < 0x20)
        {
            char escape[8];
            std::snprintf(escape, sizeof escape, "\\u%04x", static_cast<unsigned>(byte));
            out += escape;
        }
        else
        {
            out += c;
        }
    }
    out += '"';
    return out;
}

struct Json
{
    std::string_view text;
    std::size_t pos = 0;

    void Space()
    {
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\t'))
            ++pos;
    }

    bool Eat(char c)
    {
        Space();
        if (pos < text.size() && text[pos] == c)
        {
            ++pos;
            return true;
        }
        return false;
    }

    bool String(std::string &out)
    {
        Space();
        if (pos >= text.size() || text[pos] != '"')
            return false;
        ++pos;
        out.clear();
        while (pos < text.size())
        {
            const char c = text[pos++];
            if (c == '"')
                return true;
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (pos >= text.size())
                return false;
            const char escape = text[pos++];
            switch (escape)
            {
            case '"':
            case '\\':
            case '/':
                out += escape;
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'u':
            {
                if (pos + 4 > text.size())
                    return false;
                unsigned code = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char digit = text[pos++];
                    code <<= 4;
                    if (digit >= '0' && digit <= '9')
                        code |= static_cast<unsigned>(digit - '0');
                    else if (digit >= 'a' && digit <= 'f')
                        code |= static_cast<unsigned>(digit - 'a' + 10);
                    else if (digit >= 'A' && digit <= 'F')
                        code |= static_cast<unsigned>(digit - 'A' + 10);
                    else
                        return false;
                }
                if (code < 0x80)
                {
                    out += static_cast<char>(code);
                }
                else if (code < 0x800)
                {
                    out += static_cast<char>(0xC0 | (code >> 6));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                }
                else
                {
                    out += static_cast<char>(0xE0 | (code >> 12));
                    out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                }
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    // Skips any value: a string, a number, a literal, an object or an array.
    bool Skip()
    {
        Space();
        if (pos >= text.size())
            return false;
        const char first = text[pos];
        if (first == '"')
        {
            std::string ignored;
            return String(ignored);
        }
        if (first == '{' || first == '[')
        {
            const bool object = first == '{';
            const char close = object ? '}' : ']';
            ++pos;
            if (Eat(close))
                return true;
            for (;;)
            {
                if (object)
                {
                    std::string key;
                    if (!String(key) || !Eat(':'))
                        return false;
                }
                if (!Skip())
                    return false;
                if (Eat(close))
                    return true;
                if (!Eat(','))
                    return false;
            }
        }
        const std::size_t start = pos;
        while (pos < text.size() && text[pos] != ',' && text[pos] != '}' && text[pos] != ']' &&
               text[pos] != ' ' && text[pos] != '\n' && text[pos] != '\r' && text[pos] != '\t')
            ++pos;
        return pos > start;
    }
};

// The target, the arguments and the source of a forwarder.json. Other keys are skipped.
bool ParseForwarder(std::string_view text, std::string &target, std::vector<std::string> &args,
                    std::string *source = nullptr)
{
    Json json{text};
    if (!json.Eat('{'))
        return false;
    bool has_target = false;
    args.clear();
    if (source != nullptr)
        source->clear();
    if (json.Eat('}'))
        return false;
    for (;;)
    {
        std::string key;
        if (!json.String(key) || !json.Eat(':'))
            return false;
        if (key == "target")
        {
            if (!json.String(target))
                return false;
            has_target = true;
        }
        else if (key == "args")
        {
            if (!json.Eat('['))
                return false;
            if (!json.Eat(']'))
            {
                for (;;)
                {
                    std::string arg;
                    if (!json.String(arg))
                        return false;
                    args.push_back(std::move(arg));
                    if (json.Eat(']'))
                        break;
                    if (!json.Eat(','))
                        return false;
                }
            }
        }
        else if (key == "source" && source != nullptr)
        {
            if (!json.String(*source))
                return false;
        }
        else if (!json.Skip())
        {
            return false;
        }
        if (json.Eat('}'))
            break;
        if (!json.Eat(','))
            return false;
    }
    return has_target;
}

// The game a forwarder starts: the value after its first --rom, as the launcher reads it.
std::string RomOf(const std::vector<std::string> &args)
{
    for (std::size_t i = 0; i < args.size(); ++i)
    {
        if (args[i] == "--rom" && i + 1 < args.size())
            return args[i + 1];
        if (args[i].starts_with("--rom="))
            return args[i].substr(6);
    }
    return {};
}

bool ReadFile(const fs::path &path, std::string &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool WriteFile(const fs::path &path, std::string_view bytes)
{
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return !out.fail();
}

// The folder of this root whose forwarder starts that game, or an empty string.
std::string FolderFor(const std::string &root, std::string_view rom)
{
    std::error_code ec;
    for (const fs::directory_entry &entry : fs::directory_iterator(root, ec))
    {
        std::string json;
        std::error_code is_dir_ec;
        if (!entry.is_directory(is_dir_ec) || !ReadFile(entry.path() / "forwarder.json", json))
            continue;
        if (IsForwarderFor(json, rom))
            return entry.path().filename().string();
    }
    return {};
}

std::uint32_t Crc32(std::string_view bytes)
{
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> built{};
        for (std::uint32_t n = 0; n < 256; ++n)
        {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            built[n] = c;
        }
        return built;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const char c : bytes)
        crc = table[(crc ^ static_cast<unsigned char>(c)) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::uint32_t Adler32(std::string_view bytes)
{
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const char c : bytes)
    {
        a = (a + static_cast<unsigned char>(c)) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void PutBe32(std::string &out, std::uint32_t value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out += static_cast<char>((value >> shift) & 0xFF);
}

void Chunk(std::string &png, std::string_view type, std::string_view data)
{
    PutBe32(png, static_cast<std::uint32_t>(data.size()));
    const std::string body = std::string(type) + std::string(data);
    png += body;
    PutBe32(png, Crc32(body));
}

// zlib with stored (uncompressed) deflate blocks: no compressor is needed for one icon.
std::string ZlibStored(const std::string &raw)
{
    std::string out{'\x78', '\x01'};
    std::size_t pos = 0;
    do
    {
        const auto len = static_cast<std::uint16_t>(std::min<std::size_t>(65535, raw.size() - pos));
        const bool last = pos + len == raw.size();
        const auto nlen = static_cast<std::uint16_t>(~len);
        out += last ? '\x01' : '\x00';
        out += static_cast<char>(len & 0xFF);
        out += static_cast<char>(len >> 8);
        out += static_cast<char>(nlen & 0xFF);
        out += static_cast<char>(nlen >> 8);
        out.append(raw, pos, len);
        pos += len;
    } while (pos < raw.size());
    PutBe32(out, Adler32(raw));
    return out;
}

} // namespace

std::string ForwarderJson(std::string_view rom, std::string_view creator, std::string_view source)
{
    std::string json = "{\"format\":" + Quote(kFormat) + ",\"target\":" + Quote(kTarget) + ",\"args\":[\"--rom\"," +
                       Quote(rom) + "],\"creator\":" + Quote(creator);
    if (!source.empty())
        json += ",\"source\":" + Quote(source);
    json += '}';
    return json;
}

std::string ParamJson(std::string_view title_id, std::string_view name)
{
    const std::string_view concept_id = title_id.size() == 9 ? title_id.substr(4) : title_id;
    const std::string_view title_name = name.empty() ? std::string_view{"PS5 App"} : name;
    const std::string id{title_id};
    return "{\n  \"ageLevel\": {\n    \"default\": 0\n  },\n"
           "  \"applicationCategoryType\": 0,\n  \"applicationDrmType\": \"free\",\n"
           "  \"attribute\": 0,\n  \"attribute2\": 0,\n  \"attribute3\": 0,\n"
           "  \"conceptId\": " + Quote(concept_id) + ",\n  \"contentBadgeType\": 1,\n"
           "  \"contentId\": \"UP9000-" + id + "_00-PS5FORWARDER0000\",\n"
           "  \"contentVersion\": \"01.000.000\",\n  \"downloadDataSize\": 256,\n"
           "  \"gameIntent\": {\n    \"permittedIntents\": [\n      {\n"
           "        \"intentType\": \"launchActivity\"\n      }\n    ]\n  },\n"
           "  \"localizedParameters\": {\n    \"defaultLanguage\": \"en-US\",\n"
           "    \"en-US\": {\n      \"titleName\": " + Quote(title_name) + "\n    }\n  },\n"
           "  \"masterVersion\": \"01.00\",\n"
           "  \"pubtools\": {\n    \"creationDate\": \"2026-08-22 00:00:00\",\n"
           "    \"loudnessSnd0\": \"-28.00\",\n    \"toolVersion\": \"2.00\"\n  },\n"
           "  \"requiredSystemSoftwareVersion\": \"0x0000000000000000\",\n"
           "  \"sdkVersion\": \"0x0000000000000000\",\n  \"titleId\": " + Quote(title_id) + ",\n"
           "  \"versionFileUri\": \"\"\n}\n";
}

std::string FirstFreeTitleId(const std::vector<std::string> &taken)
{
    for (int number = kFirstTitleNumber; number <= kLastTitleNumber; ++number)
    {
        const std::string id = "PPSA" + std::to_string(number);
        if (std::find(taken.begin(), taken.end(), id) != taken.end())
            continue;
        if (std::find(std::begin(kReservedTitleIds), std::end(kReservedTitleIds), std::string_view{id}) !=
            std::end(kReservedTitleIds))
            continue;
        return id;
    }
    return {};
}

bool IsForwarderFor(std::string_view forwarder_json, std::string_view rom)
{
    std::string target;
    std::vector<std::string> args;
    if (!ParseForwarder(forwarder_json, target, args) || std::string_view{target} != kTarget)
        return false;
    const std::string key = KeyOf(rom);
    return !key.empty() && key == KeyOf(RomOf(args));
}

std::string PlaceholderPng()
{
    constexpr int width = 64;
    constexpr int height = 64;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const std::size_t at = 4 * (static_cast<std::size_t>(y) * width + x);
            const bool band = x + y > 52 && x + y < 76;
            rgba[at] = band ? 240 : 40;
            rgba[at + 1] = band ? 240 : 44;
            rgba[at + 2] = band ? 240 : 60;
            rgba[at + 3] = 255;
        }
    }
    return ScaleToPng512(rgba.data(), width, height);
}

std::string ScaleToPng512(const std::uint8_t *rgba, int width, int height)
{
    if (rgba == nullptr || width <= 0 || height <= 0)
        return {};
    constexpr int size = 512;
    std::string raw;
    raw.reserve(static_cast<std::size_t>(size) * (1 + 3 * size));
    for (int y = 0; y < size; ++y)
    {
        raw += '\0';
        const int y0 = y * height / size;
        const int y1 = std::max(y0 + 1, (y + 1) * height / size);
        for (int x = 0; x < size; ++x)
        {
            const int x0 = x * width / size;
            const int x1 = std::max(x0 + 1, (x + 1) * width / size);
            std::uint64_t sum[3] = {0, 0, 0};
            std::uint64_t count = 0;
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx)
                {
                    const std::uint8_t *pixel = rgba + 4 * (static_cast<std::size_t>(sy) * width + sx);
                    for (int k = 0; k < 3; ++k)
                        sum[k] += pixel[k];
                    ++count;
                }
            for (int k = 0; k < 3; ++k)
                raw += static_cast<char>(sum[k] / count);
        }
    }

    std::string png{"\x89PNG\r\n\x1a\n", 8};
    std::string ihdr;
    PutBe32(ihdr, size);
    PutBe32(ihdr, size);
    ihdr += std::string{'\x08', '\x02', '\x00', '\x00', '\x00'};
    Chunk(png, "IHDR", ihdr);
    Chunk(png, "IDAT", ZlibStored(raw));
    Chunk(png, "IEND", "");
    return png;
}

std::string CoverPng(const std::string &tga_path)
{
    std::string tga;
    if (!ReadFile(tga_path, tga) || tga.size() < 18)
        return {};
    const auto at = [&](std::size_t i) { return static_cast<unsigned char>(tga[i]); };
    const std::size_t pixels = 18 + at(0);
    const int width = at(12) | (at(13) << 8);
    const int height = at(14) | (at(15) << 8);
    if (at(2) != 2 || at(16) != 32 || width <= 0 || height <= 0)
        return {};
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if (tga.size() < pixels + count * 4)
        return {};

    const bool top_left = (at(17) & 0x20) != 0;
    std::vector<std::uint8_t> rgba(count * 4);
    for (int y = 0; y < height; ++y)
    {
        const int source_row = top_left ? y : height - 1 - y;
        for (int x = 0; x < width; ++x)
        {
            const std::size_t from = pixels + 4 * (static_cast<std::size_t>(source_row) * width + x);
            const std::size_t to = 4 * (static_cast<std::size_t>(y) * width + x);
            rgba[to] = at(from + 2);
            rgba[to + 1] = at(from + 1);
            rgba[to + 2] = at(from);
            rgba[to + 3] = at(from + 3);
        }
    }
    return ScaleToPng512(rgba.data(), width, height);
}

std::string Create(const std::string &root, const std::string &template_dir, std::string_view rom,
                   std::string_view name, std::string_view creator, std::string_view png,
                   std::string_view source)
{
    const std::string key = KeyOf(rom);
    if (key.empty())
        return {};
    if (std::string existing = FolderFor(root, key); !existing.empty())
    {
        // A tile from an earlier version may still hold the absolute path or no source tag: rewrite
        // its forwarder.json with the stable key and the source, keeping its title ID.
        (void)WriteFile(fs::path{root} / existing / "forwarder.json", ForwarderJson(key, creator, source));
        return existing;
    }
    if (png.empty())
        return {};

    std::error_code ec;
    fs::create_directories(root, ec);
    std::vector<std::string> taken;
    for (const fs::directory_entry &entry : fs::directory_iterator(root, ec))
        taken.push_back(entry.path().filename().string());
    const std::string id = FirstFreeTitleId(taken);
    if (id.empty())
        return {};

    const fs::path stage = fs::path{root} / ("." + id + ".partial");
    const fs::path final_path = fs::path{root} / id;
    fs::remove_all(stage, ec);
    const auto abandon = [&] {
        fs::remove_all(stage, ec);
        return std::string{};
    };
    fs::create_directories(stage / "sce_module", ec);
    fs::create_directories(stage / "sce_sys", ec);
    fs::copy_file(fs::path{template_dir} / "eboot.bin", stage / "eboot.bin", fs::copy_options::overwrite_existing, ec);
    if (ec)
        return abandon();
    fs::copy_file(fs::path{template_dir} / "sce_module" / "libc.prx", stage / "sce_module" / "libc.prx",
                  fs::copy_options::overwrite_existing, ec);
    if (ec)
        return abandon();
    if (!WriteFile(stage / "forwarder.json", ForwarderJson(key, creator, source)) ||
        !WriteFile(stage / "sce_sys" / "param.json", ParamJson(id, name)) ||
        !WriteFile(stage / "sce_sys" / "icon0.png", png))
        return abandon();

    fs::rename(stage, final_path, ec);
    if (ec)
        return abandon();
    return id;
}

bool Exists(const std::string &root, std::string_view rom)
{
    return !FolderFor(root, rom).empty();
}

bool Registered(const std::string &root, std::string_view rom, const std::string &apps_root)
{
    // Any folder of the game that the console registered is enough: a stale folder and a live
    // one can share a ROM.
    std::error_code ec;
    for (const fs::directory_entry &entry : fs::directory_iterator(root, ec))
    {
        std::string json;
        std::error_code is_dir_ec;
        if (!entry.is_directory(is_dir_ec) || !ReadFile(entry.path() / "forwarder.json", json) ||
            !IsForwarderFor(json, rom))
            continue;
        std::error_code apps_ec;
        if (!fs::is_directory(apps_root, apps_ec))
            return true; // the sandbox hides apps_root: the folder alone decides
        std::error_code exists_ec;
        const bool registered = fs::exists(fs::path{apps_root} / entry.path().filename(), exists_ec);
        if (exists_ec || registered)
            return true; // an unreadable answer counts as registered, never as a regression
    }
    return false;
}

int Remove(const std::string &root, std::string_view rom)
{
    int removed = 0;
    std::error_code ec;
    for (const fs::directory_entry &entry : fs::directory_iterator(root, ec))
    {
        std::string json;
        std::error_code is_dir_ec;
        if (!entry.is_directory(is_dir_ec) || !ReadFile(entry.path() / "forwarder.json", json) ||
            !IsForwarderFor(json, rom))
            continue;
        std::error_code remove_ec;
        fs::remove_all(entry.path(), remove_ec);
        if (!remove_ec)
            ++removed;
    }
    return removed;
}

int SweepOrphans(const std::string &root, const std::vector<std::string> &live_roms,
                 const std::function<void(const std::string &)> &log, bool complete)
{
    if (!complete || live_roms.empty())
        return 0;
    std::vector<std::string> live_keys;
    live_keys.reserve(live_roms.size());
    for (const std::string &live : live_roms)
    {
        std::string key = KeyOf(live);
        if (!key.empty())
            live_keys.push_back(std::move(key));
    }
    if (live_keys.empty())
        return 0;
    int removed = 0;
    std::error_code ec;
    for (const fs::directory_entry &entry : fs::directory_iterator(root, ec))
    {
        std::string json;
        std::error_code is_dir_ec;
        if (!entry.is_directory(is_dir_ec) || !ReadFile(entry.path() / "forwarder.json", json))
            continue;
        std::string target;
        std::string source;
        std::vector<std::string> args;
        if (!ParseForwarder(json, target, args, &source) || std::string_view{target} != kTarget)
            continue;
        // A game on USB, NFS or NTFS is not in every scan: its tile stays until the user removes it.
        const std::string rom = RomOf(args);
        if (!source.empty() || rom.starts_with("/mnt/usb") || rom.starts_with("/nfs/") ||
            rom.starts_with("/ntfs/"))
            continue;
        const std::string key = KeyOf(rom);
        if (key.empty() || std::find(live_keys.begin(), live_keys.end(), key) != live_keys.end())
            continue;
        std::error_code remove_ec;
        fs::remove_all(entry.path(), remove_ec);
        if (remove_ec)
            continue;
        ++removed;
        log("Home screen shortcut removed: " + entry.path().filename().string() + " (game " + rom + " is gone)");
    }
    return removed;
}

} // namespace Eden::Forwarder
