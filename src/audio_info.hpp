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

// Sampling rate in Hz, read from the file headers without decoding the audio.
// The format is detected from the content, so a wrong extension is harmless.
std::optional<uint32_t> readSampleRate(const std::filesystem::path& file);

struct CsvRow {
    std::string name; // UTF-8
    std::optional<uint32_t> sampleRate;
};

// UTF-8 CSV with BOM (so Excel shows accents correctly) and CRLF line endings.
std::string toCsv(const std::vector<CsvRow>& rows, char separator);
