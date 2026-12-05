#include "catch_common.hpp"

#include "audio_core/PodcastExport.hpp"

#include <sndfile.h>

#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<std::uint8_t>;

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& name) : path(fs::temp_directory_path() / name) {
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string file(const std::string& name) const { return (path / name).string(); }
};

Bytes read_all(const std::string& path) {
    std::ifstream in(fs::path(path), std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_text(const std::string& path, const std::string& text) {
    std::ofstream out(fs::path(path), std::ios::binary);
    out << text;
}

std::vector<float> sine(int sample_rate, double seconds, double freq = 440.0, double amp = 0.5) {
    std::vector<float> s(static_cast<std::size_t>(sample_rate * seconds));
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<float>(amp * std::sin(2.0 * M_PI * freq * static_cast<double>(i) / sample_rate));
    }
    return s;
}

double rms(const std::vector<float>& s) {
    double acc = 0;
    for (float v : s) {
        acc += static_cast<double>(v) * v;
    }
    return s.empty() ? 0.0 : std::sqrt(acc / static_cast<double>(s.size()));
}

// --- minimal ID3v2.3 reader -------------------------------------------------

std::uint32_t be32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
}

std::uint32_t synchsafe(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 21) | (std::uint32_t(p[1]) << 14) | (std::uint32_t(p[2]) << 7) | p[3];
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Decodes an ID3 text frame body (encoding byte + string) to UTF-8.
std::string decode_text(const Bytes& body) {
    REQUIRE(!body.empty());
    const std::uint8_t enc = body[0];
    if (enc == 0) {
        std::string s(body.begin() + 1, body.end());
        return s.substr(0, s.find('\0'));
    }
    REQUIRE(enc == 1);
    REQUIRE(body.size() >= 3);
    const bool le = body[1] == 0xFF && body[2] == 0xFE;
    REQUIRE((le || (body[1] == 0xFE && body[2] == 0xFF)));
    std::string out;
    for (std::size_t i = 3; i + 1 < body.size(); i += 2) {
        std::uint32_t u = le ? (body[i] | (body[i + 1] << 8)) : ((body[i] << 8) | body[i + 1]);
        if (u == 0) {
            break;
        }
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < body.size()) {
            const std::uint32_t lo = le ? (body[i + 2] | (body[i + 3] << 8)) : ((body[i + 2] << 8) | body[i + 3]);
            u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            i += 2;
        }
        append_utf8(out, u);
    }
    return out;
}

struct Frame {
    std::string id;
    Bytes body;
};

std::vector<Frame> parse_frames(const std::uint8_t* p, std::size_t len) {
    std::vector<Frame> frames;
    std::size_t pos = 0;
    while (pos + 10 <= len && p[pos] != 0) {
        Frame f;
        f.id.assign(reinterpret_cast<const char*>(p + pos), 4);
        const std::uint32_t size = be32(p + pos + 4);
        REQUIRE(pos + 10 + size <= len);
        f.body.assign(p + pos + 10, p + pos + 10 + size);
        frames.push_back(std::move(f));
        pos += 10 + size;
    }
    return frames;
}

struct Chap {
    std::string id;
    std::uint32_t start_ms = 0;
    std::uint32_t end_ms = 0;
    std::string title;
    std::string url;
};

struct Tag {
    std::size_t total_size = 0;  // header + body
    std::map<std::string, Bytes> frames;  // first occurrence of each id
    std::vector<std::string> toc_children;
    std::uint8_t toc_flags = 0;
    int toc_count = 0;
    std::vector<Chap> chapters;
};

Tag parse_tag(const Bytes& file) {
    REQUIRE(file.size() > 10);
    REQUIRE(std::string(file.begin(), file.begin() + 3) == "ID3");
    REQUIRE(file[3] == 3);
    REQUIRE(file[5] == 0);
    Tag tag;
    const std::uint32_t size = synchsafe(&file[6]);
    tag.total_size = 10 + size;
    REQUIRE(tag.total_size <= file.size());
    for (auto& f : parse_frames(file.data() + 10, size)) {
        if (f.id == "CTOC") {
            ++tag.toc_count;
            std::size_t i = 0;
            while (f.body[i] != 0) ++i;
            REQUIRE(std::string(f.body.begin(), f.body.begin() + static_cast<std::ptrdiff_t>(i)) == "toc");
            tag.toc_flags = f.body[i + 1];
            const int count = f.body[i + 2];
            i += 3;
            for (int c = 0; c < count; ++c) {
                std::string child;
                while (f.body[i] != 0) child += static_cast<char>(f.body[i++]);
                ++i;
                tag.toc_children.push_back(child);
            }
        } else if (f.id == "CHAP") {
            Chap c;
            std::size_t i = 0;
            while (f.body[i] != 0) c.id += static_cast<char>(f.body[i++]);
            ++i;
            c.start_ms = be32(&f.body[i]);
            c.end_ms = be32(&f.body[i + 4]);
            REQUIRE(be32(&f.body[i + 8]) == 0xFFFFFFFFu);
            i += 16;
            for (auto& sub : parse_frames(f.body.data() + i, f.body.size() - i)) {
                if (sub.id == "TIT2") {
                    c.title = decode_text(sub.body);
                } else if (sub.id == "WXXX") {
                    REQUIRE(sub.body[0] == 0);
                    REQUIRE(sub.body[1] == 0);  // empty description
                    c.url.assign(sub.body.begin() + 2, sub.body.end());
                }
            }
            tag.chapters.push_back(c);
        } else if (!tag.frames.count(f.id)) {
            tag.frames[f.id] = f.body;
        }
    }
    return tag;
}

