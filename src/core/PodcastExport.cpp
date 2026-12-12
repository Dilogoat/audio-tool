#include "audio_core/PodcastExport.hpp"

#include <nlohmann/json.hpp>
#include <sndfile.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace audio_core {

namespace {

using Bytes = std::vector<std::uint8_t>;

// ---------------------------------------------------------------------------
// In-memory libsndfile sink. Encoding into memory lets us drop/replace the
// encoder's leading bytes and prepend our own tag before anything touches
// disk, and libsndfile can still seek back to fill in the LAME Info frame.

struct MemorySink {
    Bytes data;
    sf_count_t pos = 0;
};

sf_count_t vio_get_filelen(void* user) { return static_cast<sf_count_t>(static_cast<MemorySink*>(user)->data.size()); }

sf_count_t vio_seek(sf_count_t offset, int whence, void* user) {
    auto* sink = static_cast<MemorySink*>(user);
    sf_count_t base = 0;
    switch (whence) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = sink->pos; break;
        case SEEK_END: base = static_cast<sf_count_t>(sink->data.size()); break;
        default: return -1;
    }
    const sf_count_t target = base + offset;
    if (target < 0) {
        return -1;
    }
    sink->pos = target;
    return sink->pos;
}

sf_count_t vio_read(void* ptr, sf_count_t count, void* user) {
    auto* sink = static_cast<MemorySink*>(user);
    const auto size = static_cast<sf_count_t>(sink->data.size());
    if (count <= 0 || sink->pos >= size) {
        return 0;
    }
    const sf_count_t n = (std::min)(count, size - sink->pos);
    std::memcpy(ptr, sink->data.data() + sink->pos, static_cast<std::size_t>(n));
    sink->pos += n;
    return n;
}

sf_count_t vio_write(const void* ptr, sf_count_t count, void* user) {
    auto* sink = static_cast<MemorySink*>(user);
    if (count <= 0) {
        return 0;
    }
    const auto end = static_cast<std::size_t>(sink->pos + count);
    if (end > sink->data.size()) {
        sink->data.resize(end);
    }
    std::memcpy(sink->data.data() + sink->pos, ptr, static_cast<std::size_t>(count));
    sink->pos += count;
    return count;
}

sf_count_t vio_tell(void* user) { return static_cast<MemorySink*>(user)->pos; }

// ---------------------------------------------------------------------------
// Bitrate selection.

bool is_mp3_sample_rate(int sr) {
    static const int kRates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    return std::find(std::begin(kRates), std::end(kRates), sr) != std::end(kRates);
}

struct BitrateRange {
    int min_kbps;
    int max_kbps;
    std::vector<int> allowed;
};

