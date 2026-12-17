#include <Core/Annotation.h>
#include <CZ/AK/AKApp.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkRRect.h>
#include <CZ/skia/modules/skparagraph/include/Paragraph.h>
#include <CZ/skia/modules/skparagraph/include/ParagraphBuilder.h>
#include <CZ/skia/modules/skparagraph/include/ParagraphStyle.h>
#include <CZ/skia/modules/skparagraph/include/TextStyle.h>
#include <algorithm>
#include <cmath>

using namespace CZ;

namespace RT
{

static float Distance(const SkPoint &p, const SkPoint &a, const SkPoint &b) noexcept
{
    const SkVector ab { b - a }, ap { p - a };
    const float len2 { ab.dot(ab) };
    const float t { len2 > 0.f ? std::clamp(ap.dot(ab) / len2, 0.f, 1.f) : 0.f };
    return SkPoint::Distance(p, a + ab * t);
}

SkRect Annotation::bounds() const noexcept
{
    SkRect r;

    switch (kind)
    {
    case Kind::Sketch:
        r.setBounds(points.data(), int(points.size()));
        break;
    case Kind::Highlight:
        r.setEmpty();
        for (const SkRect &box : boxes)
            r.join(box);
        return r;
    case Kind::Note:
        return SkRect::MakeXYWH(rect().x(), rect().y(), NoteSize, NoteSize);
    case Kind::Image:
        return rect(); // No border
    case Kind::Arrow:
        r = rect();
        r.outset(style.width * 3.f, style.width * 3.f); // The head
        return r;
    default:
        r = rect();
        break;
    }

    r.outset(style.width / 2.f + 1.f, style.width / 2.f + 1.f);
    return r;
}

bool Annotation::hitTest(const SkPoint &p, float tolerance) const noexcept
{
    const float near { tolerance + style.width / 2.f };

    switch (kind)
    {
    case Kind::Line:
    case Kind::Arrow:
        return Distance(p, a, b) <= near;
    case Kind::Sketch:
        for (size_t i = 1; i < points.size(); i++)
            if (Distance(p, points[i - 1], points[i]) <= near)
                return true;
        return points.size() == 1 && SkPoint::Distance(p, points[0]) <= near;
    case Kind::Highlight:
        for (const SkRect &box : boxes)
            if (box.contains(p.x(), p.y()))
                return true;
        return false;
    case Kind::Rectangle:
    case Kind::Oval:
    {
        // Filled: anywhere inside. Otherwise its border
        SkRect out { rect() }, in { rect() };
        out.outset(near, near);
        in.inset(near, near);

        if (!out.contains(p.x(), p.y()))
            return false;

        if (SkColorGetA(style.fill) > 0 || in.isEmpty())
            return true;

        return !in.contains(p.x(), p.y());
    }
    case Kind::Text:
    case Kind::Note:
    case Kind::Image:
    {
        SkRect r { bounds() };
        r.outset(tolerance, tolerance);
        return r.contains(p.x(), p.y());
    }
    }

    return false;
}

void Annotation::offset(float dx, float dy) noexcept
{
    a.offset(dx, dy);
    b.offset(dx, dy);

    for (SkPoint &p : points)
        p.offset(dx, dy);

    for (SkRect &box : boxes)
        box.offset(dx, dy);
}

void Annotation::transform(const SkMatrix &m, float scale) noexcept
{
    // A picture turns and flips with the page (only its box would otherwise)
    if (kind == Kind::Image && image && !m.isScaleTranslate())
    {
        SkMatrix turn { m };
        turn.setTranslateX(0.f);
        turn.setTranslateY(0.f);
        const SkRect turned { turn.mapRect(SkRect::MakeWH(image->width(), image->height())) };
        SkBitmap bitmap;

        if (bitmap.tryAllocN32Pixels(SkScalarRoundToInt(turned.width()), SkScalarRoundToInt(turned.height())))
        {
            bitmap.eraseColor(SK_ColorTRANSPARENT);
            SkCanvas canvas { bitmap };
            canvas.translate(-turned.left(), -turned.top());
            canvas.concat(turn);
            canvas.drawImage(image, 0.f, 0.f);
            bitmap.setImmutable();
            image = bitmap.asImage();
        }
    }

    if (isBox())
    {
        // Boxes stay upright (text isn't rotated): their mapped bounds
        const SkRect r { m.mapRect(rect()) };
        a = { r.left(), r.top() };
        b = { r.right(), r.bottom() };
    }
    else
    {
        a = m.mapPoint(a);
        b = m.mapPoint(b);
    }

    m.mapPoints(points.data(), int(points.size()));

    for (SkRect &box : boxes)
        box = m.mapRect(box);

    style.width *= scale;
    style.fontSize *= scale;
}

SkPath Annotation::sketchPath() const noexcept
{
    SkPathBuilder path;

    if (points.empty())
        return path.detach();

    path.moveTo(points[0]);

    if (points.size() == 1)
    {
        path.lineTo(points[0] + SkVector::Make(0.01f, 0.f));
        return path.detach();
    }

    // Through the middle of each segment, the points as control points: smooth
    for (size_t i = 1; i + 1 < points.size(); i++)
    {
        const SkPoint mid { (points[i].x() + points[i + 1].x()) / 2.f, (points[i].y() + points[i + 1].y()) / 2.f };
        path.quadTo(points[i], mid);
    }

    path.lineTo(points.back());
    return path.detach();
}

skia::textlayout::TextAlign SkTextAlign(Style::Align align) noexcept
{
    switch (align)
    {
    case Style::Align::Center: return skia::textlayout::TextAlign::kCenter;
    case Style::Align::Right:  return skia::textlayout::TextAlign::kRight;
    default:                   return skia::textlayout::TextAlign::kLeft;
    }
}

skia::textlayout::TextStyle SkTextStyle(const Style &style, float size) noexcept
{
    using namespace skia::textlayout;
    TextStyle text;
    text.setColor(style.stroke);
    text.setFontSize(size);
    text.setFontFamilies({ SkString("Inter"), SkString("sans-serif") });
    text.setFontStyle(SkFontStyle(style.bold ? SkFontStyle::kBold_Weight : SkFontStyle::kNormal_Weight,
                                  SkFontStyle::kNormal_Width,
                                  style.italic ? SkFontStyle::kItalic_Slant : SkFontStyle::kUpright_Slant));

    int decoration { TextDecoration::kNoDecoration };

    if (style.underline)
        decoration |= TextDecoration::kUnderline;

    if (style.strikethrough)
        decoration |= TextDecoration::kLineThrough;

    text.setDecoration(TextDecoration(decoration));
    text.setDecorationColor(style.stroke);
    return text;
}

void DrawText(SkCanvas &canvas, const std::string &text, const SkRect &box, const Style &style) noexcept
{
    using namespace skia::textlayout;
    auto app { AKApp::Get() };

    if (!app || text.empty())
        return;

    const TextStyle textStyle { SkTextStyle(style, style.fontSize) };
    ParagraphStyle paragraphStyle;
    paragraphStyle.setTextStyle(textStyle);
    paragraphStyle.setTextAlign(SkTextAlign(style.align));

    auto builder { ParagraphBuilder::make(paragraphStyle, app->fontCollection()) };
    builder->pushStyle(textStyle);
    builder->addText(text.c_str(), text.size());
    auto paragraph { builder->Build() };

    // Lines break where the text does, never on their own (e.g. once made bold, wider than the
    // box fitted to it): at least as wide as its longest line
    paragraph->layout(1e6f);
    const float longest { std::ceil(paragraph->getMaxIntrinsicWidth()) };
    paragraph->layout(std::max({ box.width(), longest, style.fontSize }));
    paragraph->paint(&canvas, box.x(), box.y());
}

void Annotation::draw(SkCanvas &c) const noexcept
{
    SkPaint stroke;
    stroke.setAntiAlias(true);
    stroke.setStyle(SkPaint::kStroke_Style);
    stroke.setStrokeWidth(style.width);
    stroke.setStrokeCap(SkPaint::kRound_Cap);
    stroke.setStrokeJoin(SkPaint::kRound_Join);
    stroke.setColor(style.stroke);

    SkPaint fill;
    fill.setAntiAlias(true);
    fill.setColor(style.fill);

    switch (kind)
    {
    case Kind::Line:
        c.drawLine(a, b, stroke);
        break;
    case Kind::Arrow:
    {
        // The line stops at the head's base, the head a filled triangle
        const SkVector dir { b - a };
        const float len { dir.length() };

        if (len < 0.5f)
            break;

        const SkVector u { dir * (1.f / len) }, n { -u.y(), u.x() };
        const float headLength { std::min(len, std::max(10.f, style.width * 4.f)) };
        const float headWidth { headLength * 0.6f };
        const SkPoint base { b - u * headLength };
        c.drawLine(a, base + u * 0.5f, stroke);

        SkPathBuilder head;
        head.moveTo(b);
        head.lineTo(base + n * headWidth);
        head.lineTo(base - n * headWidth);
        head.close();
        SkPaint headPaint { stroke };
        headPaint.setStyle(SkPaint::kFill_Style);
        c.drawPath(head.detach(), headPaint);
        break;
    }
    case Kind::Rectangle:
        if (SkColorGetA(style.fill) > 0)
            c.drawRect(rect(), fill);
        if (style.width > 0.f)
            c.drawRect(rect(), stroke);
        break;
    case Kind::Oval:
        if (SkColorGetA(style.fill) > 0)
            c.drawOval(rect(), fill);
        if (style.width > 0.f)
            c.drawOval(rect(), stroke);
        break;
    case Kind::Sketch:
        c.drawPath(sketchPath(), stroke);
        break;
    case Kind::Text:
        if (SkColorGetA(style.fill) > 0)
            c.drawRect(rect(), fill);
        DrawText(c, text, rect(), style);
        break;
    case Kind::Image:
        if (image)
            c.drawImageRect(image, rect(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
        break;
    case Kind::Note:
    {
        // A yellow square with a folded corner and lines, like Preview's note icon
        const SkRect r { bounds() };
        SkPaint paper;
        paper.setAntiAlias(true);
        paper.setColor(SkColorGetA(style.fill) > 0 ? style.fill : 0xFFFFD93B);
        c.drawRRect(SkRRect::MakeRectXY(r, 3.f, 3.f), paper);

        SkPaint lines;
        lines.setAntiAlias(true);
        lines.setStyle(SkPaint::kStroke_Style);
        lines.setStrokeWidth(1.5f);
        lines.setColor(0x80000000);

        for (int i = 1; i <= 3; i++)
        {
            const float y { r.top() + r.height() * float(i) / 4.5f + 2.f };
            c.drawLine(r.left() + 5.f, y, r.right() - 5.f, y, lines);
        }

        SkPaint border { lines };
        border.setColor(0x60000000);
        border.setStrokeWidth(1.f);
        c.drawRRect(SkRRect::MakeRectXY(r, 3.f, 3.f), border);
        break;
    }
    case Kind::Highlight:
    {
        SkPaint paint;
        paint.setColor(style.fill);
        paint.setBlendMode(SkBlendMode::kMultiply); // The text shows through
        for (const SkRect &box : boxes)
            c.drawRect(box, paint);
        break;
    }
    }
}

}
