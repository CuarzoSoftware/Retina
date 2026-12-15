#ifndef RT_PANELS_H
#define RT_PANELS_H

#include <CZ/Marco/Nodes/MVibrancyView.h>
#include <Core/Document.h>
#include <CZ/Marco/Roles/MToplevel.h>
#include <CZ/AK/Nodes/AKButton.h>
#include <CZ/AK/Nodes/AKContainer.h>
#include <CZ/AK/Nodes/AKInfoRow.h>
#include <CZ/AK/Nodes/AKSlider.h>
#include <CZ/AK/Nodes/AKSolidColor.h>
#include <CZ/AK/Nodes/AKToolbarButton.h>
#include <UI/Widgets.h>
#include <functional>
#include <CZ/AK/Nodes/AKText.h>
#include <CZ/AK/Nodes/AKWindowButtonGroup.h>
#include <CZ/Core/CZSignal.h>
#include <memory>
#include <optional>
#include <vector>

namespace RT
{

/// A small window beside a viewer window (Adjust Color, Inspector): follows its document.
class Panel : public CZ::MToplevel
{
public:
    /// @p hud: dark whatever the system's color scheme (Preview's HUD panels, e.g. Adjust Color).
    Panel(const std::string &title, float width, bool hud = false) noexcept;
    ~Panel() noexcept;

    /// Shows @p doc (nullptr: none).
    void setDocument(Document *doc) noexcept;
    Document *document() const noexcept { return m_doc; }

    CZ::MVibrancyView background { this }; // What's behind it, blurred (like cz-desk's Get Info windows)
    CZ::AKContainer header { YGFlexDirectionRow, false, this }; // Window buttons and title (moves the window)
    CZ::AKWindowButtonGroup windowButtons { &header };
    CZ::AKText titleText { "", &header };
    CZ::AKContainer content { YGFlexDirectionColumn, false, this };

protected:
    /// The document or its state changed.
    virtual void refresh() noexcept = 0;
    void keyboardKeyEvent(const CZ::CZKeyboardKeyEvent &e) override;

private:
    void applyHud() noexcept;
    Document *m_doc {};
    CZ::CZListener *m_listener {};
    bool m_hud;
};

/**
 * @brief Preview's Adjust Color panel: levels (the histogram's handles, Auto Levels), exposure,
 *        contrast, highlights, shadows, saturation, temperature, tint (and its eyedropper),
 *        sepia and sharpness of a picture (Reset All).
 *
 * Dragging a slider or a handle changes the picture live; released, it's an undoable change.
 */
class AdjustColorWindow final : public Panel
{
public:
    AdjustColorWindow() noexcept;

    /// Picks a color in the picture (the eyedropper's), calling @p done with it (nullptr: stops).
    std::function<void(std::function<void(SkColor)> done)> onPickColor;

    /// The eyedropper stopped picking (another tool, or the picture was clicked).
    void setPicking(bool picking) noexcept;

protected:
    void refresh() noexcept override;

private:
    struct Row
    {
        std::unique_ptr<CZ::AKContainer> box, labelBox;
        std::unique_ptr<CZ::AKText> label;
        std::unique_ptr<AdjustIcon> low, high;
        std::unique_ptr<CZ::AKSlider> slider;
        float Adjustments::*field;
        float min, max;
    };
    CZ::AKSolidColor *separator() noexcept;
    LevelsView m_levels { &content };
    CZ::AKContainer m_autoBox { YGFlexDirectionRow, false, &content };
    CZ::AKButton m_auto { "Auto Levels", &m_autoBox };
    std::vector<Row> m_rows;
    std::vector<std::unique_ptr<CZ::AKSolidColor>> m_separators;
    std::unique_ptr<CZ::AKToolbarButton> m_eyedropper;
    CZ::AKContainer m_buttons { YGFlexDirectionRow, false, &content };
    CZ::AKButton m_reset { "Reset All", &m_buttons };
    // The histogram of the adjusted picture, counted on a small copy of it
    std::shared_ptr<const SkBitmap> m_histogramOf; // The bitmap m_small is a copy of
    SkBitmap m_small;
    std::optional<Adjustments> m_histogramAdjust; // The adjustments m_histogram counts
    Histogram m_histogram;
};

/// Preview's Inspector: the file's name, kind, size, dimensions, where it is (a PDF's info too).
class InspectorWindow final : public Panel
{
public:
    InspectorWindow() noexcept;

protected:
    void refresh() noexcept override;

private:
    std::vector<std::unique_ptr<CZ::AKInfoRow>> m_rows;
};

}

#endif