// Ranges mirror libsndfile's mpeg_l3_encoder_set_quality(); the allowed lists
// are the MPEG bitrate tables LAME snaps to.
BitrateRange bitrate_range_for(int sample_rate) {
    if (sample_rate >= 32000) {  // MPEG-1
        return {32, 320, {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}};
    }
    if (sample_rate >= 16000) {  // MPEG-2
        return {8, 160, {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    }
    return {8, 64, {8, 16, 24, 32, 40, 48, 56, 64}};  // MPEG-2.5
}

int snap_bitrate(int requested, const BitrateRange& range) {
    int best = range.allowed.front();
    for (int b : range.allowed) {
        if (std::abs(b - requested) < std::abs(best - requested)) {
            best = b;
        }
    }
    return best;
}

// libsndfile maps SFC_SET_COMPRESSION_LEVEL c in [0, 1] to a CBR bitrate of
// (int)(max - c * (max - min)). Aim half a kbps above the target so the
// truncation lands exactly on it.
double compression_for_bitrate(int kbps, const BitrateRange& range) {
    const double span = static_cast<double>(range.max_kbps - range.min_kbps);
    const double c = (static_cast<double>(range.max_kbps - kbps) - 0.5) / span;
    return std::clamp(c, 0.0, 1.0);
}

// ---------------------------------------------------------------------------
// MP3 encoding through libsndfile (LAME).

Bytes encode_mp3(const std::vector<const std::vector<float>*>& channels, int sample_rate, int bitrate_kbps) {
    const std::size_t frames = channels.front()->size();
    MemorySink sink;
    SF_VIRTUAL_IO vio{};
    vio.get_filelen = vio_get_filelen;
    vio.seek = vio_seek;
    vio.read = vio_read;
    vio.write = vio_write;
    vio.tell = vio_tell;

    SF_INFO info{};
    info.samplerate = sample_rate;
    info.channels = static_cast<int>(channels.size());
    info.format = SF_FORMAT_MPEG | SF_FORMAT_MPEG_LAYER_III;

    SNDFILE* file = sf_open_virtual(&vio, SFM_WRITE, &info, &sink);
    if (!file) {
        throw std::runtime_error(std::string("Failed to start MP3 encoder: ") + sf_strerror(nullptr));
    }

    // Compression first: changing the bitrate mode re-applies the stored
    // compression level, and fails while it is still unset.
    const BitrateRange range = bitrate_range_for(sample_rate);
    double compression = compression_for_bitrate(bitrate_kbps, range);
    int mode = SF_BITRATE_MODE_CONSTANT;
    if (sf_command(file, SFC_SET_COMPRESSION_LEVEL, &compression, sizeof(compression)) != SF_TRUE ||
        sf_command(file, SFC_SET_BITRATE_MODE, &mode, sizeof(mode)) != SF_TRUE) {
        const std::string err = sf_strerror(file);
        sf_close(file);
        throw std::runtime_error("Failed to configure MP3 bitrate: " + err);
    }

    constexpr std::size_t kChunk = 16384;
    std::vector<float> chunk;
    chunk.reserve(kChunk * channels.size());
    for (std::size_t offset = 0; offset < frames; offset += kChunk) {
        const std::size_t n = (std::min)(kChunk, frames - offset);
        chunk.clear();
        for (std::size_t i = 0; i < n; ++i) {
            for (const auto* samples : channels) {
                const float s = (*samples)[offset + i];
                chunk.push_back(std::isfinite(s) ? std::clamp(s, -1.0f, 1.0f) : 0.0f);
            }
        }
        const auto written = sf_writef_float(file, chunk.data(), static_cast<sf_count_t>(n));
        if (written != static_cast<sf_count_t>(n)) {
            const std::string err = sf_strerror(file);
            sf_close(file);
            throw std::runtime_error("Failed to encode MP3 audio: " + err);
        }
    }

    const int err = sf_error(file);
    const int close_err = sf_close(file);  // flushes LAME and fills in the Info frame
    if (err != SF_ERR_NO_ERROR || close_err != 0) {
        throw std::runtime_error(std::string("Failed to finish MP3 encoding: ") +
                                 sf_error_number(err != SF_ERR_NO_ERROR ? err : close_err));
    }
    return std::move(sink.data);
}

std::uint32_t synchsafe_decode(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0] & 0x7f) << 21) | (static_cast<std::uint32_t>(p[1] & 0x7f) << 14) |
           (static_cast<std::uint32_t>(p[2] & 0x7f) << 7) | static_cast<std::uint32_t>(p[3] & 0x7f);
}

// libsndfile only emits an ID3v2 tag (and an ID3v1 trailer) when SF strings
// are set, which we never do; still, skip any leading tag so the output can
// never carry two. Returns the offset of the first MPEG frame.
std::size_t audio_start_offset(const Bytes& mp3) {
    std::size_t offset = 0;
    while (mp3.size() >= offset + 10 && mp3[offset] == 'I' && mp3[offset + 1] == 'D' && mp3[offset + 2] == '3') {
        std::size_t size = 10 + synchsafe_decode(&mp3[offset + 6]);
        if (mp3[offset + 5] & 0x10) {
            size += 10;  // footer present
        }
        offset += size;
    }
    if (mp3.size() < offset + 4 || mp3[offset] != 0xFF || (mp3[offset + 1] & 0xE0) != 0xE0) {
        throw std::runtime_error("MP3 encoder produced no valid MPEG frames");
    }
    return offset;
}

// ---------------------------------------------------------------------------
// ID3v2.3 tag writer.
//
// v2.3 rather than v2.4: it is the version Apple Podcasts/iTunes, Windows,
// most Android players and podcast hosts read reliably (several still ignore
// or mangle v2.4), and the ID3 chapter addendum (CHAP/CTOC) is defined for
// both. Unicode is UTF-16 with a BOM (encoding 0x01), the only Unicode
// encoding v2.3 has; pure-ASCII strings use ISO-8859-1 for maximum reach.

