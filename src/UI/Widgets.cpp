#include <CZ/Core/Events/CZKeyboardKeyEvent.h>
#include <CZ/Core/CZKeymap.h>
#include <CZ/Core/CZCore.h>
#include <UI/Widgets.h>
#include <CZ/AK/AKTheme.h>
#include <CZ/Core/Events/CZPointerButtonEvent.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkMaskFilter.h>
#include <CZ/skia/core/SkBlurTypes.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/effects/SkGradientShader.h>
#include <CZ/Core/Events/CZPointerMoveEvent.h>
#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>

using namespace CZ;

namespace RT
{

/* Swatch */

Swatch::Swatch(SkColor color, AKNode *parent) noexcept :
    AKRoundSolidColor(color == SK_ColorTRANSPARENT ? SK_ColorWHITE : SkColorSetA(color, 0xFF), CZBorderRadius::Make(Int32(Size / 2.f)), parent),
    m_color(color)
{
    layout().setWidth(Size);
    layout().setHeight(Size);
    layout().setFlexShrink(0.f);
    layout().setJustifyContent(YGJustifyCenter);
    layout().setAlignItems(YGAlignCenter);
    setStrokeColor(0x33000000);
    setStrokeWidth(1);
    const SkRegion empty;
    none.setInputRegion(&empty);
    none.setColor(0xFFFF3B30);
    none.setVisible(color == SK_ColorTRANSPARENT);
}

void Swatch::setSelected(bool selected) noexcept
{
    setStrokeColor(selected ? 0xFF0A84FF : 0x33000000);
    setStrokeWidth(selected ? 3 : 1);
}

void Swatch::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKRoundSolidColor::pointerButtonEvent(e);

    if (e.button == BTN_LEFT && !e.pressed && onClick)
        onClick(m_color);
}

/* ThumbCell */

ThumbCell::ThumbCell() noexcept : AKContainer(YGFlexDirectionColumn)
{
    layout().setAlignItems(YGAlignCenter);
    layout().setPadding(YGEdgeVertical, 4.f);
    layout().setGap(YGGutterRow, 4.f);
    image.layout().setWidthPercent(100.f);
    image.layout().setHeight(ImageHeight);
    image.layout().setFlexShrink(0.f);

    const SkRegion empty;
    image.setInputRegion(&empty);
    labelBack.setInputRegion(&empty);
    label.setInputRegion(&empty);
    labelBack.layout().setPadding(YGEdgeHorizontal, 6.f);
    labelBack.layout().setPadding(YGEdgeVertical, 1.f);
    labelBack.layout().setFlexDirection(YGFlexDirectionRow); // The label shrinks in it ("Long na…")
    labelBack.layout().setMaxWidthPercent(90.f);
    label.setFontSize(11.f);
    label.setTruncates(true);
    label.layout().setFlexShrink(1.f);
}

void ThumbCell::set(Document *doc, size_t page, bool selected, const std::string &text) noexcept
{
    image.doc = doc;
    image.page = page;
    image.selected = selected;
    image.redraw();
    label.setText(text);

    // Selected: its label on blue, like Preview's
    const CZColorScheme scheme { colorScheme() };
    labelBack.setBackgroundColor(selected ? AKTheme::ControlAccent.resolve(scheme) : SK_ColorTRANSPARENT);
    label.setTextColor(selected ? AKTheme::White : AKTheme::SecondaryLabel);
}

