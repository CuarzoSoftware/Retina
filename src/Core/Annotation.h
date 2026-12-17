#ifndef RT_ANNOTATION_H
#define RT_ANNOTATION_H

#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkColor.h>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/core/SkMatrix.h>
#include <CZ/skia/core/SkPath.h>
#include <CZ/skia/core/SkRect.h>
#include <CZ/skia/modules/skparagraph/include/DartTypes.h>
#include <CZ/skia/modules/skparagraph/include/TextStyle.h>
#include <string>
#include <vector>

namespace RT
{

/// How a mark is drawn: Preview's Shape Style, Border Color, Fill Color and Text Style.
struct Style
{
    SkColor stroke { 0xFFFF3B30 };          ///< Border (shapes, sketches) and text color
    SkColor fill { SK_ColorTRANSPARENT };   ///< Inside closed shapes
    float width { 3.f };                    ///< Of borders and sketches, in page units
    float fontSize { 36.f };                ///< Of text, in page units

    enum class Align { Left, Center, Right };
    Align align { Align::Left };            ///< Of text's lines (Preview's Text Style)
    bool bold { false }, italic { false }, underline { false }, strikethrough { false }; ///< Of text
};

/// Highlight colors (Preview's: yellow, green, blue, pink, purple), translucent.
inline constexpr SkColor HighlightColors[] { 0x80FFE01A, 0x8061D836, 0x803FA9F5, 0x80FF6BAE, 0x80B57BFF };

/**
 * @brief A mark on a page: a shape, a sketch, a text box, a note, a highlight (Preview's markup) or
 *        a pasted picture.
 *
 * Its geometry is in the page's units (pixels for pictures, points for PDFs), with the origin at
 * the page's top left corner. Until saved it's kept apart from the page: it can be selected,
 * moved, restyled and deleted. Saving a picture draws it into the picture; saving a PDF adds it to
 * the file as a PDF annotation (see Pdf::Save()).
 */
struct Annotation
{
    enum class Kind { Line, Arrow, Rectangle, Oval, Sketch, Text, Note, Highlight, Image };

    Kind kind { Kind::Rectangle };
    size_t page { 0 };
    SkPoint a {}, b {};              ///< The ends of lines and arrows; corners of boxes (any order)
    std::vector<SkPoint> points;     ///< Sketch
    std::vector<SkRect> boxes;       ///< Highlight (one per line of text)
    std::string text;                ///< Text, Note
    sk_sp<SkImage> image;            ///< Image: drawn stretched to its box (resized keeping its proportions)
    Style style;

    static constexpr float NoteSize { 22.f }; ///< A note's icon, page units

    /// Whether it's a box (its rect() matters), not a line, a sketch or a highlight.
    bool isBox() const noexcept { return kind == Kind::Rectangle || kind == Kind::Oval || kind == Kind::Text || kind == Kind::Note || kind == Kind::Image; }

    /// a and b as a sorted rect.
    SkRect rect() const noexcept { return SkRect::MakeLTRB(std::min(a.x(), b.x()), std::min(a.y(), b.y()), std::max(a.x(), b.x()), std::max(a.y(), b.y())); }

    /// What it covers, its border included.
    SkRect bounds() const noexcept;

    /// Whether @p p (page units) touches it (within @p tolerance).
    bool hitTest(const SkPoint &p, float tolerance) const noexcept;

    /// Moves it.
    void offset(float dx, float dy) noexcept;

    /// Maps its geometry with @p m (rotating, flipping, cropping or scaling the page), its widths
    /// and font size scaled by @p scale.
    void transform(const SkMatrix &m, float scale) noexcept;

    /// Draws it on @p canvas, whose coordinates are the page's.
    void draw(SkCanvas &canvas) const noexcept;

    /// The sketch's points as a smooth path.
    SkPath sketchPath() const noexcept;
};

/// Draws @p text in @p box (from its top, its lines only broken at line breaks) as @p style says: its stroke color, font size,
/// alignment, bold, italic, underline and strikethrough.
void DrawText(SkCanvas &canvas, const std::string &text, const SkRect &box, const Style &style) noexcept;

/// The text style of @p style's text at font size @p size (e.g. at a zoom), with its color.
skia::textlayout::TextStyle SkTextStyle(const Style &style, float size) noexcept;

/// @p align as Skia's.
skia::textlayout::TextAlign SkTextAlign(Style::Align align) noexcept;

}

#endif
