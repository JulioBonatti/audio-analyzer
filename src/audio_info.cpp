#include "audio_info.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string_view>

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;
using Rate = std::optional<uint32_t>;

constexpr uint32_t kOpusRate = 48000; // Opus always decodes at 48 kHz.

uint64_t be(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 8 | p[i];
    return v;
}

uint64_t le(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = n; i-- > 0;) v = v << 8 | p[i];
    return v;
}

bool is(const uint8_t* p, std::string_view tag) {
    return std::memcmp(p, tag.data(), tag.size()) == 0;
}

using Info = std::optional<AudioInfo>;

Info lossy(Rate rate) {
    if (!rate) return std::nullopt;
    return AudioInfo{*rate, SampleKind::Lossy, 0};
}

// Uncompressed or losslessly compressed audio. An implausible depth is reported as unknown.
Info lossless(Rate rate, uint64_t bits, bool isFloat = false) {
    if (!rate) return std::nullopt;
    if (bits == 0 || bits > 64) return AudioInfo{*rate, SampleKind::Unknown, 0};
    return AudioInfo{*rate, isFloat ? SampleKind::Float : SampleKind::Integer, static_cast<uint32_t>(bits)};
}

// Sets the average bitrate of `samples` samples per channel stored in `bytes` bytes.
Info withBitrate(Info info, double bytes, double samples) {
    if (!info || !(bytes > 0 && samples > 0)) return info;
    const double bitrate = bytes * 8 * info->sampleRate / samples;
    if (bitrate >= 100 && bitrate < 2e9) info->bitrate = static_cast<uint32_t>(std::lround(bitrate));
    return info;
}

Info unknownDepth(Rate rate) { return lossless(rate, 0); }

Rate fromInt(uint64_t v) {
    if (v == 0 || v > 100'000'000) return std::nullopt;
    return static_cast<uint32_t>(v);
}

Rate fromDouble(double v) {
    if (!(v >= 1 && v <= 1e8)) return std::nullopt; // also rejects NaN
    return static_cast<uint32_t>(std::lround(v));
}

double beFloat(const uint8_t* p, int n) {
    if (n == 4) {
        const auto bits = static_cast<uint32_t>(be(p, 4));
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    if (n == 8) {
        const uint64_t bits = be(p, 8);
        double d;
        std::memcpy(&d, &bits, 8);
        return d;
    }
    return 0;
}

// The 4 bytes of a FLAC STREAMINFO block holding rate (20 bits), channels (3) and depth (5).
Info fromFlac(const uint8_t* p) {
    const uint64_t v = be(p, 4);
    return lossless(fromInt(v >> 12), (v >> 4 & 0x1F) + 1);
}

// Format tags shared by WAV and ASF (WAVEFORMATEX).
Info fromWaveFormat(uint64_t tag, Rate rate, uint64_t bits) {
    switch (tag) {
    case 0x0001: // PCM
    case 0x0163: // WMA Lossless
        return lossless(rate, bits);
    case 0x0003: return lossless(rate, bits, true); // IEEE float
    case 0x0002: // ADPCM
    case 0x0006: // A-law
    case 0x0007: // mu-law
    case 0x000A: // WMA Voice
    case 0x0011: // IMA ADPCM
    case 0x0050: // MPEG layer I/II
    case 0x0055: // MP3
    case 0x00FF: // AAC
    case 0x0160: // WMA 1
    case 0x0161: // WMA 2
    case 0x0162: // WMA Pro
        return lossy(rate);
    default: return unknownDepth(rate);
    }
}

class File {
public:
    explicit File(const fs::path& path) : in_(path, std::ios::binary) {
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        size_ = ec ? 0 : size;
    }

    uint64_t size() const { return size_; }

    // Up to `n` bytes at `offset`; shorter at the end of the file.
    Bytes readUpTo(uint64_t offset, uint64_t n) {
        if (offset >= size_) return {};
        Bytes data(static_cast<size_t>(std::min(n, size_ - offset)));
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(offset));
        in_.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        data.resize(static_cast<size_t>(std::max<std::streamsize>(in_.gcount(), 0)));
        return data;
    }

    // Exactly `n` bytes, or false.
    bool read(uint64_t offset, uint64_t n, Bytes& out) {
        out = readUpTo(offset, n);
        return out.size() == n;
    }

private:
    std::ifstream in_;
    uint64_t size_ = 0;
};

// ----------------------------------------------------------------------- FLAC

Info parseFlac(File& f, uint64_t base) {
    Bytes b;
    if (!f.read(base + 18, 8, b)) return std::nullopt;
    const Info info = fromFlac(b.data());
    const uint64_t samples = be(&b[3], 5) & 0xFFFFFFFFF;
    // Skip the metadata, which may include a large cover image.
    uint64_t pos = base + 4;
    while (f.read(pos, 4, b)) {
        pos += 4 + be(&b[1], 3);
        if (b[0] & 0x80) break;
    }
    return pos < f.size() ? withBitrate(info, static_cast<double>(f.size() - pos), static_cast<double>(samples)) : info;
}

// ---------------------------------------------------------------- RIFF / AIFF

Info parseWav(File& f, uint64_t base) {
    Bytes b;
    for (uint64_t pos = base + 12; f.read(pos, 8, b);) {
        const uint64_t size = le(&b[4], 4);
        if (is(b.data(), "fmt ")) {
            b = f.readUpTo(pos + 8, std::min<uint64_t>(size, 40));
            if (b.size() < 16) return std::nullopt;
            uint64_t tag = le(&b[0], 2);
            uint64_t bits = le(&b[14], 2);
            if (tag == 0xFFFE && b.size() >= 26) { // WAVE_FORMAT_EXTENSIBLE
                tag = le(&b[24], 2);
                if (const uint64_t valid = le(&b[18], 2)) bits = valid;
            }
            const Rate rate = fromInt(le(&b[4], 4));
            return withBitrate(fromWaveFormat(tag, rate, bits), static_cast<double>(le(&b[8], 4)), rate.value_or(0));
        }
        pos += 8 + size + (size & 1);
    }
    return std::nullopt;
}

