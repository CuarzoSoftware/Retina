#ifndef RT_WIDGETS_H
#define RT_WIDGETS_H

#include <Core/Document.h>
#include <Core/Adjustments.h>
#include <CZ/AK/Nodes/AKCanvas.h>
#include <CZ/AK/Nodes/AKContainer.h>
#include <CZ/AK/Nodes/AKCoreTextEditor.h>
#include <CZ/AK/Nodes/AKFontIcon.h>
#include <CZ/AK/Nodes/AKRoundSolidColor.h>
#include <CZ/AK/Nodes/AKText.h>
#include <functional>

namespace RT
{

/**
 * @brief The text of a text box being edited, in place: no background, in the mark's font, size and
 *        color, growing with its text. Shift+Enter breaks the line, Enter finishes (onSubmit),
 *        Escape cancels (onCancel).
 */
class TextBoxEditor final : public CZ::AKCoreTextEditor
{
public:
    TextBoxEditor(CZ::AKNode *parent = nullptr) noexcept;

    /// The mark's look (@p style), its font at @p size (view pixels: its font size at the current zoom).
    void setLook(const Style &style, float size) noexcept;

protected:
    void keyboardKeyEvent(const CZ::CZKeyboardKeyEvent &e) override;
};

/// A color to choose (the style popovers). SK_ColorTRANSPARENT: "none" (a slashed circle).
class Swatch final : public CZ::AKRoundSolidColor
{
public:
    Swatch(SkColor color, CZ::AKNode *parent = nullptr) noexcept;
    static constexpr float Size { 22.f };

    void setSelected(bool selected) noexcept;
    SkColor color() const noexcept { return m_color; }
    std::function<void(SkColor)> onClick;

    CZ::AKFontIcon none { "block", 18, this };

protected:
    void pointerButtonEvent(const CZ::CZPointerButtonEvent &e) override;

private:
    SkColor m_color;
};

/// A page (or a picture) in the sidebar: its thumbnail over its number or name.
class ThumbCell final : public CZ::AKContainer
{
public:
    ThumbCell() noexcept;
    static constexpr float ImageHeight { 140.f };
    static constexpr float Height { ImageHeight + 30.f };

    void set(Document *doc, size_t page, bool selected, const std::string &label) noexcept;

    class Image final : public CZ::AKCanvas
    {
    public:
        using AKCanvas::AKCanvas;
        Document *doc {};
        size_t page {};
        bool selected {};
    protected:
        void draw(SkCanvas &canvas, const SkSize &size) override;
    };

    Image image { this };
    CZ::AKRoundSolidColor labelBack { 0, CZ::CZBorderRadius::Make(4), this };
    CZ::AKText label { "", &labelBack };
};

/// A row of a list in the sidebar (the table of contents, highlights and notes).
class TextRow final : public CZ::AKRoundSolidColor
{
public:
    TextRow() noexcept;
    static constexpr float Height { 26.f };
    /// @p icon: what the row is (a font icon's name; empty: none).
    void set(const std::string &text, const std::string &detail, int level, bool selected, const std::string &icon = {}) noexcept;
    CZ::AKFontIcon icon { "", 16, this };
    CZ::AKText text { "", this };
    CZ::AKText detail { "", this };
};


/**
 * @brief The Adjust Color panel's histogram (red, green and blue) with its levels handles under
 *        it: black point, midtones and white point.
 *
 * The midtones handle stays where it is between the other two when they move.
 */
class LevelsView final : public CZ::AKCanvas
{
public:
    explicit LevelsView(CZ::AKNode *parent = nullptr) noexcept;

    /// @p histogram: nullptr shows none (disabled).
    void set(const Histogram *histogram, float black, float mid, float white) noexcept;

    std::function<void(float black, float mid, float white)> onChanged; ///< While dragging a handle
    std::function<void()> onReleased; ///< A handle was dropped

protected:
    void draw(SkCanvas &canvas, const SkSize &size) override;
    void pointerButtonEvent(const CZ::CZPointerButtonEvent &e) override;
    void pointerMoveEvent(const CZ::CZPointerMoveEvent &e) override;

private:
    static constexpr float Pad { 7.f }, HandlesHeight { 16.f };
    float handleX(int handle) const noexcept;
    Histogram m_histogram;
    bool m_enabled { false };
    float m_black { 0.f }, m_mid { 0.5f }, m_white { 1.f };
    int m_drag { -1 };
};

/// The small pictures at each end of an Adjust Color slider (what each end does).
class AdjustIcon final : public CZ::AKCanvas
{
public:
    enum Kind
    {
        ApertureClosed, ApertureOpen,
        ContrastLow, ContrastHigh,
        HighlightsLow, HighlightsHigh,
        ShadowsLow, ShadowsHigh,
        SaturationLow, SaturationHigh,
        TemperatureLow, TemperatureHigh,
        TintLow, TintHigh,
        SepiaLow, SepiaHigh,
        SharpnessLow, SharpnessHigh
    };

    AdjustIcon(Kind kind, CZ::AKNode *parent = nullptr) noexcept;

protected:
    void draw(SkCanvas &canvas, const SkSize &size) override;

private:
    Kind m_kind;
};

}

#endif
