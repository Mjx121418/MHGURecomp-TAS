#include "Movie.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace tas;

Bytes read_bytes(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Could not open the test movie input.");
    return Bytes(std::istreambuf_iterator<char>(file), {});
}

void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

void round_trip(const fs::path &work, const Bytes &input, const BootData &boot, uint8_t expected_flag) {
    const auto path = work / "round-trip.bin";
    export_movie(path, input, boot);
    check(movie_interval_count(path) == 1, "The movie interval count changed.");
    const auto bytes = read_bytes(path);
    check(bytes.at(16 + 24) == expected_flag, "Incorrect TAS2 compression flag.");
    auto replay = prepare_replay(path, work);
    check(replay.intervals == 1 && read_bytes(replay.input) == input, "The input stream changed.");
    check(replay.boot.epoch == boot.epoch && replay.boot.system == boot.system &&
          replay.boot.backup == boot.backup, "The embedded starting save changed.");
    fs::remove(path);
}

void expect_invalid_movie(const fs::path &path) {
    try {
        movie_interval_count(path);
    } catch (const std::runtime_error &) {
        return;
    }
    throw std::runtime_error("Accepted an invalid movie " + path.filename().u8string() + ".");
}
}

int main() {
    try {
        TemporaryDirectory work(fs::temp_directory_path());
        Bytes controller{'M', 'H', 'G', 'U', 'T', 'A', 'S', '1', 1, 0, 0, 0, 0, 0, 0, 0};
        controller.resize(40);
        controller[16] = 1;
        round_trip(work.path(), controller, {}, 0);
        round_trip(work.path(), controller, {123, {1, 2, 3}, {4, 5}}, 0);

        const auto raw = work.path() / "input-only.bin";
        std::ofstream(raw, std::ios::binary).write(reinterpret_cast<const char *>(controller.data()), controller.size());
        expect_invalid_movie(raw);

        BootData shared{1700000000, Bytes(0x30, 5), Bytes(0x30, 5)};
        shared.backup[0x14] = 7;
        Bytes keyboard{'M', 'H', 'G', 'U', 'I', 'N', 'P', '2', 1, 0, 0, 0, 16, 0, 0, 0};
        keyboard.insert(keyboard.end(), controller.begin() + 16, controller.end());
        // Interval 0, poll 1, cancel action, zero bytes of text.
        keyboard.insert(keyboard.end(), {0, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0});
        round_trip(work.path(), keyboard, shared, 1);

        const auto damaged = work.path() / "damaged.bin";
        export_movie(damaged, controller, shared);
        std::ofstream(damaged, std::ios::binary | std::ios::app).put('\0');
        expect_invalid_movie(damaged);
        check(parse_epoch("2000-01-01T00:00:00Z") == default_epoch, "UTC date parsing changed.");
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