// Four-character codes shared by AIFF-C and QuickTime.
Info fromPcmCode(const uint8_t* code, Rate rate, uint64_t bits) {
    if (is(code, "NONE") || is(code, "twos") || is(code, "sowt") || is(code, "raw ")) return lossless(rate, bits);
    if (is(code, "in24")) return lossless(rate, 24);
    if (is(code, "in32")) return lossless(rate, 32);
    if (is(code, "fl32") || is(code, "FL32")) return lossless(rate, 32, true);
    if (is(code, "fl64") || is(code, "FL64")) return lossless(rate, 64, true);
    for (const std::string_view name : {"mp4a", ".mp3", "Opus", "ac-3", "ec-3", "samr", "sawb", "ima4", "ulaw", "alaw",
                                        "ULAW", "ALAW", "MAC3", "MAC6", "QDM2", "GSM "}) {
        if (is(code, name)) return lossy(rate);
    }
    return unknownDepth(rate);
}

Info parseAiff(File& f, uint64_t base) {
    Bytes b;
    for (uint64_t pos = base + 12; f.read(pos, 8, b);) {
        const uint64_t size = be(&b[4], 4);
        if (is(b.data(), "COMM")) {
            b = f.readUpTo(pos + 8, std::min<uint64_t>(size, 22));
            if (b.size() < 18) return std::nullopt;
            // 80-bit extended float: 15-bit exponent, 64-bit mantissa.
            const int exponent = static_cast<int>(be(&b[8], 2) & 0x7FFF) - 16383 - 63;
            const Rate rate = fromDouble(std::ldexp(static_cast<double>(be(&b[10], 8)), exponent));
            const uint64_t bits = be(&b[6], 2);
            // Plain AIFF is always PCM.
            const Info info = b.size() < 22 ? lossless(rate, bits) : fromPcmCode(&b[18], rate, bits);
            if (!info || info->kind == SampleKind::Lossy) return info;
            const uint64_t frameBytes = be(&b[0], 2) * ((info->bitDepth + 7) / 8);
            return withBitrate(info, static_cast<double>(frameBytes), 1);
        }
        pos += 8 + size + (size & 1);
    }
    return std::nullopt;
}

// ------------------------------------------------------------------------ Ogg

struct OggPage {
    uint8_t flags;
    uint64_t granule; // position in samples at the end of the page
    uint32_t serial;
    uint64_t body;
    uint64_t end;
};

constexpr uint64_t kNoGranule = ~uint64_t{0};

std::optional<OggPage> readOggPage(File& f, uint64_t pos) {
    const Bytes b = f.readUpTo(pos, 27 + 255);
    if (b.size() < 27 || !is(b.data(), "OggS") || b.size() < 27u + b[26]) return std::nullopt;
    OggPage page{b[5], le(&b[6], 8), static_cast<uint32_t>(le(&b[14], 4)), pos + 27 + b[26], 0};
    page.end = page.body;
    for (size_t i = 0; i < b[26]; ++i) page.end += b[27 + i];
    return page;
}

Info oggBitrate(File& f, const Info& info, uint32_t serial, uint64_t pos, uint64_t preSkip) {
    // Header pages (which may hold a cover image) have no position yet.
    auto page = readOggPage(f, pos);
    while (page && (page->granule == 0 || page->granule == kNoGranule)) {
        pos = page->end;
        page = readOggPage(f, pos);
    }
    if (!page) return info;

    // The last page tells the length. A page is at most 65307 bytes long.
    const uint64_t tailStart = f.size() > 131072 ? f.size() - 131072 : 0;
    const Bytes tail = f.readUpTo(tailStart, 131072);
    for (size_t i = tail.size() >= 27 ? tail.size() - 26 : 0; i-- > 0;) {
        if (!is(&tail[i], "OggS") || le(&tail[i + 14], 4) != serial) continue;
        const uint64_t samples = le(&tail[i + 6], 8);
        if (samples == kNoGranule || samples <= preSkip) continue;
        return withBitrate(info, static_cast<double>(f.size() - pos), static_cast<double>(samples - preSkip));
    }
    return info;
}

Info parseOgg(File& f, uint64_t base) {
    uint64_t pos = base;
    // Every stream announces itself in a "beginning of stream" page up front.
    for (auto page = readOggPage(f, pos); page && (page->flags & 0x02); page = readOggPage(f, pos)) {
        pos = page->end;
        const Bytes p = f.readUpTo(page->body, page->end - page->body);
        Info info;
        uint64_t preSkip = 0;
        if (p.size() >= 16 && is(p.data(), "\x01vorbis")) {
            info = lossy(fromInt(le(&p[12], 4)));
        } else if (p.size() >= 12 && is(p.data(), "OpusHead")) {
            info = lossy(kOpusRate);
            preSkip = le(&p[10], 2);
        } else if (p.size() >= 31 && is(p.data(), "\x7f" "FLAC")) {
            info = fromFlac(&p[27]);
        } else if (p.size() >= 40 && is(p.data(), "Speex   ")) {
            info = lossy(fromInt(le(&p[36], 4)));
        }
        if (info) return oggBitrate(f, info, page->serial, pos, preSkip);
    }
    return std::nullopt;
}

