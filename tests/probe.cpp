// Prints "<rate or ?>\t<path>" for each argument. Used by run.sh.
#include "audio_info.hpp"

#include <cstdio>

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const auto rate = readSampleRate(argv[i]);
        std::printf("%s\t%s\n", rate ? std::to_string(*rate).c_str() : "?", argv[i]);
    }
}
