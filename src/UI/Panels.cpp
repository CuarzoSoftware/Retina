#include <UI/Panels.h>
#include <Core/Codec.h>
#include <CZ/AK/AKTheme.h>
#include <CZ/Core/Events/CZKeyboardKeyEvent.h>
#include <linux/input-event-codes.h>
#include <cmath>
#include <format>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/Core/Events/CZColorSchemeEvent.h>
#include <CZ/Core/CZCore.h>
#include <CZ/Marco/MApp.h>
#include <CZ/Marco/Roles/MHelpTag.h>
#include <CZ/Core/Utils/CZStringUtils.h>

using namespace CZ;

namespace RT
{

/* Panel */

Panel::Panel(const std::string &title, float width, bool hud) noexcept : MPanelWindow(title)
{
    layout().setWidth(width);
    setAllowedCapabilities(0); // Not maximized, minimized or fullscreen: a panel
    setClosesOnEscape(true);

    // Popover's blur, but a more opaque tint: through Popover's own a dark picture behind the panel
    // turns it gray in the light scheme (and a light one washes out the dark scheme's). A HUD's is
    // always dark, the blur still showing through.
    CZ::MBlurMaterial material { CZ::MBlurMaterial::Popover };
    material.tint = hud ? CZ::CZAdaptiveColor(0xC4262422, 0xC4262422) : CZ::CZAdaptiveColor(0xEBF2F2F2, 0xE0262626);
    setBlurMaterial(material);

    if (hud)
        rootNode()->pinColorScheme(CZ::CZColorScheme::Dark);

    setTitleCentered(false);
    titleText.setTextColor(CZ::AKTheme::Label);
    titleBar.layout().setHeight(36.f);
    titleBar.layout().setPadding(YGEdgeHorizontal, 12.f);
    titleBar.layout().setGap(YGGutterColumn, 12.f);
    content.layout().setPadding(YGEdgeHorizontal, 16.f);
    content.layout().setPadding(YGEdgeBottom, 16.f);
    content.layout().setPadding(YGEdgeTop, 4.f);
    content.layout().setGap(YGGutterRow, 8.f);
}

Panel::~Panel() noexcept
{
    delete m_listener;
}

void Panel::setDocument(Document *doc) noexcept
{
    if (m_doc == doc)
        return;

    delete m_listener;
    m_listener = nullptr;
    m_doc = doc;

    if (m_doc)
        m_listener = m_doc->onChanged.subscribe(this, [this]{ refresh(); });

    refresh();
}

/* Adjust Color */

AdjustColorWindow::AdjustColorWindow() noexcept : Panel("Adjust Color", 340.f, true)
{
    using I = AdjustIcon;
    const struct { const char *name; float Adjustments::*field; float min, max; I::Kind low, high; bool groupEnd; } params[] {
        { "Exposure",    &Adjustments::exposure,    -2.f, 2.f, I::ApertureClosed, I::ApertureOpen,    false },
        { "Contrast",    &Adjustments::contrast,    -1.f, 1.f, I::ContrastLow,    I::ContrastHigh,    false },
        { "Highlights",  &Adjustments::highlights,  -1.f, 1.f, I::HighlightsLow,  I::HighlightsHigh,  false },
        { "Shadows",     &Adjustments::shadows,     -1.f, 1.f, I::ShadowsLow,     I::ShadowsHigh,     true },
        { "Saturation",  &Adjustments::saturation,  -1.f, 1.f, I::SaturationLow,  I::SaturationHigh,  false },
        { "Temperature", &Adjustments::temperature, -1.f, 1.f, I::TemperatureLow, I::TemperatureHigh, false },
        { "Tint",        &Adjustments::tint,        -1.f, 1.f, I::TintLow,        I::TintHigh,        false },
        { "Sepia",       &Adjustments::sepia,        0.f, 1.f, I::SepiaLow,       I::SepiaHigh,       true },
        { "Sharpness",   &Adjustments::sharpness,   -1.f, 1.f, I::SharpnessLow,   I::SharpnessHigh,   true } };

    content.layout().setGap(YGGutterRow, 6.f);

    // Levels
    m_levels.layout().setMargin(YGEdgeTop, 4.f);
    m_levels.onChanged = [this](float black, float mid, float white) {
        if (document() && !document()->pdf())
            document()->setLive([=](Document::State &s){
                s.adjust.blackPoint = black;
                s.adjust.midtones = mid;
                s.adjust.whitePoint = white;
            });
    };
    m_levels.onReleased = [this]{
        if (document())
            document()->commit("Adjust Color");
    };

    m_autoBox.layout().setJustifyContent(YGJustifyCenter);
    m_autoBox.layout().setMargin(YGEdgeVertical, 8.f);
    m_auto.layout().setMinWidth(130.f);
    m_auto.onClick.subscribe(this, [this](const auto &){
        // From the picture's own colors (the shown histogram is of the adjusted ones)
        if (document() && !document()->pdf() && m_histogramOf)
            document()->apply("Auto Levels", [h = Histogram::Of(m_small)](Document::State &s){ s.adjust.autoLevels(h); });
    });

    AKNode *last { separator() };
    last->insertAfter(&m_autoBox);

    for (const auto &p : params)
    {
        Row row;
        row.field = p.field;
        row.min = p.min;
        row.max = p.max;
        row.box = std::make_unique<AKContainer>(YGFlexDirectionRow, false, &content);
        row.box->insertAfter(last);
        last = row.box.get();
        row.box->layout().setAlignItems(YGAlignCenter);
        row.box->layout().setGap(YGGutterColumn, 8.f);
        row.box->layout().setHeight(26.f);

        // The label, right aligned (Tint's eyedropper before it)
        row.labelBox = std::make_unique<AKContainer>(YGFlexDirectionRow, false, row.box.get());
        row.labelBox->layout().setWidth(96.f);
        row.labelBox->layout().setFlexShrink(0.f);
        row.labelBox->layout().setJustifyContent(YGJustifyFlexEnd);
        row.labelBox->layout().setAlignItems(YGAlignCenter);
        row.labelBox->layout().setGap(YGGutterColumn, 10.f);

        if (p.field == &Adjustments::tint)
        {
            m_eyedropper = std::make_unique<AKToolbarButton>("colorize", row.labelBox.get());
            MHelpTag::Set(m_eyedropper.get(), "Click a gray or white area of the picture to correct its color");
            m_eyedropper->onClick.subscribe(this, [this](const auto &){
                if (!onPickColor || !document() || document()->pdf())
                    return;

                const bool picking { !m_eyedropper->checked() };
                setPicking(picking);

                if (!picking)
                {
                    onPickColor(nullptr);
                    return;
                }

                onPickColor([this](SkColor color){
                    setPicking(false);

                    if (document() && !document()->pdf())
                        document()->apply("Adjust Color", [color](Document::State &s){ s.adjust.neutralize(color); });
                });
            });
        }

        row.label = std::make_unique<AKText>(std::string(p.name) + ":", row.labelBox.get());
        row.label->setFontSize(13.f);
        row.label->setTextColor(AKTheme::Label);
        row.low = std::make_unique<AdjustIcon>(p.low, row.box.get());
        row.slider = std::make_unique<AKSlider>(row.box.get());
        row.slider->setStyle(AKSlider::Style::Linear);
        row.slider->layout().setFlex(1.f);
        row.slider->setTickCount(3);
        row.slider->setFillColor(CZAdaptiveColor(0)); // Only the knob (0 isn't at an end)
        row.slider->setDefaultValue((0.f - p.min) / (p.max - p.min)); // Double click: no change
        row.high = std::make_unique<AdjustIcon>(p.high, row.box.get());

        float Adjustments::*field { p.field };
        const float min { p.min }, max { p.max };
        AKSlider *slider { row.slider.get() };

        slider->onValueChanged.subscribe(this, [this, field, min, max](SkScalar v){
            if (!document() || document()->pdf())
                return;

            float value { min + float(v) * (max - min) };

            // Snaps to no change
            if (std::abs(value) < (max - min) * 0.02f)
                value = 0.f;

            document()->setLive([field, value](Document::State &s){ s.adjust.*field = value; });
        });
        slider->onReleased.subscribe(this, [this](SkScalar){
            if (document())
                document()->commit("Adjust Color");
        });

        m_rows.emplace_back(std::move(row));

        if (p.groupEnd)
        {
            AKSolidColor *sep { separator() };
            sep->insertAfter(last);
            last = sep;
        }
    }

    m_buttons.insertAfter(last);
    m_buttons.layout().setJustifyContent(YGJustifyCenter);
    m_buttons.layout().setMargin(YGEdgeTop, 4.f);
    m_reset.layout().setMinWidth(130.f);

    // Light gray, not the accent color: neither is a default button
    for (AKButton *button : { &m_auto, &m_reset })
    {
        button->setStyle(AKButton::Style::Secondary);
    }
    m_reset.onClick.subscribe(this, [this](const auto &){
        if (document() && !document()->state().adjust.identity())
            document()->apply("Reset Colors", [](Document::State &s){ s.adjust = {}; });
    });

    refresh();
}

AKSolidColor *AdjustColorWindow::separator() noexcept
{
    auto &sep { m_separators.emplace_back(std::make_unique<AKSolidColor>(AKTheme::Separator, &content)) };
    sep->layout().setHeight(1.f);
    sep->layout().setMargin(YGEdgeVertical, 6.f);
    return sep.get();
}

void AdjustColorWindow::setPicking(bool picking) noexcept
{
    if (m_eyedropper)
        m_eyedropper->setChecked(picking);
}

void AdjustColorWindow::refresh() noexcept
{
    const Document *doc { document() };
    const bool enabled { doc && !doc->pdf() && doc->state().bitmap };
    const Adjustments adjust { enabled ? doc->state().adjust : Adjustments() };

    titleText.setText(doc ? "Adjust Color – " + doc->name() : "Adjust Color");

    // The adjusted picture's: counted again on a small copy when they change (cheap enough for
    // every step of a drag)
    if (!enabled)
    {
        m_histogramOf.reset();
        m_small.reset();
        m_histogramAdjust.reset();
    }
    else
    {
        if (m_histogramOf != doc->state().bitmap)
        {
            m_histogramOf = doc->state().bitmap;
            const SkBitmap &full { *m_histogramOf };
            const float scale { std::min(1.f, 256.f / float(std::max(full.width(), full.height()))) };
            // In half floats: the averaged pixels keep their fractions (a smooth histogram)
            m_small.allocPixels(SkImageInfo::Make(std::max(1, int(full.width() * scale)), std::max(1, int(full.height() * scale)), kRGBA_F16_SkColorType, kPremul_SkAlphaType));
            m_small.eraseColor(SK_ColorTRANSPARENT);
            SkCanvas canvas { m_small };
            canvas.drawImageRect(full.asImage(), SkRect::Make(m_small.bounds()), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            m_small.setImmutable();
            m_histogramAdjust.reset();
        }

        if (m_histogramAdjust != adjust)
        {
            m_histogramAdjust = adjust;
            m_histogram = Histogram::Of(m_small, adjust); // In floating point (not the 8-bit tone table's levels)
        }
    }

    m_levels.set(enabled ? &m_histogram : nullptr, adjust.blackPoint, adjust.midtones, adjust.whitePoint);

    for (Row &row : m_rows)
        row.slider->setValue((adjust.*row.field - row.min) / (row.max - row.min));

    m_auto.setEnabled(enabled);
    m_eyedropper->setEnabled(enabled);
    m_reset.setEnabled(enabled && !adjust.identity());

    if (!enabled)
        setPicking(false);
}

/* Inspector */

InspectorWindow::InspectorWindow() noexcept : Panel("Inspector", 320.f)
{
    content.layout().setGap(YGGutterRow, 2.f);
    refresh();
}

void InspectorWindow::refresh() noexcept
{
    std::vector<std::pair<std::string, std::string>> info;
    Document *doc { document() };

    if (doc)
    {
        info.emplace_back("Name", doc->name());
        info.emplace_back("Kind", doc->kindName());

        if (doc->fileSize() > 0)
            info.emplace_back("Size", CZStringUtils::FormatBytes(doc->fileSize()));

        if (doc->pdf())
        {
            info.emplace_back("Pages", std::to_string(doc->pageCount()));
            const SkSize page { doc->unrotatedPageSize(0) };
            info.emplace_back("Page Size", std::format("{:.1f} × {:.1f} cm", page.width() / 72.f * 2.54f, page.height() / 72.f * 2.54f));

            if (doc->pdfFile())
                for (auto &entry : doc->pdfFile()->info())
                    info.emplace_back(entry);
        }
        else if (doc->state().bitmap)
        {
            const auto &bitmap { *doc->state().bitmap };
            info.emplace_back("Dimensions", std::format("{} × {} pixels", bitmap.width(), bitmap.height()));
            info.emplace_back("Has Alpha", bitmap.isOpaque() ? "No" : "Yes");
        }

        if (!doc->state().annotations.empty())
            info.emplace_back("Marks", std::to_string(doc->state().annotations.size()));

        if (!doc->path().empty())
            info.emplace_back("Where", doc->path().parent_path().string());
    }
    else
        info.emplace_back("", "No document");

    while (m_rows.size() > info.size())
        m_rows.pop_back();

    while (m_rows.size() < info.size())
    {
        auto row { std::make_unique<AKInfoRow>("", "", &content) };
        row->setLabelWidth(80.f);
        row->setValueWidth(200.f);
        m_rows.emplace_back(std::move(row));
    }

    for (size_t i = 0; i < info.size(); i++)
    {
        m_rows[i]->setLabel(info[i].first.empty() ? "" : info[i].first + ":");
        m_rows[i]->setValue(info[i].second);
    }
}

}