void put_u32be(Bytes& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 24));
    out.push_back(static_cast<std::uint8_t>(v >> 16));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}

void put_synchsafe(Bytes& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 21) & 0x7f));
    out.push_back(static_cast<std::uint8_t>((v >> 14) & 0x7f));
    out.push_back(static_cast<std::uint8_t>((v >> 7) & 0x7f));
    out.push_back(static_cast<std::uint8_t>(v & 0x7f));
}

void put_bytes(Bytes& out, const std::string& s) { out.insert(out.end(), s.begin(), s.end()); }

bool is_ascii(const std::string& s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0x80) == 0; });
}

// UTF-8 -> code points; malformed sequences become U+FFFD.
std::vector<std::uint32_t> utf8_decode(const std::string& s) {
    std::vector<std::uint32_t> cps;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        int extra = 0;
        std::uint32_t cp = 0;
        std::uint32_t min_cp = 0;
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0) == 0xC0) {
            cp = b0 & 0x1F;
            extra = 1;
            min_cp = 0x80;
        } else if ((b0 & 0xF0) == 0xE0) {
            cp = b0 & 0x0F;
            extra = 2;
            min_cp = 0x800;
        } else if ((b0 & 0xF8) == 0xF0) {
            cp = b0 & 0x07;
            extra = 3;
            min_cp = 0x10000;
        } else {
            cps.push_back(0xFFFD);
            ++i;
            continue;
        }
        bool ok = i + static_cast<std::size_t>(extra) < s.size();
        for (int k = 1; ok && k <= extra; ++k) {
            const auto b = static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
            if ((b & 0xC0) != 0x80) {
                ok = false;
            } else {
                cp = (cp << 6) | (b & 0x3F);
            }
        }
        if (!ok || cp < min_cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            cps.push_back(0xFFFD);
            ++i;
            continue;
        }
        cps.push_back(cp);
        i += static_cast<std::size_t>(extra) + 1;
    }
    return cps;
}

void put_utf16le(Bytes& out, const std::string& utf8) {
    out.push_back(0xFF);  // BOM (little endian)
    out.push_back(0xFE);
    auto unit = [&out](std::uint32_t u) {
        out.push_back(static_cast<std::uint8_t>(u & 0xFF));
        out.push_back(static_cast<std::uint8_t>((u >> 8) & 0xFF));
    };
    for (std::uint32_t cp : utf8_decode(utf8)) {
        if (cp >= 0x10000) {
            cp -= 0x10000;
            unit(0xD800 | (cp >> 10));
            unit(0xDC00 | (cp & 0x3FF));
        } else {
            unit(cp);
        }
    }
}

enum : std::uint8_t { kLatin1 = 0x00, kUtf16 = 0x01 };

void put_string(Bytes& out, const std::string& s, std::uint8_t encoding, bool terminate) {
    if (encoding == kUtf16) {
        put_utf16le(out, s);
        if (terminate) {
            out.push_back(0);
            out.push_back(0);
        }
    } else {
        put_bytes(out, s);
        if (terminate) {
            out.push_back(0);
        }
    }
}

void put_frame(Bytes& out, const char* id, const Bytes& body) {
    out.insert(out.end(), id, id + 4);
    put_u32be(out, static_cast<std::uint32_t>(body.size()));  // v2.3: plain 32-bit size
    out.push_back(0);                                         // flags
    out.push_back(0);
    out.insert(out.end(), body.begin(), body.end());
}

void put_text_frame(Bytes& out, const char* id, const std::string& text) {
    if (text.empty()) {
        return;
    }
    Bytes body;
    const std::uint8_t enc = is_ascii(text) ? kLatin1 : kUtf16;
    body.push_back(enc);
    put_string(body, text, enc, false);
    put_frame(out, id, body);
}

