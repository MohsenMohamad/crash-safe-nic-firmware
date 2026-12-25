#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv);
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

bool run_file(const char* path) {
    std::ifstream stream{path, std::ios::binary};
    const std::string text{std::istreambuf_iterator<char>{stream}, {}};
    if (!stream) {
        std::cout << "cannot read " << path << '\n';
        return false;
    }
    const std::vector<std::uint8_t> data{text.begin(), text.end()};
    LLVMFuzzerTestOneInput(data.data(), data.size());
    return true;
}

}  // namespace

/// Runs the inputs in the files that are named, for builds without libFuzzer. With it, its
/// own `main` does the same.
int main(int argc, char** argv) {
    LLVMFuzzerInitialize(&argc, &argv);
    const std::span words{argv, static_cast<std::size_t>(argc)};
    try {
        bool all = words.size() > 1;
        for (const char* path : words.subspan(1)) {
            all = run_file(path) && all;
        }
        return all ? 0 : 2;
    } catch (const std::exception& error) {
        std::cout << error.what() << '\n';
        return 2;
    }
}