// ------------------------------------------------------------------ MP4 / M4A

class BitReader {
public:
    BitReader(const uint8_t* data, size_t size) : data_(data), bits_(size * 8) {}

    uint32_t get(int n) {
        uint32_t v = 0;
        for (; n > 0; --n, ++pos_) {
            const uint32_t bit = pos_ < bits_ ? data_[pos_ / 8] >> (7 - pos_ % 8) & 1 : 0;
            v = v << 1 | bit;
        }
        return v;
    }

private:
    const uint8_t* data_;
    size_t bits_;
    size_t pos_ = 0;
};

constexpr std::array<uint32_t, 13> kAacRates = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                                22050, 16000, 12000, 11025, 8000,  7350};

Rate aacRate(BitReader& bits) {
    const uint32_t index = bits.get(4);
    if (index == 15) return fromInt(bits.get(24));
    return index < kAacRates.size() ? Rate{kAacRates[index]} : std::nullopt;
}

// MPEG-4 AudioSpecificConfig. HE-AAC reports its real (SBR) output rate.
Rate parseAudioSpecificConfig(const uint8_t* data, size_t size) {
    BitReader bits(data, size);
    uint32_t type = bits.get(5);
    if (type == 31) type = 32 + bits.get(6);
    const Rate rate = aacRate(bits);
    bits.get(4); // channel configuration
    if (type == 5 || type == 29) {
        const Rate extended = aacRate(bits);
        return extended ? extended : rate;
    }
    if (type == 2) { // AAC-LC may carry a backward compatible SBR extension
        bits.get(1);
        if (bits.get(1)) bits.get(14);
        bits.get(1);
        if (bits.get(11) == 0x2B7 && bits.get(5) == 5 && bits.get(1)) {
            const Rate extended = aacRate(bits);
            return extended ? extended : rate;
        }
    }
    return rate;
}

Info parseEsds(const Bytes& b) {
    uint32_t bitrate = 0;
    size_t pos = 4; // version + flags
    while (pos < b.size()) {
        const uint8_t tag = b[pos++];
        size_t len = 0;
        for (int i = 0; i < 4 && pos < b.size(); ++i) {
            const uint8_t c = b[pos++];
            len = len << 7 | (c & 0x7F);
            if (!(c & 0x80)) break;
        }
        if (tag == 0x03) { // ES descriptor: step into it
            if (pos + 3 > b.size()) break;
            const uint8_t flags = b[pos + 2];
            pos += 3;
            if (flags & 0x80) pos += 2;
            if ((flags & 0x40) && pos < b.size()) pos += 1 + b[pos];
            if (flags & 0x20) pos += 2;
        } else if (tag == 0x04) { // decoder config: only AAC has a config we parse
            if (pos >= b.size() || (b[pos] != 0x40 && (b[pos] < 0x66 || b[pos] > 0x68))) break;
            if (pos + 13 <= b.size()) bitrate = static_cast<uint32_t>(be(&b[pos + 9], 4));
            pos += 13;
        } else if (tag == 0x05) {
            if (pos >= b.size()) break;
            Info info = lossy(parseAudioSpecificConfig(&b[pos], std::min(len, b.size() - pos)));
            if (info) info->bitrate = bitrate;
            return info;
        } else {
            pos += len;
        }
    }
    return std::nullopt;
}

struct Box {
    char type[4] = {};
    uint64_t body = 0;
    uint64_t end = 0;
    bool operator==(std::string_view t) const { return std::memcmp(type, t.data(), 4) == 0; }
};

std::optional<Box> readBox(File& f, uint64_t pos, uint64_t end) {
    Bytes b;
    if (pos + 8 > end || !f.read(pos, 8, b)) return std::nullopt;
    Box box;
    std::memcpy(box.type, &b[4], 4);
    uint64_t size = be(b.data(), 4);
    uint64_t header = 8;
    if (size == 1) {
        if (!f.read(pos + 8, 8, b)) return std::nullopt;
        size = be(b.data(), 8);
        header = 16;
    } else if (size == 0) {
        size = end - pos;
    }
    if (size < header) return std::nullopt;
    box.body = pos + header;
    box.end = size > end - pos ? end : pos + size;
    if (box.body > box.end) return std::nullopt;
    return box;
}

std::optional<Box> findBox(File& f, uint64_t pos, uint64_t end, std::string_view type) {
    while (auto box = readBox(f, pos, end)) {
        if (*box == type) return box;
        pos = box->end;
    }
    return std::nullopt;
}

// Codec specific boxes: more reliable than the fields of the sample entry.
// `entryRate` is used by the boxes that do not hold a rate themselves.
Info parseCodecBoxes(File& f, uint64_t pos, uint64_t end, Rate entryRate, bool isFloat, int depth = 0) {
    Bytes b;
    while (auto box = readBox(f, pos, end)) {
        Info info;
        if (*box == "esds") {
            info = parseEsds(f.readUpTo(box->body, std::min<uint64_t>(box->end - box->body, 4096)));
        } else if (*box == "alac" && f.read(box->body, 28, b)) {
            info = lossless(fromInt(be(&b[24], 4)), b[9]);
        } else if (*box == "dfLa" && f.read(box->body, 22, b)) {
            info = fromFlac(&b[18]);
        } else if (*box == "dOps") {
            info = lossy(kOpusRate);
        } else if (*box == "pcmC" && f.read(box->body, 6, b)) {
            info = lossless(entryRate, b[5], isFloat);
        } else if (*box == "wave" && depth == 0) {
            info = parseCodecBoxes(f, box->body, box->end, entryRate, isFloat, 1);
        }
        if (info) return info;
        pos = box->end;
    }
    return std::nullopt;
}