void put_comment_frame(Bytes& out, const std::string& text) {
    if (text.empty()) {
        return;
    }
    Bytes body;
    const std::uint8_t enc = is_ascii(text) ? kLatin1 : kUtf16;
    body.push_back(enc);
    put_bytes(body, "eng");
    put_string(body, "", enc, true);  // short content description
    put_string(body, text, enc, false);
    put_frame(out, "COMM", body);
}

void put_url_frame(Bytes& out, const std::string& url) {
    if (url.empty()) {
        return;
    }
    Bytes body;
    body.push_back(kLatin1);
    put_string(body, "", kLatin1, true);  // description
    put_bytes(body, url);                  // URLs are ISO-8859-1 per spec
    put_frame(out, "WXXX", body);
}

Bytes read_binary_file(const std::string& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in) {
        throw std::runtime_error("Failed to open cover image: " + path);
    }
    Bytes data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
        throw std::runtime_error("Failed to read cover image: " + path);
    }
    return data;
}

std::string image_mime_type(const Bytes& data, const std::string& path) {
    static const std::uint8_t kPng[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (data.size() >= sizeof(kPng) && std::equal(std::begin(kPng), std::end(kPng), data.begin())) {
        return "image/png";
    }
    if (data.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        return "image/jpeg";
    }
    throw std::runtime_error("Cover image must be a JPEG or PNG file: " + path);
}

void put_picture_frame(Bytes& out, const std::string& path) {
    if (path.empty()) {
        return;
    }
    const Bytes image = read_binary_file(path);
    if (image.empty()) {
        throw std::runtime_error("Cover image is empty: " + path);
    }
    Bytes body;
    body.push_back(kLatin1);
    put_string(body, image_mime_type(image, path), kLatin1, true);
    body.push_back(0x03);                 // picture type: front cover
    put_string(body, "", kLatin1, true);  // description
    body.insert(body.end(), image.begin(), image.end());
    put_frame(out, "APIC", body);
}

struct ResolvedChapter {
    std::uint32_t start_ms;
    std::uint32_t end_ms;
    const Chapter* src;
};

std::vector<ResolvedChapter> resolve_chapters(const std::vector<Chapter>& chapters, std::uint32_t duration_ms) {
    std::vector<const Chapter*> sorted;
    for (const auto& c : chapters) {
        if (!std::isfinite(c.start_sec) || c.start_sec < 0 || !std::isfinite(c.end_sec)) {
            throw std::runtime_error("Chapter '" + c.title + "' has an invalid time");
        }
        sorted.push_back(&c);
    }
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const Chapter* a, const Chapter* b) { return a->start_sec < b->start_sec; });
    if (sorted.size() > 255) {
        throw std::runtime_error("At most 255 chapters are supported in an ID3 table of contents");
    }

    auto to_ms = [](double sec) { return static_cast<std::uint32_t>(std::llround(sec * 1000.0)); };
    std::vector<ResolvedChapter> out;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const Chapter& c = *sorted[i];
        ResolvedChapter r{};
        r.src = &c;
        r.start_ms = to_ms(c.start_sec);
        if (r.start_ms >= duration_ms) {
            throw std::runtime_error("Chapter '" + c.title + "' starts at or after the end of the audio");
        }
        if (c.end_sec > 0) {
            r.end_ms = (std::min)(to_ms(c.end_sec), duration_ms);
        } else if (i + 1 < sorted.size()) {
            r.end_ms = to_ms(sorted[i + 1]->start_sec);
        } else {
            r.end_ms = duration_ms;
        }
        if (r.end_ms <= r.start_ms) {
            throw std::runtime_error("Chapter '" + c.title + "' ends before it starts");
        }
        out.push_back(r);
    }
    return out;
}

