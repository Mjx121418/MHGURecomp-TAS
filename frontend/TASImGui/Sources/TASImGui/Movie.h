#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tas {
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

constexpr uint64_t default_epoch = 946684800;
constexpr uint64_t max_epoch = INT64_MAX - (UINT64_MAX - 1) / 19200000;
constexpr uint32_t movie_limit = 64u << 20;

struct BootData {
    uint64_t epoch = default_epoch;
    Bytes system, backup;
};

struct Replay {
    fs::path input;
    BootData boot;
    uint32_t intervals;
};

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const fs::path &parent);
    ~TemporaryDirectory();
    TemporaryDirectory(const TemporaryDirectory &) = delete;
    TemporaryDirectory &operator=(const TemporaryDirectory &) = delete;
    const fs::path &path() const { return path_; }

private:
    fs::path path_;
};

std::string random_token();
fs::path absolute_path(const std::string &text);
uint64_t parse_epoch(const std::string &text);
std::optional<uint32_t> parse_frames(const std::string &text);
uint32_t movie_interval_count(const fs::path &path);
Replay prepare_replay(const fs::path &path, const fs::path &work);
void export_movie(const fs::path &path, const Bytes &input, const BootData &boot);
BootData read_starting_save(const fs::path &path, uint64_t epoch);
void write_starting_save(const fs::path &root, const BootData &boot);
std::optional<BootData> read_state_boot(const fs::path &folder);
void write_state_boot(const fs::path &folder, const BootData &boot);
}