Info parseSampleEntry(File& f, const Box& trak) {
    Bytes b;
    const auto mdia = findBox(f, trak.body, trak.end, "mdia");
    if (!mdia) return std::nullopt;
    const auto hdlr = findBox(f, mdia->body, mdia->end, "hdlr");
    if (!hdlr || !f.read(hdlr->body, 12, b) || !is(&b[8], "soun")) return std::nullopt;

    const auto minf = findBox(f, mdia->body, mdia->end, "minf");
    const auto stbl = minf ? findBox(f, minf->body, minf->end, "stbl") : std::nullopt;
    const auto stsd = stbl ? findBox(f, stbl->body, stbl->end, "stsd") : std::nullopt;
    const auto entry = stsd ? readBox(f, stsd->body + 8, stsd->end) : std::nullopt;
    if (!entry || !f.read(entry->body, 28, b)) return std::nullopt;

    const uint64_t version = be(&b[8], 2); // QuickTime sound description
    const uint64_t bits = be(&b[18], 2);
    Rate rate = fromInt(be(&b[24], 2));
    if (!rate) {
        // Rates above 65535 do not fit in the entry; the track timescale normally matches.
        const auto mdhd = findBox(f, mdia->body, mdia->end, "mdhd");
        if (mdhd && f.read(mdhd->body, 24, b)) rate = fromInt(be(&b[b[0] == 1 ? 20 : 12], 4));
    }

    uint64_t extra = version == 1 ? 16 : 0;
    if (version == 2) {
        extra = 36;
        if (f.read(entry->body + 28, 28, b)) {
            if (const Rate exact = fromDouble(beFloat(&b[4], 8))) rate = exact;
            if (*entry == "lpcm") return lossless(rate, be(&b[20], 4), b[27] & 1);
        }
    }
    if (const Info info = parseCodecBoxes(f, entry->body + 28 + extra, entry->end, rate, *entry == "fpcm")) return info;
    return fromPcmCode(reinterpret_cast<const uint8_t*>(entry->type), rate, bits);
}

// Average bitrate from the size of every sample and the track duration.
Info trackBitrate(File& f, const Box& trak, Info info) {
    Bytes b;
    const auto mdia = findBox(f, trak.body, trak.end, "mdia");
    if (!info || !mdia) return info;
    const auto mdhd = findBox(f, mdia->body, mdia->end, "mdhd");
    if (!mdhd) return info;
    const auto minf = findBox(f, mdia->body, mdia->end, "minf");
    if (!minf) return info;
    const auto stbl = findBox(f, minf->body, minf->end, "stbl");
    if (!stbl) return info;
    const auto stsz = findBox(f, stbl->body, stbl->end, "stsz");
    if (!stsz) return info;
    if (!f.read(mdhd->body, 20, b)) return info;

    uint64_t timescale = be(&b[12], 4), duration = be(&b[16], 4);
    if (b[0] == 1) {
        if (!f.read(mdhd->body, 32, b)) return info;
        timescale = be(&b[20], 4);
        duration = be(&b[24], 8);
    }
    if (timescale == 0 || !f.read(stsz->body, 12, b)) return info;

    const uint64_t sampleSize = be(&b[4], 4), count = be(&b[8], 4);
    if (sampleSize == 1) return info; // old QuickTime files count samples here, not bytes
    double bytes = static_cast<double>(sampleSize) * static_cast<double>(count);
    if (sampleSize == 0) {
        const uint64_t table = stsz->body + 12;
        const Bytes sizes = f.readUpTo(table, std::min(count * 4, stsz->end > table ? stsz->end - table : 0));
        for (size_t i = 0; i + 4 <= sizes.size(); i += 4) bytes += static_cast<double>(be(&sizes[i], 4));
    }
    const double seconds = static_cast<double>(duration) / static_cast<double>(timescale);
    return withBitrate(info, bytes, seconds * info->sampleRate);
}

Info parseMp4(File& f, uint64_t base) {
    const auto moov = findBox(f, base, f.size(), "moov");
    if (!moov) return std::nullopt;
    uint64_t pos = moov->body;
    while (auto trak = findBox(f, pos, moov->end, "trak")) {
        if (const Info info = parseSampleEntry(f, *trak)) return trackBitrate(f, *trak, info);
        pos = trak->end;
    }
    return std::nullopt;
}

// ------------------------------------------------------------ Matroska / WebM

struct Element {
    uint64_t id;
    uint64_t body;
    uint64_t end;
};

std::optional<Element> readElement(File& f, uint64_t pos, uint64_t end) {
    if (pos >= end) return std::nullopt;
    const Bytes b = f.readUpTo(pos, 12);
    if (b.empty()) return std::nullopt;

    size_t idLen = 1;
    while (idLen <= 4 && !(b[0] & 0x80 >> (idLen - 1))) ++idLen;
    if (idLen > 4 || b.size() <= idLen) return std::nullopt;

    const uint8_t first = b[idLen];
    size_t sizeLen = 1;
    while (sizeLen <= 8 && !(first & 0x80 >> (sizeLen - 1))) ++sizeLen;
    if (sizeLen > 8 || b.size() < idLen + sizeLen) return std::nullopt;

    const uint64_t mask = (uint64_t{1} << 7 * sizeLen) - 1;
    const uint64_t size = be(&b[idLen], static_cast<int>(sizeLen)) & mask;
    Element e{be(b.data(), static_cast<int>(idLen)), pos + idLen + sizeLen, end};
    if (e.body > end) return std::nullopt;
    if (size != mask && size < end - e.body) e.end = e.body + size; // all ones = unknown size
    return e;
}