void put_chapter_frames(Bytes& out, const std::vector<Chapter>& chapters, std::uint32_t duration_ms) {
    const auto resolved = resolve_chapters(chapters, duration_ms);
    if (resolved.empty()) {
        return;
    }
    auto element_id = [](std::size_t i) { return "chp" + std::to_string(i); };

    // Top-level, ordered table of contents listing every chapter.
    Bytes toc;
    put_string(toc, "toc", kLatin1, true);
    toc.push_back(0x03);  // flags: top-level (0x02) | ordered (0x01)
    toc.push_back(static_cast<std::uint8_t>(resolved.size()));
    for (std::size_t i = 0; i < resolved.size(); ++i) {
        put_string(toc, element_id(i), kLatin1, true);
    }
    put_frame(out, "CTOC", toc);

    for (std::size_t i = 0; i < resolved.size(); ++i) {
        const auto& r = resolved[i];
        Bytes chap;
        put_string(chap, element_id(i), kLatin1, true);
        put_u32be(chap, r.start_ms);
        put_u32be(chap, r.end_ms);
        put_u32be(chap, 0xFFFFFFFFu);  // byte offsets unused: times are authoritative
        put_u32be(chap, 0xFFFFFFFFu);
        put_text_frame(chap, "TIT2", r.src->title);
        put_url_frame(chap, r.src->url);
        put_frame(out, "CHAP", chap);
    }
}

std::string tag_year(const std::string& year) {
    if (year.size() >= 4 && std::all_of(year.begin(), year.begin() + 4,
                                        [](char c) { return c >= '0' && c <= '9'; })) {
        return year.substr(0, 4);  // TYER is exactly four digits in v2.3
    }
    return year;
}

Bytes build_id3v23_tag(const PodcastMetadata& meta, std::uint32_t duration_ms) {
    Bytes frames;
    put_text_frame(frames, "TIT2", meta.title);
    put_text_frame(frames, "TPE1", meta.artist);
    put_text_frame(frames, "TALB", meta.album);
    put_text_frame(frames, "TCON", meta.genre);
    put_text_frame(frames, "TYER", tag_year(meta.year));
    put_text_frame(frames, "TRCK", meta.track);
    put_text_frame(frames, "TLEN", std::to_string(duration_ms));
    put_comment_frame(frames, meta.comment);
    put_picture_frame(frames, meta.cover_image_path);
    put_chapter_frames(frames, meta.chapters, duration_ms);

    // Padding lets tag editors rewrite fields in place without moving audio.
    constexpr std::size_t kPadding = 1024;
    const std::size_t body_size = frames.size() + kPadding;
    if (body_size >= (1u << 28)) {
        throw std::runtime_error("ID3 tag too large (cover image too big?)");
    }

    Bytes tag;
    tag.reserve(10 + body_size);
    put_bytes(tag, "ID3");
    tag.push_back(3);  // v2.3
    tag.push_back(0);  // revision
    tag.push_back(0);  // flags: no unsynchronisation, no extended header
    put_synchsafe(tag, static_cast<std::uint32_t>(body_size));
    tag.insert(tag.end(), frames.begin(), frames.end());
    tag.resize(tag.size() + kPadding, 0);
    return tag;
}

void write_file_atomically(const std::string& path, const Bytes& head, const Bytes& body, std::size_t body_offset) {
    namespace fs = std::filesystem;
    const fs::path final_path(path);
    const fs::path tmp_path = final_path.parent_path() / (final_path.filename().string() + ".tmp");
    std::error_code ec;
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("Failed to create MP3 file: " + path);
        }
        out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
        out.write(reinterpret_cast<const char*>(body.data() + body_offset),
                  static_cast<std::streamsize>(body.size() - body_offset));
        out.flush();
        if (!out) {
            out.close();
            fs::remove(tmp_path, ec);
            throw std::runtime_error("Failed while writing MP3 file: " + path);
        }
    }

    fs::rename(tmp_path, final_path, ec);
    if (ec) {
        // Some platforms refuse rename onto an existing file; fall back to
        // replace, then clean up the temp on failure.
        fs::remove(final_path, ec);
        fs::rename(tmp_path, final_path, ec);
        if (ec) {
            std::error_code ignore;
            fs::remove(tmp_path, ignore);
            throw std::runtime_error("Failed to commit MP3 file: " + ec.message());
        }
    }
}

}  // namespace

