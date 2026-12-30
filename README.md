# Audio Analyzer

Windows app that shows the sampling rate, bit depth and bitrate of every audio file in a folder and exports the result to CSV.
It is a single C++ (Win32) `.exe` with no installer and no dependencies.

## Usage

1. Open `AudioAnalyzer.exe` (from WSL: `./build/AudioAnalyzer.exe`).
2. Pick the folder with **Browse…** or paste its path. WSL paths (`/home/...`) work if the `.exe` is stored inside WSL.
3. Click **Run** and, optionally, **Export CSV…**.

Only files directly inside the folder are analyzed; subfolders are ignored.

Formats: MP3/MP2, FLAC, WAV, AIFF, M4A/M4B (AAC, ALAC), AAC, OGG, Opus, Speex, WMA, APE, WavPack, DSF, CAF, MKA and WebM.

## Reading the results

- **Bit depth** only exists in uncompressed or lossless audio (WAV, AIFF, FLAC, ALAC...). Lossy formats such as MP3, AAC
  and Opus do not store samples with a fixed depth, so they show `N/A (lossy)` (`lossy` in the CSV).
- **Bitrate** is the average of the audio itself, without tags or cover images. For lossy files it is the best hint of
  quality among the three columns, but only between files of the same format: AAC and Opus sound better than MP3 at the
  same bitrate. It shows `Unknown` when the file does not hold enough information, which can happen with fragmented M4A.
- The app reads only the file structure, without decoding the audio. It shows what the file **declares** and does not detect
  audio converted from a lower quality source, such as an MP3 saved as 24-bit FLAC. That requires looking at the
  spectrum, as Spek does.
- Opus always shows 48000 Hz, the rate at which the format is decoded.
- For raw `.aac` files with HE-AAC the sampling rate may be half the real one, because the header only holds the base rate.
- The CSV uses the Windows list separator (`;` or `,`) so that Excel opens it already split into columns.

## Requirements

| To | You need |
|---|---|
| Run the app | 64-bit Windows 10 (version 1703) or later. Nothing to install. |
| Build | Ubuntu or WSL with CMake 3.16+, Make and MinGW-w64 (GCC with C++17) |
| Run the tests | Linux or WSL with CMake, Make, `g++` and `ffmpeg` |

To install everything on Ubuntu/WSL:

```sh
sudo apt update
sudo apt install cmake make g++-mingw-w64-x86-64-posix g++ ffmpeg
```

## Build

From the project root:

```sh
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake
cmake --build build
```

The executable is `build/AudioAnalyzer.exe`. It can be copied on its own to any Windows folder.

## Tests

The tests run on Linux, so they use a separate build folder:

```sh
cmake -S . -B build-tests
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

They generate audio with `ffmpeg` in several formats, rates, bit depths and bitrates and check the detected values. The interface is
not covered.
