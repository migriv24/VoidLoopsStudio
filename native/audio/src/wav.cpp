/* wav.cpp — see wav.hpp. */
#include "wav.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace vls {
namespace {

uint32_t u32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
uint16_t u16(const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

std::string lower_ext(const std::string& path) {
    std::string e = std::filesystem::path(path).extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return e;
}

} // namespace

bool read_wav(const std::string& path, Sample& out, std::string& err) {
    std::ifstream in(utf8_path(path), std::ios::binary);
    if (!in) { err = "cannot open '" + path + "'"; return false; }
    std::vector<unsigned char> b((std::istreambuf_iterator<char>(in)), {});
    if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) || std::memcmp(b.data() + 8, "WAVE", 4)) {
        err = "'" + path + "' is not a RIFF/WAVE file";
        return false;
    }
    int fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    const unsigned char* data = nullptr;
    size_t data_len = 0;
    size_t pos = 12;
    while (pos + 8 <= b.size()) {
        const unsigned char* c = b.data() + pos;
        uint32_t len = u32(c + 4);
        size_t body = pos + 8;
        if (body + len > b.size()) len = (uint32_t)(b.size() - body);   // tolerate a truncated last chunk
        if (!std::memcmp(c, "fmt ", 4) && len >= 16) {
            fmt = u16(b.data() + body);
            ch = u16(b.data() + body + 2);
            rate = u32(b.data() + body + 4);
            bits = u16(b.data() + body + 14);
            if (fmt == 0xFFFE && len >= 26) fmt = u16(b.data() + body + 24);   // the sub-format's first word
        } else if (!std::memcmp(c, "data", 4)) {
            data = b.data() + body;
            data_len = len;
        }
        pos = body + len + (len & 1);
    }
    if (!data || ch <= 0 || rate == 0) { err = "'" + path + "' has no fmt or data chunk"; return false; }
    const int bytes = bits / 8;
    if (bytes <= 0) { err = "'" + path + "': " + std::to_string(bits) + "-bit samples"; return false; }
    const size_t frames = data_len / (size_t)(bytes * ch);
    out.rate = (int)rate;
    out.data.assign(frames, 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        double acc = 0;
        for (int c = 0; c < ch; ++c) {
            const unsigned char* s = data + (i * ch + c) * bytes;
            double v = 0;
            if (fmt == 3 && bits == 32) { float f; std::memcpy(&f, s, 4); v = f; }
            else if (fmt == 3 && bits == 64) { double d; std::memcpy(&d, s, 8); v = d; }
            else if (fmt == 1 && bits == 8) v = (s[0] - 128) / 128.0;
            else if (fmt == 1 && bits == 16) v = (int16_t)u16(s) / 32768.0;
            else if (fmt == 1 && bits == 24) {
                int32_t x = s[0] | (s[1] << 8) | (s[2] << 16);
                if (x & 0x800000) x |= ~0xFFFFFF;
                v = x / 8388608.0;
            } else if (fmt == 1 && bits == 32) v = (int32_t)u32(s) / 2147483648.0;
            else { err = "'" + path + "': WAV format " + std::to_string(fmt) + " at " +
                         std::to_string(bits) + " bits is not read"; return false; }
            acc += v;
        }
        out.data[i] = (float)(acc / ch);
    }
    return true;
}

bool write_wav(const std::string& path, const std::vector<float>& x, int channels, int rate,
               std::string& err) {
    std::error_code ec;
    auto p = utf8_path(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    if (!o) { err = "cannot write '" + path + "'"; return false; }
    const uint32_t data_len = (uint32_t)(x.size() * 2);
    auto w32 = [&](uint32_t v) { unsigned char b[4] = {(unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24)}; o.write((char*)b, 4); };
    auto w16 = [&](uint16_t v) { unsigned char b[2] = {(unsigned char)v, (unsigned char)(v >> 8)}; o.write((char*)b, 2); };
    o.write("RIFF", 4); w32(36 + data_len); o.write("WAVE", 4);
    o.write("fmt ", 4); w32(16); w16(1); w16((uint16_t)channels); w32((uint32_t)rate);
    w32((uint32_t)(rate * channels * 2)); w16((uint16_t)(channels * 2)); w16(16);
    o.write("data", 4); w32(data_len);
    std::vector<int16_t> pcm(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        pcm[i] = (int16_t)std::lround(std::clamp(x[i], -1.0f, 1.0f) * 32767.0f);
    o.write((const char*)pcm.data(), (std::streamsize)(pcm.size() * 2));
    if (!o) { err = "short write to '" + path + "'"; return false; }
    return true;
}

bool read_audio_file(const std::string& path, Sample& out, std::string& err) {
    const std::string e = lower_ext(path);
    if (e == ".wav" || e == ".wave") return read_wav(path, out, err);
#ifdef VLS_COMPAT_MINIAUDIO
    if (e == ".flac" || e == ".mp3") return decode_with_miniaudio(path, out, err);
#endif
    std::string known = "WAV is";
#ifdef VLS_COMPAT_MINIAUDIO
    known = "WAV, FLAC and MP3 are";
#endif
    err = "'" + path + "': " + (e.empty() ? std::string("no extension") : e) +
          " files are not decodable in this build (" + known +
          "; the Python reference decodes the rest through ffmpeg)";
    return false;
}

} // namespace vls
