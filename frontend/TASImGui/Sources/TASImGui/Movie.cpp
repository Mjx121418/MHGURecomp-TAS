#include "Movie.h"

#include <SDL3/SDL.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string_view>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace tas {
namespace {
constexpr uint32_t save_limit = 16u << 20;
constexpr uint32_t boot_header = 32;
constexpr uint32_t input_header = 16;
constexpr uint32_t packet_size = 24;
constexpr uint32_t key_offset = 0x14;
constexpr uint32_t key_size = 4;

uint64_t read_le(const uint8_t *bytes, unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; i++) value |= uint64_t(bytes[i]) << (8 * i);
    return value;
}

void append_le(Bytes &bytes, uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; i++) bytes.push_back(uint8_t(value >> (8 * i)));
}

bool magic(const uint8_t *bytes, const char *value) { return std::memcmp(bytes, value, 8) == 0; }

void read_exact(std::istream &stream, void *bytes, size_t count) {
    if (count && !stream.read(static_cast<char *>(bytes), static_cast<std::streamsize>(count)))
        throw std::runtime_error("Could not read the movie or state file.");
}

void write_exact(std::ostream &stream, const Bytes &bytes) {
    if (!bytes.empty()) stream.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
}

void write_bytes(const fs::path &path, const Bytes &bytes) {
    std::ofstream file(path, std::ios::binary);
    write_exact(file, bytes);
    file.close();
    if (!file) throw std::runtime_error("Could not write " + path.filename().u8string() + ".");
}

uint32_t input_intervals(const uint8_t *header, uint64_t size) {
    const uint32_t count = uint32_t(read_le(header + 8, 4));
    const uint32_t events = uint32_t(read_le(header + 12, 4));
    const bool controller_only = magic(header, "MHGUTAS1") && events == 0;
    const bool keyboard = magic(header, "MHGUINP2") && events >= 16 && size <= movie_limit;
    if ((!controller_only && !keyboard) || !count || size != input_header + uint64_t(count) * packet_size + events)
        throw std::runtime_error("Invalid movie input header or section lengths.");
    return count;
}

size_t boot_limit() { return boot_header + compressBound(2 * save_limit); }

struct MovieInfo {
    uint32_t intervals, boot_size, input_size;
};

MovieInfo inspect(std::ifstream &file) {
    file.seekg(0, std::ios::end);
    const std::streamoff end = file.tellg();
    if (end < input_header) throw std::runtime_error("Incomplete movie input header.");
    const uint64_t size = uint64_t(end);
    file.seekg(0);
    std::array<uint8_t, input_header> header;
    read_exact(file, header.data(), header.size());
    if (!magic(header.data(), "MHGUTAS2"))
        throw std::runtime_error("Replay requires an MHGUTAS2 movie with an embedded starting save and time.");

    const uint32_t boot_size = uint32_t(read_le(header.data() + 8, 4));
    const uint32_t input_size = uint32_t(read_le(header.data() + 12, 4));
    if (boot_size < boot_header || boot_size > boot_limit() || input_size < input_header ||
        input_size > movie_limit || size != uint64_t(input_header) + boot_size + input_size)
        throw std::runtime_error("Invalid MHGUTAS2 section lengths.");
    file.seekg(input_header + boot_size);
    read_exact(file, header.data(), header.size());
    return {input_intervals(header.data(), input_size), boot_size, input_size};
}

std::ifstream open_movie(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file || !fs::is_regular_file(path)) throw std::runtime_error("Choose an input movie file.");
    return file;
}

BootData decode_boot(const Bytes &bytes) {
    constexpr auto invalid = "Invalid starting save data in the TAS movie or state.";
    if (bytes.size() < boot_header || bytes.size() > boot_limit() || !magic(bytes.data(), "MHGUINI1"))
        throw std::runtime_error(invalid);
    const uint64_t epoch = read_le(bytes.data() + 8, 8);
    const auto system = size_t(read_le(bytes.data() + 16, 4));
    const auto backup = size_t(read_le(bytes.data() + 20, 4));
    const uint64_t flags = read_le(bytes.data() + 24, 4);
    const bool separate = flags == 0 && read_le(bytes.data() + 28, 4) == 0;
    const bool shared = flags == 1 && system >= 0x24 && system == backup;
    if (epoch > max_epoch || system > save_limit || backup > save_limit || (!separate && !shared))
        throw std::runtime_error(invalid);

    Bytes plain(shared ? system : system + backup);
    uLong packed_size = uLong(bytes.size() - boot_header);
    uLong plain_size = uLong(plain.size());
    if (plain.empty()) {
        if (packed_size) throw std::runtime_error(invalid);
        return {epoch, {}, {}};
    }
    if (uncompress2(plain.data(), &plain_size, bytes.data() + boot_header, &packed_size) != Z_OK ||
        plain_size != plain.size() || packed_size != bytes.size() - boot_header)
        throw std::runtime_error(invalid);

    BootData boot{epoch, Bytes(plain.begin(), plain.begin() + system), {}};
    if (shared) {
        boot.backup = std::move(plain);
        std::copy_n(bytes.data() + 28, key_size, boot.backup.begin() + key_offset);
    } else boot.backup.assign(plain.begin() + system, plain.end());
    return boot;
}