std::optional<Element> findElement(File& f, uint64_t pos, uint64_t end, uint64_t id) {
    while (auto e = readElement(f, pos, end)) {
        if (e->id == id) return e;
        pos = e->end;
    }
    return std::nullopt;
}

// Up to `limit` bytes of the child element `id`; empty if it does not exist.
Bytes readValue(File& f, const Element& parent, uint64_t id, uint64_t limit) {
    const auto e = findElement(f, parent.body, parent.end, id);
    return e ? f.readUpTo(e->body, std::min(e->end - e->body, limit)) : Bytes{};
}

Info parseMatroskaTracks(File& f, const Element& tracks) {
    uint64_t pos = tracks.body;
    while (auto track = findElement(f, pos, tracks.end, 0xAE)) {
        pos = track->end;
        const auto audio = findElement(f, track->body, track->end, 0xE1);
        if (!audio) continue;

        Rate rate = 8000; // default defined by the Matroska specification
        // Output rate (set for HE-AAC) wins over the core rate.
        for (const uint64_t id : {uint64_t{0xB5}, uint64_t{0x78B5}}) {
            const Bytes v = readValue(f, *audio, id, 8);
            if (const Rate found = fromDouble(beFloat(v.data(), static_cast<int>(v.size())))) rate = found;
        }

        const Bytes id = readValue(f, *track, 0x86, 32);
        const std::string_view codec(reinterpret_cast<const char*>(id.data()), id.size());
        const auto startsWith = [&codec](std::string_view prefix) { return codec.substr(0, prefix.size()) == prefix; };
        if (startsWith("A_OPUS")) return lossy(kOpusRate);
        for (const std::string_view name : {"A_VORBIS", "A_AAC", "A_MPEG/", "A_AC3", "A_EAC3"}) {
            if (startsWith(name)) return lossy(rate);
        }
        if (startsWith("A_FLAC")) {
            const Bytes header = readValue(f, *track, 0x63A2, 22);
            if (header.size() == 22 && is(header.data(), "fLaC")) return fromFlac(&header[18]);
        }
        const Bytes depth = readValue(f, *audio, 0x6264, 8);
        return lossless(rate, be(depth.data(), static_cast<int>(depth.size())), startsWith("A_PCM/FLOAT"));
    }
    return std::nullopt;
}

// Average bitrate from the size of all clusters, only possible if audio is all there is.
Info matroskaBitrate(File& f, const Element& segment, const Element& tracks, const Info& info) {
    const auto first = findElement(f, tracks.body, tracks.end, 0xAE);
    if (!first || findElement(f, first->end, tracks.end, 0xAE)) return info;
    const auto header = findElement(f, segment.body, segment.end, 0x1549A966);
    if (!header) return info;
    const Bytes length = readValue(f, *header, 0x4489, 8);
    const Bytes scale = readValue(f, *header, 0x2AD7B1, 8);
    const double tick = scale.empty() ? 1e6 : static_cast<double>(be(scale.data(), static_cast<int>(scale.size())));
    const double seconds = beFloat(length.data(), static_cast<int>(length.size())) * tick / 1e9;

    double bytes = 0;
    uint64_t pos = segment.body;
    while (const auto e = readElement(f, pos, segment.end)) {
        if (e->id == 0x1F43B675) bytes += static_cast<double>(e->end - e->body);
        pos = e->end;
    }
    return withBitrate(info, bytes, seconds * info->sampleRate);
}

Info parseMatroska(File& f, uint64_t base) {
    const auto segment = findElement(f, base, f.size(), 0x18538067);
    const auto tracks = segment ? findElement(f, segment->body, segment->end, 0x1654AE6B) : std::nullopt;
    const Info info = tracks ? parseMatroskaTracks(f, *tracks) : std::nullopt;
    return info ? matroskaBitrate(f, *segment, *tracks, info) : info;
}

// ------------------------------------------------------------------ ASF (WMA)

constexpr std::string_view kAsfHeader("\x30\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C", 16);
constexpr std::string_view kAsfStream("\x91\x07\xDC\xB7\xB7\xA9\xCF\x11\x8E\xE6\x00\xC0\x0C\x20\x53\x65", 16);
constexpr std::string_view kAsfAudio("\x40\x9E\x69\xF8\x4D\x5B\xCF\x11\xA8\xFD\x00\x80\x5F\x5C\x44\x2B", 16);

Info parseAsf(File& f, uint64_t base) {
    Bytes b;
    if (!f.read(base + 16, 8, b)) return std::nullopt;
    const uint64_t end = std::min(f.size() - base, le(b.data(), 8)) + base;
    for (uint64_t pos = base + 30; pos < end && f.read(pos, 24, b);) {
        const uint64_t size = le(&b[16], 8);
        if (size < 24 || size > end - pos) break;
        if (is(b.data(), kAsfStream) && f.read(pos + 24, 70, b) && is(b.data(), kAsfAudio)) {
            const Rate rate = fromInt(le(&b[58], 4));
            return withBitrate(fromWaveFormat(le(&b[54], 2), rate, le(&b[68], 2)), static_cast<double>(le(&b[62], 4)),
                               rate.value_or(0));
        }
        pos += size;
    }
    return std::nullopt;
}

// ----------------------------------------------------- Monkey's Audio, WavPack