std::string text_of(const Tag& tag, const std::string& id) {
    auto it = tag.frames.find(id);
    REQUIRE(it != tag.frames.end());
    return decode_text(it->second);
}

int mpeg1_layer3_bitrate(std::uint8_t header_byte2) {
    static const int kTable[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, -1};
    return kTable[header_byte2 >> 4];
}

struct Decoded {
    int sample_rate = 0;
    int format = 0;
    std::vector<float> samples;
};

Decoded decode(const std::string& path) {
    SF_INFO info{};
    SNDFILE* f = sf_open(path.c_str(), SFM_READ, &info);
    REQUIRE(f != nullptr);
    Decoded d;
    d.sample_rate = info.samplerate;
    d.format = info.format;
    std::vector<float> buf(4096 * static_cast<std::size_t>(info.channels));
    for (;;) {
        const sf_count_t got = sf_readf_float(f, buf.data(), 4096);
        if (got <= 0) break;
        for (sf_count_t i = 0; i < got; ++i) d.samples.push_back(buf[static_cast<std::size_t>(i * info.channels)]);
    }
    sf_close(f);
    return d;
}

const std::uint8_t kTinyPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00,
    0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
    0x0D, 0x0A, 0x2D, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};

}  // namespace

TEST_CASE("export_mp3 writes one ID3v2.3 tag with chapters and decodable audio", "[podcast][mp3]") {
    const int sample_rate = GENERATE(44100, 48000);
    TempDir dir("audio_tool_podcast_" + std::to_string(sample_rate));

    const double seconds = 3.0;
    const auto samples = sine(sample_rate, seconds);

    audio_core::PodcastMetadata meta;
    meta.title = "Episode 7";
    meta.artist = "The Hosts";
    meta.album = "My Show";
    meta.year = "2026-12-05";
    meta.track = "7";
    meta.comment = "Show notes";
    // Unsorted on purpose, middle chapter has no end and an explicit URL.
    meta.chapters = {
        {1.25, 0, "Main topic", "https://example.com/topic"},
        {0.0, 0, "Intro", ""},
        {2.5, 0, "Outro", ""},
    };

    const std::string path = dir.file("episode.mp3");
    audio_core::export_mp3(path, samples, sample_rate, meta);
    REQUIRE_FALSE(fs::exists(path + ".tmp"));

    const Bytes file = read_all(path);
    const Tag tag = parse_tag(file);

    CHECK(text_of(tag, "TIT2") == "Episode 7");
    CHECK(text_of(tag, "TPE1") == "The Hosts");
    CHECK(text_of(tag, "TALB") == "My Show");
    CHECK(text_of(tag, "TCON") == "Podcast");
    CHECK(text_of(tag, "TYER") == "2026");
    CHECK(text_of(tag, "TRCK") == "7");
    CHECK(text_of(tag, "TLEN") == "3000");
    REQUIRE(tag.frames.count("COMM"));
    CHECK(tag.frames.count("APIC") == 0);

    REQUIRE(tag.toc_count == 1);
    CHECK(tag.toc_flags == 0x03);
    REQUIRE(tag.toc_children == std::vector<std::string>{"chp0", "chp1", "chp2"});
    REQUIRE(tag.chapters.size() == 3);
    CHECK(tag.chapters[0].id == "chp0");
    CHECK(tag.chapters[0].title == "Intro");
    CHECK(tag.chapters[0].start_ms == 0);
    CHECK(tag.chapters[0].end_ms == 1250);
    CHECK(tag.chapters[1].title == "Main topic");
    CHECK(tag.chapters[1].start_ms == 1250);
    CHECK(tag.chapters[1].end_ms == 2500);
    CHECK(tag.chapters[1].url == "https://example.com/topic");
    CHECK(tag.chapters[2].title == "Outro");
    CHECK(tag.chapters[2].start_ms == 2500);
    CHECK(tag.chapters[2].end_ms == 3000);

    // Exactly one tag: MPEG frame sync right after it, no second "ID3", no ID3v1 trailer.
    REQUIRE(file.size() > tag.total_size + 4);
    CHECK(file[tag.total_size] == 0xFF);
    CHECK((file[tag.total_size + 1] & 0xE0) == 0xE0);
    CHECK((file[tag.total_size + 1] & 0x18) == 0x18);  // MPEG-1
    CHECK((file[tag.total_size + 1] & 0x06) == 0x02);  // Layer III
    CHECK(mpeg1_layer3_bitrate(file[tag.total_size + 2]) == 96);
    CHECK(std::string(file.end() - 128, file.end() - 125) != "TAG");

    const Decoded d = decode(path);
    CHECK((d.format & SF_FORMAT_TYPEMASK) == SF_FORMAT_MPEG);
    CHECK(d.sample_rate == sample_rate);
    const double decoded_seconds = static_cast<double>(d.samples.size()) / d.sample_rate;
    CHECK(decoded_seconds == Approx(seconds).margin(0.1));
    CHECK(rms(d.samples) == Approx(rms(samples)).epsilon(0.1));
}