Bytes encode_boot(const BootData &boot) {
    const Bytes &system = boot.system;
    const Bytes &backup = boot.backup;
    const bool shared = system.size() >= 0x24 && system.size() == backup.size() &&
        std::equal(system.begin(), system.begin() + key_offset, backup.begin()) &&
        std::equal(system.begin() + key_offset + key_size, system.end(), backup.begin() + key_offset + key_size);

    Bytes data{'M', 'H', 'G', 'U', 'I', 'N', 'I', '1'};
    append_le(data, boot.epoch, 8);
    append_le(data, system.size(), 4);
    append_le(data, backup.size(), 4);
    append_le(data, shared, 4);
    append_le(data, shared ? read_le(backup.data() + key_offset, key_size) : 0, key_size);

    Bytes separate;
    const Bytes *plain = &system;
    if (!shared && !backup.empty()) {
        separate = system;
        separate.insert(separate.end(), backup.begin(), backup.end());
        plain = &separate;
    }
    if (!plain->empty()) {
        uLong size = compressBound(uLong(plain->size()));
        data.resize(boot_header + size);
        if (compress2(data.data() + boot_header, &size, plain->data(), uLong(plain->size()), Z_DEFAULT_COMPRESSION) != Z_OK)
            throw std::runtime_error("Could not compress the starting save.");
        data.resize(boot_header + size);
    }
    return data;
}

Bytes read_bounded(const fs::path &path, uint64_t limit) {
    if (!fs::is_regular_file(path)) throw std::runtime_error("Choose a file named " + path.filename().u8string() + ".");
    const auto size = fs::file_size(path);
    if (!size || size > limit) throw std::runtime_error(path.filename().u8string() + " has an invalid file size.");
    std::ifstream file(path, std::ios::binary);
    Bytes bytes(static_cast<size_t>(size));
    read_exact(file, bytes.data(), bytes.size());
    if (file.peek() != EOF) throw std::runtime_error(path.filename().u8string() + " changed while it was being read.");
    return bytes;
}

std::string_view trim(std::string_view text) {
    constexpr auto spaces = " \t\r\n";
    auto first = text.find_first_not_of(spaces);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}
}

std::string random_token() {
    constexpr char digits[] = "0123456789abcdef";
    std::random_device random;
    std::string token;
    for (int word = 0; word < 4; word++) {
        const uint32_t bits = random();
        for (unsigned shift = 0; shift < 32; shift += 4) token += digits[(bits >> shift) & 15];
    }
    return token;
}

TemporaryDirectory::TemporaryDirectory(const fs::path &parent) {
    for (int attempt = 0; attempt < 8; attempt++) {
        path_ = parent / (".MHGUTAS-" + random_token());
#ifdef _WIN32
        if (fs::create_directory(path_)) return;
#else
        if (mkdir(path_.c_str(), 0700) == 0) return;
        if (errno != EEXIST) break;
#endif
    }
    throw std::runtime_error("Could not create a working directory in " + parent.u8string() + ".");
}

TemporaryDirectory::~TemporaryDirectory() {
    std::error_code error;
    fs::remove_all(path_, error);
}

fs::path absolute_path(const std::string &text) {
    if (text.empty()) return {};
    auto path = fs::u8path(text);
    if (text.compare(0, 2, "~/") == 0) {
        const char *home = SDL_getenv("HOME");
#ifdef _WIN32
        if (!home) home = SDL_getenv("USERPROFILE");
#endif
        if (home) path = fs::u8path(home) / fs::u8path(text.substr(2));
    }
    return fs::absolute(path).lexically_normal();
}

