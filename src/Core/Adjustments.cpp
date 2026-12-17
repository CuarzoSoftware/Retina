#include <Core/Adjustments.h>
#include <cstdint>
#include <vector>
#include <CZ/skia/effects/SkColorMatrix.h>
#include <CZ/skia/effects/SkImageFilters.h>
#include <algorithm>
#include <cmath>

namespace RT
{

bool Adjustments::identity() const noexcept
{
    return *this == Adjustments {};
}

bool Adjustments::hasTone() const noexcept
{
    return blackPoint != 0.f || whitePoint != 1.f || midtones != 0.5f || exposure != 0.f || contrast != 0.f || highlights != 0.f || shadows != 0.f;
}

float Adjustments::tone(float v) const noexcept
{
    const float gain { std::exp2(exposure) };
    const float k { contrast >= 0.f ? 1.f + contrast * 2.f : 1.f + contrast * 0.9f };
    const float range { std::max(whitePoint - blackPoint, 1.f / 255.f) };
    const float gamma { std::log(0.5f) / std::log(std::clamp(midtones, 0.01f, 0.99f)) };

    v = std::pow(std::clamp((v - blackPoint) / range, 0.f, 1.f), gamma);
    v *= gain;
    v = std::clamp(v, 0.f, 1.f);
    v += shadows * 0.6f * v * std::pow(1.f - v, 3.f) * 3.f;    // Mostly the darks
    v += highlights * 0.6f * (1.f - v) * std::pow(v, 3.f) * 3.f; // Mostly the lights
    v = (v - 0.5f) * k + 0.5f;
    return std::clamp(v, 0.f, 1.f);
}

SkColorMatrix Adjustments::colorMatrix() const noexcept
{
    SkColorMatrix m;
    m.setSaturation(std::max(0.f, 1.f + saturation));

    // Warmer: more red, less blue. Magenta: less green
    SkColorMatrix balance;
    balance.setScale(1.f + 0.18f * temperature + 0.06f * tint, 1.f - 0.12f * tint, 1.f - 0.18f * temperature + 0.06f * tint);
    m.postConcat(balance);

    if (sepia > 0.f)
    {
        const float s { std::min(sepia, 1.f) }, r { 1.f - s };
        const float rows[20] {
            r + s * 0.393f, s * 0.769f,     s * 0.189f,     0.f, 0.f,
            s * 0.349f,     r + s * 0.686f, s * 0.168f,     0.f, 0.f,
            s * 0.272f,     s * 0.534f,     r + s * 0.131f, 0.f, 0.f,
            0.f,            0.f,            0.f,            1.f, 0.f };
        SkColorMatrix sepiaMatrix;
        sepiaMatrix.setRowMajor(rows);
        m.postConcat(sepiaMatrix);
    }

    return m;
}

sk_sp<SkColorFilter> Adjustments::colorFilter() const noexcept
{
    sk_sp<SkColorFilter> filter;

    // Levels, exposure, contrast, highlights and shadows: a tone curve on each channel
    if (hasTone())
    {
        uint8_t table[256], identity[256];

        for (int i = 0; i < 256; i++)
        {
            table[i] = uint8_t(std::lround(tone(float(i) / 255.f) * 255.f));
            identity[i] = uint8_t(i);
        }

        filter = SkColorFilters::TableARGB(identity, table, table, table);
    }

    // Saturation, temperature, tint and sepia: a color matrix
    if (hasColorMatrix())
    {
        auto matrix { SkColorFilters::Matrix(colorMatrix()) };
        filter = filter ? matrix->makeComposed(filter) : matrix;
    }

    return filter;
}

sk_sp<SkImageFilter> Adjustments::imageFilter(float scale) const noexcept
{
    sk_sp<SkImageFilter> filter;

    if (auto color { colorFilter() })
        filter = SkImageFilters::ColorFilter(std::move(color), nullptr);

    if (sharpness > 0.f)
    {
        const float a { sharpness * 1.2f };
        const SkScalar kernel[9] { 0.f, -a, 0.f, -a, 1.f + 4.f * a, -a, 0.f, -a, 0.f };
        filter = SkImageFilters::MatrixConvolution(SkISize::Make(3, 3), kernel, 1.f, 0.f, SkIPoint::Make(1, 1),
                                                   SkTileMode::kClamp, false, std::move(filter));
    }
    else if (sharpness < 0.f)
    {
        const float sigma { -sharpness * 3.f * scale };
        filter = SkImageFilters::Blur(sigma, sigma, SkTileMode::kClamp, std::move(filter));
    }

    return filter;
}

void Adjustments::autoLevels(const Histogram &histogram) noexcept
{
    double total { 0 };

    for (float count : histogram.luma)
        total += count;

    if (total <= 0.0)
        return;

    // 0.5% of the pixels clipped at each end
    const double clip { total / 200.0 };
    int low { 0 }, high { 255 };

    for (double sum { 0 }; low < 254 && (sum += histogram.luma[low]) <= clip; low++) {}
    for (double sum { 0 }; high > low + 1 && (sum += histogram.luma[high]) <= clip; high--) {}

    blackPoint = float(low) / 255.f;
    whitePoint = float(high) / 255.f;
    midtones = 0.5f;
}

void Adjustments::neutralize(SkColor color) noexcept
{
    // The balance of colorFilter() scales red by 1 + 0.18 t + 0.06 n, green by 1 - 0.12 n and blue
    // by 1 - 0.18 t + 0.06 n (t: temperature, n: tint): the ones making R, G and B equal
    const float r { std::max(SkColorGetR(color) / 255.f, 0.01f) };
    const float g { std::max(SkColorGetG(color) / 255.f, 0.01f) };
    const float b { std::max(SkColorGetB(color) / 255.f, 0.01f) };

    //  0.18 r t + (0.06 r + 0.12 g) n = g - r
    // -0.18 b t + (0.06 b + 0.12 g) n = g - b
    const float a1 { 0.18f * r }, b1 { 0.06f * r + 0.12f * g }, c1 { g - r };
    const float a2 { -0.18f * b }, b2 { 0.06f * b + 0.12f * g }, c2 { g - b };
    const float det { a1 * b2 - a2 * b1 };

    if (std::abs(det) < 1e-6f)
        return;

    temperature = std::clamp((c1 * b2 - c2 * b1) / det, -1.f, 1.f);
    tint = std::clamp((a1 * c2 - a2 * c1) / det, -1.f, 1.f);
}

Histogram Histogram::Of(const SkBitmap &bitmap) noexcept
{
    return Of(bitmap, Adjustments {});
}

Histogram Histogram::Of(const SkBitmap &bitmap, const Adjustments &adjust) noexcept
{
    Histogram h;
    SkPixmap pixels;

    if (!bitmap.peekPixels(&pixels) || pixels.width() <= 0 || pixels.height() <= 0)
        return h;

    // The tone curve, finely sampled (interpolated between): continuous like the values
    constexpr int ToneSteps { 1024 };
    const bool hasTone { adjust.hasTone() }, hasMatrix { adjust.hasColorMatrix() };
    std::vector<float> curve;

    if (hasTone)
    {
        curve.resize(ToneSteps + 1);

        for (int i = 0; i <= ToneSteps; i++)
            curve[i] = adjust.tone(float(i) / float(ToneSteps));
    }

    const auto toneOf = [&](float v) {
        if (!hasTone)
            return v;

        const float x { std::clamp(v, 0.f, 1.f) * float(ToneSteps) };
        const int i { std::min(int(x), ToneSteps - 1) };
        const float f { x - float(i) };
        return curve[i] + (curve[i + 1] - curve[i]) * f;
    };

    float m[20];
    adjust.colorMatrix().getRowMajor(m);

    // A value split between its two nearest levels
    const auto add = [](float *counts, float v) {
        const float x { std::clamp(v, 0.f, 1.f) * 255.f };
        const int i { std::min(int(x), 254) };
        const float f { x - float(i) };
        counts[i] += 1.f - f;
        counts[i + 1] += f;
    };

    const int step { std::max(1, int(std::sqrt(double(pixels.width()) * pixels.height() / 250000.0))) };

    for (int y = 0; y < pixels.height(); y += step)
        for (int x = 0; x < pixels.width(); x += step)
        {
            const SkColor4f c { pixels.getColor4f(x, y) }; // Unpremultiplied

            if (c.fA <= 0.f)
                continue;

            float r { toneOf(c.fR) }, g { toneOf(c.fG) }, b { toneOf(c.fB) };

            if (hasMatrix)
            {
                const float nr { m[0] * r + m[1] * g + m[2] * b + m[3] * c.fA + m[4] };
                const float ng { m[5] * r + m[6] * g + m[7] * b + m[8] * c.fA + m[9] };
                const float nb { m[10] * r + m[11] * g + m[12] * b + m[13] * c.fA + m[14] };
                r = nr; g = ng; b = nb;
            }

            add(h.red, r);
            add(h.green, g);
            add(h.blue, b);
            add(h.luma, 0.2126f * r + 0.7152f * g + 0.0722f * b);
        }

    return h;
}

}