TEST_CASE("export_mp3 honours the requested CBR bitrate", "[podcast][mp3]") {
    TempDir dir("audio_tool_podcast_bitrate");
    const auto samples = sine(44100, 1.0);
    for (int kbps : {64, 128, 192, 320}) {
        const std::string path = dir.file("b" + std::to_string(kbps) + ".mp3");
        audio_core::Mp3Config cfg;
        cfg.bitrate_kbps = kbps;
        audio_core::export_mp3(path, samples, 44100, {}, cfg);
        const Bytes file = read_all(path);
        const Tag tag = parse_tag(file);
        CHECK(mpeg1_layer3_bitrate(file[tag.total_size + 2]) == kbps);
    }
}

TEST_CASE("export_mp3 embeds cover art and Unicode text", "[podcast][mp3]") {
    TempDir dir("audio_tool_podcast_unicode");
    const std::string cover = dir.file("cover.png");
    {
        std::ofstream out(fs::path(cover), std::ios::binary);
        out.write(reinterpret_cast<const char*>(kTinyPng), sizeof(kTinyPng));
    }

    audio_core::PodcastMetadata meta;
    meta.title = u8"Épisode — Größe 日本語 \U0001F399";
    meta.artist = u8"Björk";
    meta.cover_image_path = cover;
    meta.chapters = {{0.0, 0, u8"Café", ""}};

    const std::string path = dir.file("unicode.mp3");
    audio_core::export_mp3(path, sine(48000, 2.0), 48000, meta);

    const Bytes file = read_all(path);
    const Tag tag = parse_tag(file);
    CHECK(text_of(tag, "TIT2") == meta.title);
    CHECK(text_of(tag, "TPE1") == meta.artist);
    CHECK(tag.frames.at("TIT2")[0] == 1);  // UTF-16 with BOM
    REQUIRE(tag.chapters.size() == 1);
    CHECK(tag.chapters[0].title == meta.chapters[0].title);
    CHECK(tag.chapters[0].end_ms == 2000);

    REQUIRE(tag.frames.count("APIC"));
    const Bytes& apic = tag.frames.at("APIC");
    const std::string mime = "image/png";
    REQUIRE(apic.size() == 1 + mime.size() + 3 + sizeof(kTinyPng));
    CHECK(apic[0] == 0);
    CHECK(std::string(apic.begin() + 1, apic.begin() + 1 + static_cast<std::ptrdiff_t>(mime.size())) == mime);
    CHECK(apic[1 + mime.size()] == 0);
    CHECK(apic[2 + mime.size()] == 3);  // front cover
    CHECK(Bytes(apic.end() - sizeof(kTinyPng), apic.end()) == Bytes(std::begin(kTinyPng), std::end(kTinyPng)));
}