uint64_t parse_epoch(const std::string &text) {
    const auto value = trim(text);
    if (value.empty()) return default_epoch;
    uint64_t seconds = 0;
    const auto number = std::from_chars(value.data(), value.data() + value.size(), seconds);
    if (number.ec == std::errc() && number.ptr == value.data() + value.size() && seconds <= max_epoch) return seconds;

    SDL_DateTime date{};
    const std::string iso(value);
    int end = 0;
    if (iso.size() == 20 && std::sscanf(iso.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ%n", &date.year, &date.month, &date.day,
                    &date.hour, &date.minute, &date.second, &end) == 6 && end == int(iso.size()) &&
        date.year >= 1970 && date.month >= 1 && date.month <= 12 && date.day >= 1 &&
        date.day <= SDL_GetDaysInMonth(date.year, date.month) && date.hour >= 0 && date.hour < 24 &&
        date.minute >= 0 && date.minute < 60 && date.second >= 0 && date.second < 60) {
        SDL_Time ticks;
        if (SDL_DateTimeToTime(&date, &ticks) && ticks >= 0) return uint64_t(SDL_NS_TO_SECONDS(ticks));
    }
    throw std::runtime_error("Enter an initial UTC time such as 2000-01-01T00:00:00Z or nonnegative Unix seconds.");
}

std::optional<uint32_t> parse_frames(const std::string &text) {
    const auto value = trim(text);
    if (value.empty()) return {};
    uint32_t frames;
    auto number = std::from_chars(value.data(), value.data() + value.size(), frames);
    if (number.ec != std::errc() || number.ptr != value.data() + value.size())
        throw std::runtime_error("Enter a nonnegative frame count.");
    return frames;
}

uint32_t movie_interval_count(const fs::path &path) {
    auto file = open_movie(path);
    return inspect(file).intervals;
}

Replay prepare_replay(const fs::path &path, const fs::path &work) {
    auto file = open_movie(path);
    const auto info = inspect(file);
    file.seekg(input_header);
    Bytes encoded(info.boot_size), input(info.input_size);
    read_exact(file, encoded.data(), encoded.size());
    read_exact(file, input.data(), input.size());
    if (file.peek() != EOF || input_intervals(input.data(), input.size()) != info.intervals)
        throw std::runtime_error("The movie changed while it was being read.");
    auto boot = decode_boot(encoded);
    const auto extracted = work / "input-script.bin";
    write_bytes(extracted, input);
    return {extracted, std::move(boot), info.intervals};
}

void export_movie(const fs::path &path, const Bytes &input, const BootData &boot) {
    if (input.size() < input_header || input.size() > movie_limit) throw std::runtime_error("Invalid exported input size.");
    input_intervals(input.data(), input.size());
    const auto encoded = encode_boot(boot);
    Bytes header{'M', 'H', 'G', 'U', 'T', 'A', 'S', '2'};
    append_le(header, encoded.size(), 4);
    append_le(header, input.size(), 4);
    TemporaryDirectory staging(path.parent_path());
    const auto pending = staging.path() / "movie.bin";
    std::ofstream file(pending, std::ios::binary);
    write_exact(file, header);
    write_exact(file, encoded);
    write_exact(file, input);
    file.close();
    if (!file) throw std::runtime_error("Could not write the movie.");
    fs::rename(pending, path);
}

BootData read_starting_save(const fs::path &path, uint64_t epoch) {
    if (path.empty()) return {epoch, {}, {}};
    fs::path slot = path;
    if (slot.filename() == "system" || slot.filename() == "system_backup") slot = slot.parent_path();
    if (fs::exists(slot / "save_0" / "system")) slot /= "save_0";
    auto system = read_bounded(slot / "system", save_limit);
    Bytes backup;
    if (fs::exists(slot / "system_backup")) backup = read_bounded(slot / "system_backup", save_limit);
    return {epoch, std::move(system), std::move(backup)};
}

void write_starting_save(const fs::path &root, const BootData &boot) {
    const auto slot = root / "save_0";
    fs::create_directories(slot);
    if (!boot.system.empty()) write_bytes(slot / "system", boot.system);
    if (!boot.backup.empty()) write_bytes(slot / "system_backup", boot.backup);
}

std::optional<BootData> read_state_boot(const fs::path &folder) {
    if (!fs::is_directory(folder / "save" / "save_0") || !fs::is_regular_file(folder / "checkpoint.state"))
        throw std::runtime_error("Choose a native TAS state folder.");
    std::ifstream checkpoint(folder / "checkpoint.state", std::ios::binary);
    uint8_t header[8];
    read_exact(checkpoint, header, sizeof header);
    if (!magic(header, "MHGUSTA\x02")) throw std::runtime_error("This folder does not contain a native TAS Studio state.");
    const auto start = folder / "movie-start.bin";
    if (!fs::exists(start)) return {};
    return decode_boot(read_bounded(start, boot_limit()));
}

void write_state_boot(const fs::path &folder, const BootData &boot) {
    write_bytes(folder / "movie-start.bin", encode_boot(boot));
}
}
