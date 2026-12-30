// Run each corpus file one time through the fuzz target, with no libFuzzer
// (docs/DESIGN.md §5.3). Each build runs it as a ctest, so that each saved
// input stays a regression test. The arguments are files or directories.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size);

namespace {

void write_error(const std::string& what) {
    const std::string message = "fuzz_corpus_replay: " + what + '\n';
    static_cast<void>(std::fwrite(message.data(), 1, message.size(), stderr));
}

// The bytes of the file, or nothing if the file does not open.
std::optional<std::vector<std::uint8_t>> read_bytes(
    const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>()};
}

// The files of each argument, in name order, so that each run is the same.
// Return nothing if an argument is not a file or a directory: a wrong path
// must not give a test that passes and runs no file.
std::optional<std::vector<std::filesystem::path>> files_of(
    std::span<char*> args) {
    std::vector<std::filesystem::path> files;
    for (const char* arg : args) {
        const std::filesystem::path path{arg};
        if (std::filesystem::is_directory(path)) {
            for (const auto& entry :
                 std::filesystem::directory_iterator(path)) {
                if (entry.is_regular_file()) {
                    files.push_back(entry.path());
                }
            }
        } else if (std::filesystem::is_regular_file(path)) {
            files.push_back(path);
        } else {
            write_error(path.string() + " is not a file or a directory");
            return std::nullopt;
        }
    }
    std::ranges::sort(files);
    return files;
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> args{argv, static_cast<std::size_t>(argc)};
    const auto files = files_of(args.subspan(1));
    if (!files) {
        return 1;
    }
    if (files->empty()) {
        write_error("no files");
        return 1;
    }
    for (const auto& file : *files) {
        const auto bytes = read_bytes(file);
        if (!bytes) {
            write_error("cannot read " + file.string());
            return 1;
        }
        static_cast<void>(LLVMFuzzerTestOneInput(bytes->data(), bytes->size()));
    }
    const std::string done =
        "fuzz_corpus_replay: " + std::to_string(files->size()) + " files\n";
    static_cast<void>(std::fwrite(done.data(), 1, done.size(), stdout));
    return 0;
}
