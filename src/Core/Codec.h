#ifndef RT_CODEC_H
#define RT_CODEC_H

#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkData.h>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace RT
{

/// What pictures are saved or exported as.
enum class Format { PNG, JPEG, WebP, PDF };

struct FormatInfo
{
    Format format;
    const char *name;      ///< "PNG"
    const char *extension; ///< "png"
    const char *mimeType;  ///< "image/png"
    bool quality;          ///< Has a quality setting
};

/// Every format, in the order the Export dialog shows them.
const std::vector<FormatInfo> &Formats() noexcept;
const FormatInfo &Info(Format format) noexcept;

/// The format a file is saved in by its extension, if Retina can write it (not SVG, BMP, ICO...).
std::optional<Format> WritableFormat(const std::filesystem::path &path) noexcept;

/**
 * @brief Reads a picture (PNG, JPEG, WebP, BMP, ICO, WBMP or SVG), upright (its EXIF orientation
 *        applied), as premultiplied RGBA.
 *
 * @param kind Set to what it was ("PNG Image"...).
 */
bool Decode(const std::filesystem::path &path, SkBitmap &bitmap, std::string &kind, std::string &error) noexcept;

/// Reads a picture from memory (e.g. the clipboard).
bool DecodeData(sk_sp<SkData> data, SkBitmap &bitmap, std::string &kind, std::string &error) noexcept;

/// Encodes @p pixmap as @p format (not PDF), @p quality 0…1 where it applies.
sk_sp<SkData> Encode(const SkPixmap &pixmap, Format format, float quality) noexcept;

/// Writes @p data to @p path safely (a temporary file renamed over it).
bool WriteFile(const std::filesystem::path &path, const void *data, size_t size, std::string &error) noexcept;

/// "1.2 MB"
std::string FileSize(uint64_t bytes) noexcept;

}

#endif