namespace {

void export_mp3_refs(const std::string& path, const std::vector<const std::vector<float>*>& channels,
                     int sample_rate, const PodcastMetadata& meta, const Mp3Config& config) {
    if (channels.empty() || channels.size() > 2) {
        throw std::runtime_error("MP3 export needs one or two channels");
    }
    const auto& samples = *channels.front();
    if (channels.back()->size() != samples.size()) {
        throw std::runtime_error("MP3 export: channel lengths differ");
    }
    if (!is_mp3_sample_rate(sample_rate)) {
        throw std::runtime_error("MP3 export does not support a sample rate of " + std::to_string(sample_rate) +
                                 " Hz (use 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100 or 48000; "
                                 "resample first)");
    }
    if (config.bitrate_kbps < 32 || config.bitrate_kbps > 320) {
        throw std::runtime_error("MP3 bitrate must be between 32 and 320 kbps, got " +
                                 std::to_string(config.bitrate_kbps));
    }
    if (samples.empty()) {
        throw std::runtime_error("No audio to export");
    }

    const double duration_sec = static_cast<double>(samples.size()) / sample_rate;
    if (duration_sec * 1000.0 >= 4294967295.0) {
        throw std::runtime_error("Audio is too long for ID3 chapter times");
    }
    const auto duration_ms = static_cast<std::uint32_t>(std::llround(duration_sec * 1000.0));

    // Build the tag first: a bad cover path or chapter list fails fast,
    // before spending time encoding.
    const Bytes tag = build_id3v23_tag(meta, duration_ms);

    const BitrateRange range = bitrate_range_for(sample_rate);
    const int bitrate = snap_bitrate((std::min)(config.bitrate_kbps, range.max_kbps), range);
    const Bytes mp3 = encode_mp3(channels, sample_rate, bitrate);
    const std::size_t audio_offset = audio_start_offset(mp3);

    write_file_atomically(path, tag, mp3, audio_offset);
}

}  // namespace

void export_mp3(const std::string& path, const std::vector<float>& samples, int sample_rate,
                const PodcastMetadata& meta, const Mp3Config& config) {
    export_mp3_refs(path, {&samples}, sample_rate, meta, config);
}

void export_mp3_channels(const std::string& path, const std::vector<std::vector<float>>& channels, int sample_rate,
                const PodcastMetadata& meta, const Mp3Config& config) {
    std::vector<const std::vector<float>*> refs;
    for (const auto& c : channels) {
        refs.push_back(&c);
    }
    export_mp3_refs(path, refs, sample_rate, meta, config);
}

// ---------------------------------------------------------------------------
// Chapter files.

namespace {

std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

bool all_digits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Parses "SS(.mmm)", "MM:SS(.mmm)" or "HH:MM:SS(.mmm)" into seconds.
// min_parts lets plain-text files insist on at least MM:SS.
bool parse_time(const std::string& text, int min_parts, double& out) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const auto colon = text.find(':', start);
        parts.push_back(text.substr(start, colon - start));
        if (colon == std::string::npos) {
            break;
        }
        start = colon + 1;
    }
    if (static_cast<int>(parts.size()) < min_parts || parts.size() > 3) {
        return false;
    }

    std::string sec_text = parts.back();
    std::string frac_text;
    if (const auto dot = sec_text.find('.'); dot != std::string::npos) {
        frac_text = sec_text.substr(dot + 1);
        sec_text = sec_text.substr(0, dot);
        if (!all_digits(frac_text)) {
            return false;
        }
    }
    if (!all_digits(sec_text)) {
        return false;
    }
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        if (!all_digits(parts[i]) || parts[i].size() > 6) {
            return false;
        }
    }
    if (sec_text.size() > 9) {
        return false;
    }

    double seconds = std::stod(sec_text);
    if (!frac_text.empty()) {
        seconds += std::stod("0." + frac_text);
    }
    if (parts.size() >= 2 && seconds >= 60.0) {
        return false;
    }
    double total = seconds;
    if (parts.size() == 2) {
        total += 60.0 * std::stod(parts[0]);
    } else if (parts.size() == 3) {
        const double minutes = std::stod(parts[1]);
        if (minutes >= 60.0) {
            return false;
        }
        total += 60.0 * minutes + 3600.0 * std::stod(parts[0]);
    }
    out = total;
    return true;
}

// Splits "Title <url>" into title and url.
void split_title_url(const std::string& text, Chapter& chapter) {
    const std::string t = trim(text);
    if (!t.empty() && t.back() == '>') {
        const auto open = t.rfind('<');
        if (open != std::string::npos) {
            chapter.url = trim(t.substr(open + 1, t.size() - open - 2));
            chapter.title = trim(t.substr(0, open));
            return;
        }
    }
    chapter.title = t;
}