Info parseApe(File& f, uint64_t base) {
    Bytes b;
    if (!f.read(base, 16, b)) return std::nullopt;
    if (le(&b[4], 2) < 3980) {
        const uint64_t flags = le(&b[8], 2);
        return lossless(fromInt(le(&b[12], 4)), flags & 1 ? 8 : flags & 8 ? 24 : 16);
    }
    const uint64_t header = base + le(&b[8], 4);
    if (!f.read(base + 24, 8, b)) return std::nullopt;
    const uint64_t bytes = le(b.data(), 8);
    if (!f.read(header, 24, b)) return std::nullopt;
    const uint64_t blocksPerFrame = le(&b[4], 4), finalBlocks = le(&b[8], 4), frames = le(&b[12], 4);
    const uint64_t samples = frames ? (frames - 1) * blocksPerFrame + finalBlocks : 0;
    return withBitrate(lossless(fromInt(le(&b[20], 4)), le(&b[16], 2)), static_cast<double>(bytes),
                       static_cast<double>(samples));
}

// End of the audio data: leaves out ID3v1 and APEv2 tags, which may hold a cover image.
uint64_t endBeforeTags(File& f) {
    uint64_t end = f.size();
    Bytes b;
    if (end >= 128 && f.read(end - 128, 3, b) && is(b.data(), "TAG")) end -= 128;
    if (end >= 32 && f.read(end - 32, 32, b) && is(b.data(), "APETAGEX")) {
        const uint64_t size = le(&b[12], 4) + (b[23] & 0x80 ? 32 : 0); // optional header
        if (size <= end) end -= size;
    }
    return end;
}

Info parseWavPack(File& f, uint64_t base) {
    constexpr std::array<uint32_t, 15> rates = {6000,  8000,  9600,  11025, 12000, 16000, 22050, 24000,
                                                32000, 44100, 48000, 64000, 88200, 96000, 192000};
    Bytes b;
    if (!f.read(base, 32, b)) return std::nullopt;
    const uint64_t flags = le(&b[24], 4);
    if (flags & 0x80000000) return std::nullopt; // DSD: the header does not hold the real rate
    const uint64_t samples = le(&b[12], 4) == 0xFFFFFFFF ? 0 : le(&b[12], 4) | uint64_t{b[11]} << 32;
    const uint64_t audioEnd = endBeforeTags(f);
    const double bytes = audioEnd > base ? static_cast<double>(audioEnd - base) : 0;
    const auto withRate = [=](Rate rate) {
        const uint64_t container = 8 * ((flags & 3) + 1);
        const uint64_t unused = flags >> 13 & 0x1F;
        Info info = lossless(rate, container > unused ? container - unused : 0);
        if (flags & 0x80) info = lossless(rate, 32, true);
        if (flags & 0x08) info = lossy(rate); // hybrid mode: this file alone is lossy
        return withBitrate(info, bytes, static_cast<double>(samples));
    };
    const size_t index = flags >> 23 & 0xF;
    if (index < rates.size()) return withRate(rates[index]);

    // Unusual rates live in a metadata sub-block.
    const uint64_t end = base + 8 + le(&b[4], 4);
    for (uint64_t pos = base + 32; pos + 4 <= end && f.read(pos, 4, b);) {
        const bool large = b[0] & 0x80;
        const uint64_t size = 2 * (large ? le(&b[1], 3) : b[1]);
        const uint64_t body = pos + (large ? 4 : 2);
        if ((b[0] & 0x3F) == 0x27) return f.read(body, 3, b) ? withRate(fromInt(le(b.data(), 3))) : Info{};
        pos = body + size;
    }
    return std::nullopt;
}

// ------------------------------------------------------------------------ CAF

// Some encoders leave the ALAC depth out of the description, but it is always in the codec's
// "magic cookie", which may be preceded by two 12-byte atoms ("frma" and "alac").
uint64_t cafAlacDepth(File& f, uint64_t base) {
    Bytes b;
    for (uint64_t pos = base + 8; f.read(pos, 12, b);) {
        const uint64_t size = be(&b[4], 8);
        if (is(b.data(), "kuki")) {
            b = f.readUpTo(pos + 12, std::min<uint64_t>(size, 48));
            const size_t offset = b.size() >= 8 && is(&b[4], "frma") ? 24 : 0;
            return b.size() > offset + 5 ? b[offset + 5] : 0;
        }
        if (size > f.size() - pos) break;
        pos += 12 + size;
    }
    return 0;
}

Info parseCafDescription(File& f, uint64_t base) {
    Bytes b;
    if (!f.read(base + 20, 32, b)) return std::nullopt;
    // Audio description: rate (double), format id, flags, ..., bits per channel.
    const uint8_t* p = b.data();
    const Rate rate = fromDouble(beFloat(p, 8));
    const uint64_t flags = be(p + 12, 4);
    if (is(p + 8, "lpcm")) return lossless(rate, be(p + 28, 4), flags & 1);
    if (is(p + 8, "alac")) {
        constexpr std::array<uint32_t, 5> depths = {0, 16, 20, 24, 32};
        const bool declared = flags > 0 && flags < depths.size();
        return lossless(rate, declared ? depths[flags] : cafAlacDepth(f, base));
    }
    if (is(p + 8, "aac ") || is(p + 8, "aach") || is(p + 8, "opus")) return lossy(rate);
    return fromPcmCode(p + 8, rate, 0);
}

Info parseCaf(File& f, uint64_t base) {
    const Info info = parseCafDescription(f, base);
    Bytes b;
    if (!info || !f.read(base + 36, 8, b)) return info;
    const uint64_t packetBytes = be(&b[0], 4), packetFrames = be(&b[4], 4);
    if (packetBytes && packetFrames) {
        return withBitrate(info, static_cast<double>(packetBytes), static_cast<double>(packetFrames));
    }
    // Variable packets: total data size over the frame count of the packet table.
    double bytes = 0, frames = 0;
    for (uint64_t pos = base + 8; f.read(pos, 12, b);) {
        const uint64_t size = std::min(be(&b[4], 8), f.size() - pos - 12); // all ones = until the end
        if (is(b.data(), "data")) bytes = static_cast<double>(size) - 4;
        if (is(b.data(), "pakt") && f.read(pos + 20, 8, b)) frames = static_cast<double>(be(b.data(), 8));
        pos += 12 + size;
    }
    return withBitrate(info, bytes, frames);
}