void ThumbCell::Image::draw(SkCanvas &c, const SkSize &size)
{
    c.clear(SK_ColorTRANSPARENT);

    if (!doc || page >= doc->pageCount())
        return;

    const float deviceScale { std::max(1.f, c.getTotalMatrix().getScaleX()) };
    const SkSize pageSize { doc->pageSize(page) };
    const SkRect area { SkRect::MakeXYWH(14.f, 6.f, size.width() - 28.f, size.height() - 12.f) };
    const float scale { std::min(area.width() / std::max(1.f, pageSize.width()), area.height() / std::max(1.f, pageSize.height())) };
    const float w { pageSize.width() * scale }, h { pageSize.height() * scale };
    const SkRect r { SkRect::MakeXYWH(area.centerX() - w / 2.f, area.centerY() - h / 2.f, w, h) };

    // Selected: a gray frame around it
    if (selected)
    {
        SkPaint frame;
        frame.setAntiAlias(true);
        frame.setColor(colorScheme() == CZColorScheme::Dark ? 0x40FFFFFF : 0x30000000);
        c.drawRRect(SkRRect::MakeRectXY(r.makeOutset(5.f, 5.f), 5.f, 5.f), frame);
    }

    SkPaint shadow;
    shadow.setAntiAlias(true);
    shadow.setColor(0x40000000);
    shadow.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 1.5f));
    c.drawRect(r.makeOffset(0.f, 1.f), shadow);

    if (doc->pdf())
    {
        SkPaint white;
        white.setColor(SK_ColorWHITE);
        c.drawRect(r, white);
    }

    // The thumbnail is of the page unrotated: turned as shown
    const sk_sp<SkImage> thumb { doc->thumbnail(page, std::max(w, h) * deviceScale) };

    if (!thumb)
        return;

    const int rotation { doc->pdf() ? doc->state().rotation : 0 };
    c.save();
    c.translate(r.centerX(), r.centerY());
    c.rotate(90.f * float(rotation));
    const bool sideways { rotation % 2 != 0 };
    const float iw { sideways ? h : w }, ih { sideways ? w : h };
    SkPaint paint;

    if (!doc->pdf())
        paint.setImageFilter(doc->state().adjust.imageFilter(1.f));

    c.drawImageRect(thumb, SkRect::MakeXYWH(-iw / 2.f, -ih / 2.f, iw, ih), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
    c.restore();
}

/* TextRow */

TextRow::TextRow() noexcept : AKRoundSolidColor(0, CZBorderRadius::Make(5))
{
    layout().setFlexDirection(YGFlexDirectionRow);
    layout().setAlignItems(YGAlignCenter);
    layout().setHeight(Height);
    layout().setMargin(YGEdgeHorizontal, 8.f);
    layout().setPadding(YGEdgeHorizontal, 8.f);
    layout().setGap(YGGutterColumn, 6.f);

    const SkRegion empty;
    text.setInputRegion(&empty);
    detail.setInputRegion(&empty);
    icon.setInputRegion(&empty);
    icon.layout().setFlexShrink(0.f);
    text.setFontSize(13.f);
    text.setTruncates(true);
    text.layout().setFlexShrink(1.f);
    text.layout().setFlex(1.f);
    detail.setFontSize(11.f);
    detail.layout().setFlexShrink(0.f);
}

void TextRow::set(const std::string &t, const std::string &d, int level, bool selected, const std::string &iconName) noexcept
{
    text.setText(t);
    detail.setText(d);
    icon.setVisible(!iconName.empty());

    if (!iconName.empty())
    {
        icon.setIconFromName(iconName);
        icon.setColor(selected ? SK_ColorWHITE : AKTheme::SecondaryLabel.resolve(colorScheme()));
    }

    text.layout().setMargin(YGEdgeLeft, 14.f * float(std::max(0, level)));
    setBackgroundColor(selected ? AKTheme::ControlAccent.resolve(colorScheme()) : SK_ColorTRANSPARENT);
    text.setTextColor(selected ? AKTheme::White : AKTheme::Label);
    detail.setTextColor(selected ? AKTheme::White : AKTheme::SecondaryLabel);
}

/* ---------------------------------------- TextBoxEditor ---------------------------------------- */

TextBoxEditor::TextBoxEditor(AKNode *parent) noexcept : AKCoreTextEditor("", parent)
{
    setEditable(true);
    setMultiline(true);
    layout().setMinWidth(4.f); // The caret, while empty
}

void TextBoxEditor::setLook(const Style &style, float size) noexcept
{
    // Like the mark's (see DrawText())
    setTextAlign(SkTextAlign(style.align));
    setTextStyle(SkTextStyle(style, size));
    setTextColor(CZAdaptiveColor(style.stroke, style.stroke));
}