std::vector<Chapter> parse_text_chapters(std::istream& in, const std::string& path) {
    std::vector<Chapter> chapters;
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        if (line_no == 1 && line.size() >= 3 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            line.erase(0, 3);  // UTF-8 BOM
        }
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') {
            continue;
        }
        const auto space = t.find_first_of(" \t");
        const std::string time_text = t.substr(0, space);
        Chapter c;
        if (!parse_time(time_text, 2, c.start_sec)) {
            throw std::runtime_error(path + ":" + std::to_string(line_no) + ": expected \"HH:MM:SS(.mmm) Title\", got \"" +
                                     t + "\"");
        }
        if (space != std::string::npos) {
            split_title_url(t.substr(space + 1), c);
        }
        chapters.push_back(std::move(c));
    }
    return chapters;
}

double json_time(const nlohmann::json& value, const std::string& where) {
    if (value.is_number()) {
        const double v = value.get<double>();
        if (std::isfinite(v) && v >= 0) {
            return v;
        }
    } else if (value.is_string()) {
        double v = 0;
        if (parse_time(trim(value.get<std::string>()), 1, v)) {
            return v;
        }
    }
    throw std::runtime_error(where + ": invalid time " + value.dump());
}

std::vector<Chapter> parse_json_chapters(std::istream& in, const std::string& path) {
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(in);
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error(path + ": invalid JSON: " + e.what());
    }
    const nlohmann::json* list = nullptr;
    if (root.is_array()) {
        list = &root;
    } else if (root.is_object() && root.contains("chapters") && root["chapters"].is_array()) {
        list = &root["chapters"];
    } else {
        throw std::runtime_error(path + ": expected an object with a \"chapters\" array");
    }

    std::vector<Chapter> chapters;
    for (std::size_t i = 0; i < list->size(); ++i) {
        const auto& item = (*list)[i];
        const std::string where = path + ": chapter " + std::to_string(i + 1);
        if (!item.is_object() || !item.contains("startTime")) {
            throw std::runtime_error(where + ": missing \"startTime\"");
        }
        Chapter c;
        c.start_sec = json_time(item["startTime"], where);
        if (item.contains("endTime")) {
            c.end_sec = json_time(item["endTime"], where);
        }
        if (item.contains("title")) {
            if (!item["title"].is_string()) {
                throw std::runtime_error(where + ": \"title\" must be a string");
            }
            c.title = item["title"].get<std::string>();
        }
        for (const char* key : {"url", "href"}) {
            if (item.contains(key) && item[key].is_string()) {
                c.url = item[key].get<std::string>();
                break;
            }
        }
        chapters.push_back(std::move(c));
    }
    return chapters;
}

std::string format_chapter_time(double sec) {
    long long total_ms = std::llround((std::max)(0.0, sec) * 1000.0);
    const long long ms = total_ms % 1000;
    total_ms /= 1000;
    const long long seconds = total_ms % 60;
    total_ms /= 60;
    const long long minutes = total_ms % 60;
    const long long hours = total_ms / 60;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld.%03lld", hours, minutes, seconds, ms);
    return buf;
}

}  // namespace

std::vector<Chapter> load_chapters(const std::string& path) {
    namespace fs = std::filesystem;
    const fs::path p(path);
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Failed to open chapters file: " + path);
    }
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });

    auto chapters = ext == ".json" ? parse_json_chapters(in, path) : parse_text_chapters(in, path);
    std::stable_sort(chapters.begin(), chapters.end(),
                     [](const Chapter& a, const Chapter& b) { return a.start_sec < b.start_sec; });
    return chapters;
}

void save_chapters_txt(const std::string& path, const std::vector<Chapter>& chapters) {
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Failed to write chapters file: " + path);
    }
    for (const auto& c : chapters) {
        out << format_chapter_time(c.start_sec);
        if (!c.title.empty()) {
            out << ' ' << c.title;
        }
        if (!c.url.empty()) {
            out << " <" << c.url << '>';
        }
        out << '\n';
    }
    out.flush();
    if (!out) {
        throw std::runtime_error("Failed while writing chapters file: " + path);
    }
}

}  // namespace audio_core