// ----------------------------------------------------- MPEG audio (MP3) / ADTS

struct Frame {
    uint32_t rate;
    uint32_t length;
    uint32_t samples;
    uint32_t bitrate;   // 0 for ADTS, which does not declare it
    uint32_t signature; // fields that never change between frames of one stream
};

// Needs 7 readable bytes.
std::optional<Frame> parseFrame(const uint8_t* p) {
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) return std::nullopt;
    const int layerBits = p[1] >> 1 & 3;

    if (layerBits == 0) { // ADTS AAC
        if ((p[1] & 0xF0) != 0xF0) return std::nullopt;
        const size_t index = p[2] >> 2 & 0xF;
        const uint32_t length = (p[3] & 3u) << 11 | p[4] << 3 | p[5] >> 5;
        if (index >= kAacRates.size() || length < 7) return std::nullopt;
        return Frame{kAacRates[index], length, 1024 * ((p[6] & 3u) + 1), 0,
                     static_cast<uint32_t>(p[1] << 8 | (p[2] & 0xFC))};
    }

    static constexpr uint16_t bitrates[5][15] = {
        {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448}, // V1 layer I
        {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},    // V1 layer II
        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},     // V1 layer III
        {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},    // V2 layer I
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},         // V2 layer II/III
    };
    static constexpr uint32_t baseRates[3] = {44100, 48000, 32000};

    const int version = p[1] >> 3 & 3; // 0 = 2.5, 2 = 2, 3 = 1
    const int bitrateIndex = p[2] >> 4;
    const int rateIndex = p[2] >> 2 & 3;
    if (version == 1 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return std::nullopt;

    const bool v1 = version == 3;
    const int layer = 4 - layerBits;
    const uint32_t rate = baseRates[rateIndex] >> (v1 ? 0 : version == 2 ? 1 : 2);
    const uint32_t bitrate = 1000u * bitrates[v1 ? layer - 1 : layer == 1 ? 3 : 4][bitrateIndex];
    const uint32_t padding = p[2] >> 1 & 1;
    const uint32_t length = layer == 1               ? (12 * bitrate / rate + padding) * 4
                            : (layer == 3 && !v1) ? 72 * bitrate / rate + padding
                                                  : 144 * bitrate / rate + padding;
    const uint32_t samples = layer == 1 ? 384 : (layer == 3 && !v1) ? 576 : 1152;
    return Frame{rate, length, samples, bitrate, static_cast<uint32_t>((p[1] & 0xFE) << 8 | (p[2] & 0x0C))};
}

struct FrameTotals {
    double bytes = 0;
    double samples = 0;
    bool constant = true;
};

// Adds up consecutive frames until `limit` bytes or the end of the stream.
FrameTotals walkFrames(File& f, uint64_t pos, const Frame& first, uint64_t limit) {
    FrameTotals totals;
    Bytes b;
    uint64_t start = pos;
    while (totals.bytes < static_cast<double>(limit)) {
        if (pos + 7 > start + b.size()) {
            start = pos;
            b = f.readUpTo(start, 256 * 1024);
            if (b.size() < 7) break;
        }
        const auto frame = parseFrame(&b[pos - start]);
        if (!frame || frame->signature != first.signature) break;
        totals.bytes += frame->length;
        totals.samples += frame->samples;
        totals.constant = totals.constant && frame->bitrate == first.bitrate;
        pos += frame->length;
    }
    return totals;
}

Info mpegInfo(File& f, uint64_t pos, const Frame& first) {
    Info info = lossy(first.rate);
    const Bytes b = f.readUpTo(pos, 64);
    if (first.bitrate && b.size() == 64) {
        // Encoders may store the totals in the first frame, after the side information.
        const bool v1 = (b[1] >> 3 & 3) == 3, mono = b[3] >> 6 == 3;
        const uint8_t* tag = &b[4 + (v1 ? (mono ? 17 : 32) : (mono ? 9 : 17))];
        double frames = 0, bytes = 0;
        if (is(tag, "Info")) { // constant bitrate: any audio frame has it
            Bytes next;
            const auto frame = f.read(pos + first.length, 7, next) ? parseFrame(next.data()) : std::nullopt;
            info->bitrate = frame ? frame->bitrate : first.bitrate;
            return info;
        }
        if (is(tag, "Xing") && (be(tag + 4, 4) & 3) == 3) {
            frames = static_cast<double>(be(tag + 8, 4));
            bytes = static_cast<double>(be(tag + 12, 4));
        } else if (is(&b[36], "VBRI")) {
            bytes = static_cast<double>(be(&b[46], 4));
            frames = static_cast<double>(be(&b[50], 4));
        }
        if (frames > 0 && bytes > 0) return withBitrate(info, bytes, frames * first.samples);
    }

    // No totals: the whole file is only read if the bitrate varies at the start.
    FrameTotals totals = walkFrames(f, pos, first, 512 * 1024);
    if (first.bitrate && totals.constant) {
        info->bitrate = first.bitrate;
        return info;
    }
    totals = walkFrames(f, pos, first, f.size());
    return withBitrate(info, totals.bytes, totals.samples);
}