void TextBoxEditor::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    // Enter: done. Shift+Enter: a line break
    if (e.isPressed && (e.code == KEY_ENTER || e.code == KEY_KPENTER))
    {
        const auto keymap { CZCore::Get()->keymap() };
        const bool shift { keymap && (keymap->pressedKeys().contains(KEY_LEFTSHIFT) || keymap->pressedKeys().contains(KEY_RIGHTSHIFT)) };

        if (shift)
            insert("\n");
        else
            onSubmit.notify();

        return;
    }

    AKCoreTextEditor::keyboardKeyEvent(e);
}


/* Levels */

LevelsView::LevelsView(AKNode *parent) noexcept : AKCanvas(parent)
{
    layout().setHeight(120.f + HandlesHeight);
}

void LevelsView::set(const Histogram *histogram, float black, float mid, float white) noexcept
{
    m_enabled = histogram != nullptr;

    if (histogram)
        m_histogram = *histogram;

    if (m_drag < 0) // Not while it's being dragged (it's who changes them)
    {
        m_black = black;
        m_mid = mid;
        m_white = white;
    }

    redraw();
}

float LevelsView::handleX(int handle) const noexcept
{
    const float w { size().width() - Pad * 2.f };
    const float v { handle == 0 ? m_black : handle == 2 ? m_white : m_black + m_mid * (m_white - m_black) };
    return Pad + v * w;
}

void LevelsView::draw(SkCanvas &canvas, const SkSize &size)
{
    const bool dark { colorScheme() == CZColorScheme::Dark };
    const SkRect r { SkRect::MakeLTRB(Pad, 0.5f, size.width() - Pad, size.height() - HandlesHeight) };
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(dark ? 0xFFD6D1CC : 0xFFE4E1DE);
    canvas.drawRect(r, paint);

    if (m_enabled)
    {
        // A little smoothed (sampling noise), then the highest but the ends' (often a spike of
        // clipped pixels) fills the height
        const float *channels[] { m_histogram.red, m_histogram.green, m_histogram.blue };
        const SkColor colors[] { 0xA8F84848, 0xA850E850, 0xA85A60F0 };
        float smooth[3][256];
        float max { 1e-6f };

        for (int c = 0; c < 3; c++)
            for (int i = 0; i < 256; i++)
            {
                float sum { 0.f }, weights { 0.f };

                for (int j = std::max(0, i - 2); j <= std::min(255, i + 2); j++)
                {
                    const float w { 3.f - float(std::abs(j - i)) };
                    sum += w * channels[c][j];
                    weights += w;
                }

                smooth[c][i] = sum / weights;

                if (i > 0 && i < 255)
                    max = std::max(max, smooth[c][i]);
            }

        canvas.save();
        canvas.clipRect(r);

        for (int c = 0; c < 3; c++)
        {
            SkPathBuilder path;
            path.moveTo(r.left(), r.bottom());

            for (int i = 0; i < 256; i++)
            {
                const float h { std::min(1.f, smooth[c][i] / max) * (r.height() - 4.f) };
                path.lineTo(r.left() + r.width() * float(i) / 255.f, r.bottom() - h);
            }

            path.lineTo(r.right(), r.bottom());
            path.close();
            paint.setColor(colors[c]);
            canvas.drawPath(path.detach(), paint);
        }

        canvas.restore();
    }

    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(1.f);
    paint.setColor(dark ? 0xE6FFFFFF : 0x40000000);
    canvas.drawRect(r, paint);

    if (!m_enabled)
        return;

    // The handles: a small house each, the black point's base black, the midtones' gray, the white point's white
    const SkColor bases[] { 0xFF202020, 0xFF8C8C8C, 0xFFFFFFFF };

    for (int i = 0; i < 3; i++)
    {
        const float x { std::round(handleX(i)) + 0.5f }, top { r.bottom() + 2.f };
        SkPathBuilder b;
        b.moveTo(x, top);
        b.lineTo(x + 6.f, top + 5.f);
        b.lineTo(x + 6.f, top + 13.f);
        b.lineTo(x - 6.f, top + 13.f);
        b.lineTo(x - 6.f, top + 5.f);
        b.close();
        const SkPath house { b.detach() };
        paint.setStyle(SkPaint::kFill_Style);
        paint.setColor(0xFFF2F2F2);
        canvas.drawPath(house, paint);
        paint.setColor(bases[i]);
        canvas.drawRect(SkRect::MakeLTRB(x - 6.f, top + 8.f, x + 6.f, top + 13.f), paint);
        paint.setStyle(SkPaint::kStroke_Style);
        paint.setColor(0xFF3A3A3A);
        canvas.drawPath(house, paint);
    }
}

