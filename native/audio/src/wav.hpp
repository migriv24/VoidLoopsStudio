/*
 * wav.hpp — audio files at the library's edge. Internal.
 *
 * WAV is first-party (PCM 8/16/24/32, float 32/64, WAVE_FORMAT_EXTENSIBLE),
 * read as mono at the file's own rate; the engine resamples when it plays.
 * Other formats (FLAC, MP3) decode through the compatibility layer when it is
 * compiled in (VLS_COMPAT_MINIAUDIO). Ogg Vorbis — most of LMMS's library — is
 * not decodable natively yet; the Python reference decodes it through ffmpeg.
 */
#pragma once

#include "program.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace vls {

/* A path as UTF-8 bytes in a std::string (C++20 made u8string() a char8_t string). */
inline std::string path_utf8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

/* UTF-8 bytes as a path (std::filesystem::u8path is deprecated in C++20). */
inline std::filesystem::path utf8_path(const std::string& s) {
    return std::filesystem::path(reinterpret_cast<const char8_t*>(s.c_str()));
}

bool read_wav(const std::string& path, Sample& out, std::string& err);
/* Write interleaved float frames as 16-bit PCM (`channels` 1 or 2). */
bool write_wav(const std::string& path, const std::vector<float>& interleaved, int channels,
               int sample_rate, std::string& err);

/* Any file this build can decode, by extension. */
bool read_audio_file(const std::string& path, Sample& out, std::string& err);

#ifdef VLS_COMPAT_MINIAUDIO
bool decode_with_miniaudio(const std::string& path, Sample& out, std::string& err);
#endif

} // namespace vls