Info parseMpeg(File& f, uint64_t base) {
    // Some files have junk or padding before the first frame. A sync pattern can
    // appear by chance, so require three consecutive matching frames (or a clean
    // end of file for very short ones).
    constexpr uint64_t window = 512 * 1024;
    for (const uint64_t size : {uint64_t{16 * 1024}, window}) {
        const Bytes b = f.readUpTo(base, size);
        const bool wholeFile = base + b.size() >= f.size();
        for (size_t start = 0; start + 7 <= b.size(); ++start) {
            const auto first = parseFrame(&b[start]);
            if (!first) continue;
            int matches = 1;
            size_t pos = start + first->length;
            while (matches < 3 && pos + 7 <= b.size()) {
                const auto next = parseFrame(&b[pos]);
                if (!next || next->signature != first->signature) break;
                ++matches;
                pos += next->length;
            }
            if (matches == 3 || (wholeFile && matches == 2 && pos + 7 > b.size()) ||
                (wholeFile && start == 0 && pos == b.size())) {
                return mpegInfo(f, base + start, *first);
            }
        }
        if (wholeFile) break;
    }
    return std::nullopt;
}

// Offset just past any ID3v2 tags, which may precede any format.
uint64_t skipId3(File& f) {
    uint64_t pos = 0;
    Bytes b;
    while (f.read(pos, 10, b) && is(b.data(), "ID3")) {
        const uint64_t size = (b[6] & 0x7Fu) << 21 | (b[7] & 0x7Fu) << 14 | (b[8] & 0x7Fu) << 7 | (b[9] & 0x7Fu);
        pos += 10 + size + (b[5] & 0x10 ? 10 : 0);
    }
    return pos;
}

} // namespace

bool hasAudioExtension(const fs::path& file) {
    static constexpr std::string_view extensions[] = {
        ".mp3", ".mp2", ".mp1", ".flac", ".wav", ".wave", ".aif",  ".aiff", ".aifc", ".m4a", ".m4b", ".aac",
        ".ogg", ".oga", ".opus", ".spx", ".wma", ".ape",  ".wv",   ".dsf",  ".caf",  ".mka", ".weba", ".webm",
    };
    const fs::path extension = file.extension();
    std::string ext;
    for (const auto c : extension.native()) {
        const auto code = static_cast<uint32_t>(c);
        if (code > 127) return false; // no supported extension has non-ASCII characters
        ext += static_cast<char>(code >= 'A' && code <= 'Z' ? code + 32 : code);
    }
    return std::find(std::begin(extensions), std::end(extensions), ext) != std::end(extensions);
}

std::vector<fs::path> listAudioFiles(const fs::path& folder) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code typeError;
        if (hasAudioExtension(it->path()) && it->is_regular_file(typeError)) files.push_back(it->path());
    }
    return files;
}

Info readAudioInfo(const fs::path& path) {
    File f(path);
    const uint64_t base = skipId3(f);
    Bytes b = f.readUpTo(base, 60);
    b.resize(60); // zero padded, so the checks below stay in bounds
    const uint8_t* p = b.data();

    if (is(p, "fLaC")) return parseFlac(f, base);
    if ((is(p, "RIFF") || is(p, "RF64") || is(p, "BW64")) && is(p + 8, "WAVE")) return parseWav(f, base);
    if (is(p, "FORM") && (is(p + 8, "AIFF") || is(p + 8, "AIFC"))) return parseAiff(f, base);
    if (is(p, "OggS")) return parseOgg(f, base);
    if (is(p + 4, "ftyp") || is(p + 4, "moov")) return parseMp4(f, base);
    if (is(p, "\x1A\x45\xDF\xA3")) return parseMatroska(f, base);
    if (is(p, kAsfHeader)) return parseAsf(f, base);
    if (is(p, "MAC ")) return parseApe(f, base);
    if (is(p, "wvpk")) return parseWavPack(f, base);
    if (is(p, "DSD ") && is(p + 28, "fmt ")) { // DSD is always 1-bit
        return withBitrate(lossless(fromInt(le(p + 56, 4)), 1), static_cast<double>(le(p + 52, 4)), 8);
    }
    if (is(p, "caff") && is(p + 8, "desc")) return parseCaf(f, base);
    return parseMpeg(f, base);
}

uint32_t toKbps(uint32_t bitrate) { return (bitrate + 500) / 1000; }

std::string bitDepthText(const AudioInfo& info) {
    switch (info.kind) {
    case SampleKind::Integer: return std::to_string(info.bitDepth);
    case SampleKind::Float: return std::to_string(info.bitDepth) + " float";
    case SampleKind::Lossy: return "lossy";
    case SampleKind::Unknown: break;
    }
    return "";
}

std::string toCsv(const std::vector<CsvRow>& rows, char separator) {
    std::string csv = "\xEF\xBB\xBF";
    csv += "Song name";
    csv += separator;
    csv += "Sampling rate (Hz)";
    csv += separator;
    csv += "Bit depth";
    csv += separator;
    csv += "Bitrate (kbps)\r\n";
    for (const auto& row : rows) {
        if (row.name.find_first_of(std::string("\"\r\n") + separator) == std::string::npos) {
            csv += row.name;
        } else {
            csv += '"';
            for (const char c : row.name) {
                if (c == '"') csv += '"';
                csv += c;
            }
            csv += '"';
        }
        csv += separator;
        if (row.info) csv += std::to_string(row.info->sampleRate);
        csv += separator;
        if (row.info) csv += bitDepthText(*row.info);
        csv += separator;
        if (row.info && row.info->bitrate) csv += std::to_string(toKbps(row.info->bitrate));
        csv += "\r\n";
    }
    return csv;
}