void LevelsView::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKCanvas::pointerButtonEvent(e);

    if (e.button != BTN_LEFT || !m_enabled)
        return;

    if (!e.pressed)
    {
        if (m_drag < 0)
            return;

        m_drag = -1;
        grabPointer(false);

        if (onReleased)
            onReleased();

        return;
    }

    // The nearest handle (the midtones' wins a tie: else it couldn't leave an end)
    const float x { pointerPos().x() };
    float best { 12.f };

    for (int i : { 1, 0, 2 })
    {
        const float d { std::abs(handleX(i) - x) };

        if (d < best)
        {
            best = d;
            m_drag = i;
        }
    }

    if (m_drag >= 0)
        grabPointer(true);
}

void LevelsView::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKCanvas::pointerMoveEvent(e);

    if (m_drag < 0)
        return;

    const float w { std::max(1.f, size().width() - Pad * 2.f) };
    const float v { std::clamp((pointerPos().x() - Pad) / w, 0.f, 1.f) };
    constexpr float minGap { 0.02f };

    if (m_drag == 0)
        m_black = std::min(v, m_white - minGap);
    else if (m_drag == 2)
        m_white = std::max(v, m_black + minGap);
    else
        m_mid = std::clamp((v - m_black) / (m_white - m_black), 0.03f, 0.97f);

    redraw();

    if (onChanged)
        onChanged(m_black, m_mid, m_white);
}

/* Adjust Color's icons */

AdjustIcon::AdjustIcon(Kind kind, AKNode *parent) noexcept : AKCanvas(parent), m_kind(kind)
{
    const SkRegion noInput;
    setInputRegion(&noInput);
    layout().setWidth(18.f);
    layout().setHeight(18.f);
    layout().setFlexShrink(0.f);
}