TEST_CASE("export_mp3 rejects unsupported input", "[podcast][mp3]") {
    TempDir dir("audio_tool_podcast_errors");
    const std::string path = dir.file("bad.mp3");
    audio_core::PodcastMetadata meta;

    CHECK_THROWS_WITH(audio_core::export_mp3(path, sine(96000, 1.0), 96000, meta),
                      Catch::Matchers::ContainsSubstring("96000"));
    audio_core::Mp3Config cfg;
    cfg.bitrate_kbps = 500;
    CHECK_THROWS_AS(audio_core::export_mp3(path, sine(44100, 1.0), 44100, meta, cfg), std::runtime_error);

    meta.cover_image_path = dir.file("missing.png");
    CHECK_THROWS_AS(audio_core::export_mp3(path, sine(44100, 1.0), 44100, meta), std::runtime_error);

    meta.cover_image_path.clear();
    meta.chapters = {{5.0, 0, "Too late", ""}};
    CHECK_THROWS_AS(audio_core::export_mp3(path, sine(44100, 1.0), 44100, meta), std::runtime_error);
    CHECK_FALSE(fs::exists(path));
}

TEST_CASE("load_chapters parses plain-text chapter lists", "[podcast][chapters]") {
    TempDir dir("audio_tool_chapters_txt");
    const std::string path = dir.file("chapters.txt");
    write_text(path,
               "\xEF\xBB\xBF# Episode 7 chapters\r\n"
               "\r\n"
               "01:02:03.500 Deep dive <https://example.com/x>\r\n"
               "00:00:00 Intro\n"
               "5:30 Middle part\n");
    const auto chapters = audio_core::load_chapters(path);
    REQUIRE(chapters.size() == 3);
    CHECK(chapters[0].start_sec == Approx(0.0));
    CHECK(chapters[0].title == "Intro");
    CHECK(chapters[1].start_sec == Approx(330.0));
    CHECK(chapters[1].title == "Middle part");
    CHECK(chapters[2].start_sec == Approx(3723.5));
    CHECK(chapters[2].title == "Deep dive");
    CHECK(chapters[2].url == "https://example.com/x");

    const std::string bad = dir.file("bad.txt");
    write_text(bad, "00:00 Intro\n# fine\nten past Title\n");
    CHECK_THROWS_WITH(audio_core::load_chapters(bad), Catch::Matchers::ContainsSubstring(":3:"));
    write_text(bad, "00:75 Bad seconds\n");
    CHECK_THROWS_WITH(audio_core::load_chapters(bad), Catch::Matchers::ContainsSubstring(":1:"));
}

TEST_CASE("load_chapters parses Podlove Simple Chapters JSON", "[podcast][chapters]") {
    TempDir dir("audio_tool_chapters_json");
    const std::string path = dir.file("chapters.JSON");
    write_text(path, R"({"version":"1.2.0","chapters":[
        {"startTime": "00:01:30.250", "title": "Second", "url": "https://example.com"},
        {"startTime": 0, "title": "First"},
        {"startTime": 120.5, "endTime": 150, "title": "Third"}
    ]})");
    const auto chapters = audio_core::load_chapters(path);
    REQUIRE(chapters.size() == 3);
    CHECK(chapters[0].title == "First");
    CHECK(chapters[1].start_sec == Approx(90.25));
    CHECK(chapters[1].url == "https://example.com");
    CHECK(chapters[2].start_sec == Approx(120.5));
    CHECK(chapters[2].end_sec == Approx(150.0));

    const std::string bad = dir.file("bad.json");
    write_text(bad, R"({"chapters":[{"startTime": 0, "title": "ok"}, {"startTime": "soon", "title": "x"}]})");
    CHECK_THROWS_WITH(audio_core::load_chapters(bad), Catch::Matchers::ContainsSubstring("chapter 2"));
    write_text(bad, "{not json");
    CHECK_THROWS_AS(audio_core::load_chapters(bad), std::runtime_error);
}

TEST_CASE("save_chapters_txt round-trips through load_chapters", "[podcast][chapters]") {
    TempDir dir("audio_tool_chapters_roundtrip");
    const std::vector<audio_core::Chapter> chapters = {
        {0.0, 0, "Intro", ""},
        {65.125, 0, u8"Café talk", "https://example.com/cafe"},
        {3725.999, 0, "Wrap-up", ""},
    };
    const std::string path = dir.file("out.txt");
    audio_core::save_chapters_txt(path, chapters);

    std::ifstream in{fs::path(path)};
    std::string first;
    std::getline(in, first);
    CHECK(first == "00:00:00.000 Intro");

    const auto loaded = audio_core::load_chapters(path);
    REQUIRE(loaded.size() == chapters.size());
    for (std::size_t i = 0; i < chapters.size(); ++i) {
        CHECK(loaded[i].start_sec == Approx(chapters[i].start_sec).margin(0.0005));
        CHECK(loaded[i].title == chapters[i].title);
        CHECK(loaded[i].url == chapters[i].url);
    }
}
