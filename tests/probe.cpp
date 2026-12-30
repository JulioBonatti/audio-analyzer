// Prints "<rate>/<bit depth>\t<kbps>\t<path>" ("?" if not recognized) for each argument. Used by run.sh.
#include "audio_info.hpp"

#include <cstdio>

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const auto info = readAudioInfo(argv[i]);
        const std::string text = info ? std::to_string(info->sampleRate) + "/" + bitDepthText(*info) : "?";
        std::printf("%s\t%u\t%s\n", text.c_str(), info ? toKbps(info->bitrate) : 0u, argv[i]);
    }
}
