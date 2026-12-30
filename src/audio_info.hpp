#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// True if the file extension is one of the supported audio formats.
bool hasAudioExtension(const std::filesystem::path& file);

// Audio files directly inside `folder` (not recursive), in directory order.
std::vector<std::filesystem::path> listAudioFiles(const std::filesystem::path& folder);

enum class SampleKind {
    Integer,
    Float,
    Lossy,   // MP3, AAC, Opus...: samples are not stored, so there is no bit depth
    Unknown, // the bit depth could not be determined
};

struct AudioInfo {
    uint32_t sampleRate; // Hz
    SampleKind kind;
    uint32_t bitDepth; // only meaningful for Integer and Float
    uint32_t bitrate = 0; // average of the audio stream in bits per second, 0 if unknown
};

// Sampling rate, bit depth and bitrate, read from the file structure without decoding the audio.
// The format is detected from the content, so a wrong extension is harmless.
std::optional<AudioInfo> readAudioInfo(const std::filesystem::path& file);

// Bits per second to kbps, rounded.
uint32_t toKbps(uint32_t bitrate);

// "16", "32 float", "lossy", or empty if unknown.
std::string bitDepthText(const AudioInfo& info);

struct CsvRow {
    std::string name; // UTF-8
    std::optional<AudioInfo> info;
};

// UTF-8 CSV with BOM (so Excel shows accents correctly) and CRLF line endings.
std::string toCsv(const std::vector<CsvRow>& rows, char separator);
