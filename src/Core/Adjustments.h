#ifndef RT_ADJUSTMENTS_H
#define RT_ADJUSTMENTS_H

#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkColorFilter.h>
#include <CZ/skia/effects/SkColorMatrix.h>
#include <CZ/skia/core/SkImageFilter.h>
#include <CZ/skia/core/SkRefCnt.h>

namespace RT
{

struct Adjustments;

/// How many of a picture's pixels have each value, per channel (and lightness).
struct Histogram
{
    // Counted in floating point: each value split between its two nearest levels (a picture
    // stretched by its adjustments leaves no gaps, see Of())
    float red[256] {}, green[256] {}, blue[256] {}, luma[256] {};

    /**
     * @brief Of @p bitmap (sampled: at most ~250k pixels), seen through @p adjust's colors.
     *
     * Computed in floating point, not through colorFilter()'s 8-bit tone table: a small change
     * would leave empty levels and spikes. Best with a bitmap that keeps fractions (e.g. a
     * scaled down copy in kRGBA_F16).
     */
    static Histogram Of(const SkBitmap &bitmap, const Adjustments &adjust) noexcept;
    static Histogram Of(const SkBitmap &bitmap) noexcept;
};

/**
 * @brief A picture's color adjustments (Preview's Adjust Color panel).
 *
 * Non-destructive: drawn through filters until the picture is saved or exported, then applied to
 * its pixels. The defaults change nothing (0, but the levels').
 */
struct Adjustments
{
    // Levels (the histogram's handles): what becomes black and white, and the midtones' handle
    // between them (0.5: unchanged, less: brighter, more: darker)
    float blackPoint  { 0.f }; ///< 0…1
    float whitePoint  { 1.f }; ///< 0…1, above blackPoint
    float midtones    { 0.5f }; ///< 0…1, where between them

    float exposure    { 0.f }; ///< Stops, -2…2
    float contrast    { 0.f }; ///< -1…1
    float highlights  { 0.f }; ///< -1…1 (brighter or darker light areas)
    float shadows     { 0.f }; ///< -1…1 (brighter or darker dark areas)
    float saturation  { 0.f }; ///< -1 (gray)…1
    float temperature { 0.f }; ///< -1 (blue)…1 (yellow)
    float tint        { 0.f }; ///< -1 (green)…1 (magenta)
    float sepia       { 0.f }; ///< 0…1
    float sharpness   { 0.f }; ///< -1 (blurred)…1 (sharpened)

    bool identity() const noexcept;
    bool operator==(const Adjustments &) const noexcept = default;

    /// The tone curve (levels, exposure, contrast, highlights, shadows) of a channel value, 0…1.
    float tone(float v) const noexcept;
    bool hasTone() const noexcept;

    /// Saturation, temperature, tint and sepia (identity if none).
    SkColorMatrix colorMatrix() const noexcept;
    bool hasColorMatrix() const noexcept { return saturation != 0.f || temperature != 0.f || tint != 0.f || sepia != 0.f; }

    /// The color changes (nullptr if none).
    sk_sp<SkColorFilter> colorFilter() const noexcept;

    /// Everything, sharpness included (nullptr if nothing changes). @p scale: pixels per page
    /// unit where it's drawn (the sharpness kernel follows the picture's pixels).
    sk_sp<SkImageFilter> imageFilter(float scale = 1.f) const noexcept;

    /// Levels stretching @p histogram's lightness (Preview's Auto Levels): a little of each end clipped.
    void autoLevels(const Histogram &histogram) noexcept;

    /// The temperature and tint that make @p color gray (Preview's eyedropper, next to Tint).
    void neutralize(SkColor color) noexcept;
};

}

#endif
