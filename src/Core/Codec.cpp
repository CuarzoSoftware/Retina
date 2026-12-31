#include <Core/Codec.h>
#include <CZ/skia/codec/SkCodec.h>
#include <CZ/skia/codec/SkEncodedImageFormat.h>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/modules/svg/include/SkSVGTypes.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkStream.h>
#include <CZ/skia/encode/SkJpegEncoder.h>
#include <CZ/skia/encode/SkPngEncoder.h>
#include <CZ/skia/encode/SkWebpEncoder.h>
#include <CZ/skia/modules/svg/include/SkSVGDOM.h>
#include <CZ/skia/modules/svg/include/SkSVGSVG.h>
#include <CZ/AK/AKApp.h>
#include <CZ/Core/Utils/CZStringUtils.h>
#include <CZ/Core/Utils/CZFileUtils.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace CZ;

namespace RT
{

const std::vector<FormatInfo> &Formats() noexcept
{
    static const std::vector<FormatInfo> formats {
        { Format::PNG,  "PNG",  "png",  "image/png",       false },
        { Format::JPEG, "JPEG", "jpg",  "image/jpeg",      true  },
        { Format::WebP, "WebP", "webp", "image/webp",      true  },
        { Format::PDF,  "PDF",  "pdf",  "application/pdf", false },
    };
    return formats;
}

const FormatInfo &Info(Format format) noexcept
{
    for (const auto &info : Formats())
        if (info.format == format)
            return info;

    return Formats().front();
}

std::optional<Format> WritableFormat(const fs::path &path) noexcept
{
    const std::string ext { CZStringUtils::Lower(path.extension().string()) };

    if (ext == ".png")
        return Format::PNG;

    if (ext == ".jpg" || ext == ".jpeg" || ext == ".jpe" || ext == ".jfif")
        return Format::JPEG;

    if (ext == ".webp")
        return Format::WebP;

    return std::nullopt;
}

static const char *KindOf(SkEncodedImageFormat format) noexcept
{
    switch (format)
    {
    case SkEncodedImageFormat::kPNG:  return "PNG image";
    case SkEncodedImageFormat::kJPEG: return "JPEG image";
    case SkEncodedImageFormat::kWEBP: return "WebP image";
    case SkEncodedImageFormat::kBMP:  return "BMP image";
    case SkEncodedImageFormat::kICO:  return "Windows icon";
    case SkEncodedImageFormat::kWBMP: return "WBMP image";
    case SkEncodedImageFormat::kGIF:  return "GIF image";
    default:                          return "Image";
    }
}

static bool DecodeSvg(sk_sp<SkData> data, SkBitmap &bitmap, std::string &error) noexcept
{
    SkMemoryStream stream { data };
    auto dom { SkSVGDOM::Builder().setFontManager(AKApp::Get() ? AKApp::Get()->fontManager() : nullptr).make(stream) };

    if (!dom)
    {
        error = "The SVG file couldn't be read.";
        return false;
    }

    // Its size: width and height in pixels, else its view box, else a square
    SkSize size { SkSize::MakeEmpty() };
    const SkSVGSVG *root { dom->getRoot() };
    const auto pixels { [](const SkSVGLength &l) -> float {
        return (l.unit() == SkSVGLength::Unit::kNumber || l.unit() == SkSVGLength::Unit::kPX) ? l.value() : 0.f;
    } };

    if (root)
    {
        size = SkSize::Make(pixels(root->getWidth()), pixels(root->getHeight()));

        if (size.isEmpty() && root->getViewBox().isValid())
            size = SkSize::Make(root->getViewBox()->width(), root->getViewBox()->height());
    }

    if (size.isEmpty())
        size = SkSize::Make(1024.f, 1024.f);

    // Small drawings (icons) rendered bigger: crisp when zoomed to fit
    const float scale { std::clamp(1024.f / std::max(size.width(), size.height()), 1.f, 8.f) };
    const SkISize dimensions { SkISize::Make(int(std::ceil(size.width() * scale)), int(std::ceil(size.height() * scale))) };

    if (!bitmap.tryAllocPixels(SkImageInfo::Make(dimensions, kRGBA_8888_SkColorType, kPremul_SkAlphaType)))
    {
        error = "Not enough memory to show the drawing.";
        return false;
    }

    bitmap.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas { bitmap };
    canvas.scale(scale, scale);
    dom->setContainerSize(size);
    dom->render(&canvas);
    return true;
}

bool DecodeData(sk_sp<SkData> data, SkBitmap &bitmap, std::string &kind, std::string &error) noexcept
{
    if (!data || data->size() == 0)
    {
        error = "The file is empty.";
        return false;
    }

    auto codec { SkCodec::MakeFromData(data) };

    if (!codec)
    {
        // Not a raster format: an SVG drawing?
        const std::string_view head { static_cast<const char*>(data->data()), std::min<size_t>(data->size(), 4096) };

        if (head.find("<svg") != std::string_view::npos)
        {
            kind = "SVG drawing";
            return DecodeSvg(data, bitmap, error);
        }

        error = "The file isn't a picture Retina can open, or it's damaged.";
        return false;
    }

    kind = KindOf(codec->getEncodedFormat());
    const SkImageInfo info { codec->getInfo().makeColorType(kRGBA_8888_SkColorType).makeAlphaType(kPremul_SkAlphaType)
                                 .makeColorSpace(nullptr) };
    SkBitmap decoded;

    if (!decoded.tryAllocPixels(info))
    {
        error = "Not enough memory to open the picture.";
        return false;
    }

    const auto result { codec->getPixels(decoded.pixmap()) };

    if (result != SkCodec::kSuccess && result != SkCodec::kIncompleteInput && result != SkCodec::kErrorInInput)
    {
        error = "The picture is damaged.";
        return false;
    }

    // Upright (as cameras say it was held)
    const SkEncodedOrigin origin { codec->getOrigin() };

    if (origin == kTopLeft_SkEncodedOrigin)
    {
        bitmap = decoded;
        return true;
    }

    const SkISize size { SkEncodedOriginSwapsWidthHeight(origin) ? SkISize::Make(info.height(), info.width()) : info.dimensions() };

    if (!bitmap.tryAllocPixels(info.makeDimensions(size)))
    {
        error = "Not enough memory to open the picture.";
        return false;
    }

    bitmap.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas { bitmap };
    canvas.concat(SkEncodedOriginToMatrix(origin, size.width(), size.height()));
    canvas.drawImage(decoded.asImage(), 0.f, 0.f);
    return true;
}

bool Decode(const fs::path &path, SkBitmap &bitmap, std::string &kind, std::string &error) noexcept
{
    auto data { SkData::MakeFromFileName(path.c_str()) };

    if (!data)
    {
        error = std::string("The file couldn't be read: ") + strerror(errno) + ".";
        return false;
    }

    return DecodeData(std::move(data), bitmap, kind, error);
}

sk_sp<SkData> Encode(const SkPixmap &pixmap, Format format, float quality) noexcept
{
    SkDynamicMemoryWStream stream;
    bool ok { false };

    switch (format)
    {
    case Format::PNG:
        ok = SkPngEncoder::Encode(&stream, pixmap, {});
        break;
    case Format::JPEG:
    {
        SkJpegEncoder::Options options;
        options.fQuality = std::clamp(int(std::lround(quality * 100.f)), 0, 100);
        options.fAlphaOption = SkJpegEncoder::AlphaOption::kBlendOnBlack;

        // JPEG has no transparency: over white, like Preview
        SkBitmap opaque;

        if (!opaque.tryAllocPixels(pixmap.info().makeAlphaType(kOpaque_SkAlphaType)))
            return nullptr;

        opaque.eraseColor(SK_ColorWHITE);
        SkCanvas canvas { opaque };
        SkBitmap src;
        src.installPixels(pixmap);
        canvas.drawImage(src.asImage(), 0.f, 0.f);
        ok = SkJpegEncoder::Encode(&stream, opaque.pixmap(), options);
        break;
    }
    case Format::WebP:
    {
        SkWebpEncoder::Options options;
        options.fQuality = std::clamp(quality * 100.f, 0.f, 100.f);
        options.fCompression = quality >= 1.f ? SkWebpEncoder::Compression::kLossless : SkWebpEncoder::Compression::kLossy;
        ok = SkWebpEncoder::Encode(&stream, pixmap, options);
        break;
    }
    case Format::PDF:
        break;
    }

    return ok ? stream.detachAsData() : nullptr;
}

bool WriteFile(const fs::path &path, const void *data, size_t size, std::string &error) noexcept
{
    std::string reason;

    if (CZFileUtils::Write(path, { static_cast<const char*>(data), size }, { .sync = true }, &reason))
        return true;

    error = "The file couldn't be written: " + reason + ".";
    return false;
}

}