void AdjustIcon::draw(SkCanvas &canvas, const SkSize &)
{
    const SkColor fg { AKTheme::Label.resolve(colorScheme()) };
    const SkPoint c { 9.f, 9.f };
    SkPaint fill, stroke;
    fill.setAntiAlias(true);
    stroke.setAntiAlias(true);
    stroke.setStyle(SkPaint::kStroke_Style);
    stroke.setStrokeWidth(1.3f);
    stroke.setColor(fg);

    // A filled circle with a dark edge and a ring
    const auto dot = [&](SkColor color) {
        fill.setColor(color);
        canvas.drawCircle(c, 6.5f, fill);
        SkPaint edge { stroke };
        edge.setColor(0xFF000000);
        edge.setStrokeWidth(1.f);
        canvas.drawCircle(c, 5.6f, edge);
        canvas.drawCircle(c, 7.f, stroke);
    };

    // Three upright stripes in a rounded square
    const auto stripes = [&](std::initializer_list<SkColor> colors) {
        const SkRect inner { SkRect::MakeLTRB(3.5f, 3.5f, 14.5f, 14.5f) };
        float x { inner.left() };
        const float w { inner.width() / float(colors.size()) };

        for (SkColor color : colors)
        {
            fill.setColor(color);
            canvas.drawRect(SkRect::MakeLTRB(x, inner.top(), x + w, inner.bottom()), fill);
            x += w;
        }

        canvas.drawRoundRect(SkRect::MakeLTRB(2.f, 2.f, 16.f, 16.f), 2.5f, 2.5f, stroke);
    };

    // A sun: a colored center and rays
    const auto sun = [&](SkColor color) {
        fill.setColor(color);
        canvas.drawCircle(c, 2.6f, fill);
        SkPaint ray { stroke };
        ray.setStrokeWidth(1.1f);
        ray.setStrokeCap(SkPaint::kRound_Cap);

        for (int i = 0; i < 8; i++)
        {
            const float a { float(i) * float(M_PI) / 4.f };
            canvas.drawLine(c.x() + 4.6f * std::cos(a), c.y() + 4.6f * std::sin(a),
                            c.x() + 7.4f * std::cos(a), c.y() + 7.4f * std::sin(a), ray);
        }
    };

    // An aperture: six blades around an opening
    const auto aperture = [&](bool open) {
        SkPaint blade { stroke };
        blade.setStrokeWidth(1.f);

        if (open)
        {
            fill.setColor(fg);
            canvas.drawCircle(c, 7.f, fill);
            blade.setColor(colorScheme() == CZColorScheme::Dark ? 0xFF000000 : 0xFFFFFFFF);
        }
        else
            canvas.drawCircle(c, 7.f, stroke);

        const float inner { open ? 3.4f : 1.9f };

        for (int i = 0; i < 6; i++)
        {
            const float a { float(i) * float(M_PI) / 3.f };
            const float b { a + float(M_PI) / 3.f + 0.35f };
            canvas.drawLine(c.x() + inner * std::cos(a), c.y() + inner * std::sin(a),
                            c.x() + 6.8f * std::cos(b), c.y() + 6.8f * std::sin(b), blade);
        }
    };

    switch (m_kind)
    {
    case ApertureClosed: aperture(false); break;
    case ApertureOpen: aperture(true); break;
    case ContrastLow:
        fill.setColor(0xFF000000);
        canvas.drawCircle(c, 7.f, fill);
        canvas.drawCircle(c, 7.f, stroke);
        break;
    case ContrastHigh:
        fill.setColor(0xFF000000);
        canvas.drawCircle(c, 7.f, fill);
        fill.setColor(0xFFFFFFFF);
        canvas.drawArc(SkRect::MakeLTRB(2.f, 2.f, 16.f, 16.f), 90.f, 180.f, true, fill);
        canvas.drawCircle(c, 7.f, stroke);
        break;
    case HighlightsLow: dot(0xFFF4E41C); break;
    case HighlightsHigh: dot(0xFFB4AA22); break;
    case ShadowsLow:
        fill.setColor(0xFF000000);
        canvas.drawCircle(c, 7.f, fill);
        canvas.drawCircle(c, 7.f, stroke);
        fill.setColor(0xFFFFFFFF);
        canvas.drawCircle(c, 1.8f, fill);
        break;
    case ShadowsHigh: dot(0xFFFFFFFF); break;
    case SaturationLow: stripes({ 0xFF5C5C5C, 0xFF9A9A9A, 0xFF707070 }); break;
    case SaturationHigh: stripes({ 0xFFF03030, 0xFF30C040, 0xFF3050F0 }); break;
    case TemperatureLow: sun(0xFF38A8FF); break;
    case TemperatureHigh: sun(0xFFFF7A30); break;
    case TintLow: dot(0xFF2EC870); break;
    case TintHigh: dot(0xFFD050D0); break;
    case SepiaLow: stripes({ 0xFF5C5C5C, 0xFF9A9A9A, 0xFF707070 }); break;
    case SepiaHigh: stripes({ 0xFF6E4318, 0xFFC08A48, 0xFF8A5824 }); break;
    case SharpnessLow:
    case SharpnessHigh:
    {
        const SkRect inner { SkRect::MakeLTRB(3.5f, 3.5f, 14.5f, 14.5f) };

        if (m_kind == SharpnessLow)
        {
            const SkPoint pts[] { { inner.left(), 0.f }, { inner.right(), 0.f } };
            const SkColor colors[] { 0xFFFFFFFF, 0xFF000000 };
            fill.setShader(SkGradientShader::MakeLinear(pts, colors, nullptr, 2, SkTileMode::kClamp));
            canvas.drawRect(inner, fill);
            fill.setShader(nullptr);
        }
        else
        {
            fill.setColor(0xFF000000);
            canvas.drawRect(SkRect::MakeLTRB(inner.left(), inner.top(), inner.centerX(), inner.bottom()), fill);
            fill.setColor(0xFFFFFFFF);
            canvas.drawRect(SkRect::MakeLTRB(inner.centerX(), inner.top(), inner.right(), inner.bottom()), fill);
        }

        canvas.drawRoundRect(SkRect::MakeLTRB(2.f, 2.f, 16.f, 16.f), 2.5f, 2.5f, stroke);
        break;
    }
    }
}

}
