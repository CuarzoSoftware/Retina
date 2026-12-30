#include <UI/DocumentView.h>
#include <CZ/AK/AKTheme.h>
#include <CZ/Core/Events/CZLayoutEvent.h>
#include <CZ/Core/Events/CZPointerButtonEvent.h>
#include <CZ/Core/Events/CZPointerMoveEvent.h>
#include <CZ/Core/Events/CZPointerEnterEvent.h>
#include <CZ/Core/Events/CZPointerLeaveEvent.h>
#include <CZ/Marco/MApp.h>
#include <CZ/Marco/MScreen.h>
#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/Core/Events/CZPointerScrollEvent.h>
#include <CZ/Core/Events/CZPointerPinchBeginEvent.h>
#include <CZ/Core/Events/CZPointerPinchUpdateEvent.h>
#include <CZ/skia/core/SkBlurTypes.h>
#include <CZ/skia/core/SkMaskFilter.h>
#include <CZ/skia/core/SkPathEffect.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkPathBuilder.h>
#include <CZ/skia/core/SkSamplingOptions.h>
#include <CZ/skia/effects/SkDashPathEffect.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <cmath>

using namespace CZ;

namespace RT
{

static constexpr float Margin { 24.f };     // Around the pages (view points)
static constexpr float PageGap { 12.f };    // Between pages (Continuous Scroll)
static constexpr UInt32 ZoomPauseMs { 150 }; // Without zooming, in a gesture: pages drawn sharp
static constexpr float HandleRadius { 5.f };
static constexpr SkColor SelectionBlue { 0xFF0A84FF };

DocumentView::DocumentView(AKNode *parent) noexcept : AKCanvas(parent)
{
    AKNode::layout().setFlex(1.f);
    enableChildrenClipping(true);
    setCursor(CZCursorShape::Default);
    userCaps.setFlag(UCTouchScrollEvents, !Marks(m_tool));
    m_zoomTimer.setCallback([this](CZTimer*){ endLiveZoom(); });
    m_styleCommit.setCallback([this](CZTimer*){ commitStyle(); });
}

DocumentView::~DocumentView() noexcept
{
    if (m_penCursorShown)
        if (auto app { MApp::Get() })
            app->clearCursorImage();

    delete m_docListener;
    delete m_pageListener;
}

void DocumentView::setDocument(Document *doc) noexcept
{
    m_kinetic.stop(); // Moved by something else
    if (m_doc == doc)
        return;

    commitStyle();

    delete m_docListener;
    delete m_pageListener;
    m_docListener = m_pageListener = nullptr;
    m_zoomTimer.stop();
    m_zooming = false;
    m_doc = doc;
    m_selectedAnnotation.reset();
    m_alsoSelected.clear();
    m_selection.reset();
    m_textSelection.reset();
    m_matches.clear();
    m_creating.reset();
    m_drag = Drag::None;
    m_scroll = {};
    m_currentPage = 0;
    m_pendingPage.reset();

    // New marks' text and lines: sized for the page (a big photo's pixels are tiny on screen),
    // unless sizes were chosen
    if (m_doc && !m_sizesChosen)
    {
        const SkSize page { m_doc->unrotatedPageSize(0) };
        const float side { std::max(1.f, std::min(page.width(), page.height())) };
        m_style.fontSize = std::round(std::clamp(side * 0.04f, 12.f, 1000.f));
        m_style.width = std::round(std::clamp(side * 0.004f, 2.f, 100.f));
    }

    if (m_doc)
    {
        m_pageListener = m_doc->onPageRendered.subscribe(this, [this]{ redraw(); });

        // Pages resized (rotated, cropped...): laid out again
        m_docListener = m_doc->onChanged.subscribe(this, [this]{
            if (m_selectedAnnotation && *m_selectedAnnotation >= m_doc->state().annotations.size())
                m_selectedAnnotation.reset();

            std::erase_if(m_alsoSelected, [this](size_t i){ return !m_selectedAnnotation || i >= m_doc->state().annotations.size(); });

            // The picture was rotated, cropped or resized: the area selected isn't there anymore
            if (m_selection && m_doc->unrotatedPageSize(m_selection->page) != m_selection->pageSize)
                m_selection.reset();

            if (m_fit)
                m_zoom = fitZoom(true);

            relayout();
            redraw();
        });

        // Selection tools follow the kind of document (marks stay)
        if (!Marks(m_tool))
            m_tool = m_doc->pdf() ? Tool::TextSelect : Tool::Select;
        else if (!m_doc->pdf() && (m_tool == Tool::Note || m_tool == Tool::Highlight))
            m_tool = Tool::Select;

        userCaps.setFlag(UCTouchScrollEvents, !Marks(m_tool));

        if (!m_query.empty())
            setSearch(m_query);
    }

    // Big pictures fit the window; small ones at their size. PDFs fit the window's width
    m_fit = true;
    m_zoom = fitZoom(m_doc && m_doc->pdf());
    relayout();
    redraw();
    changed();
}

/* ----------------------------------------- Layout ----------------------------------------- */

float DocumentView::fitZoom(bool allowUpscale) const noexcept
{
    if (!m_doc)
        return 1.f;

    const SkSize view { size() };
    const float margin { m_presentation ? 0.f : Margin };
    const float vw { std::max(1.f, view.width() - 2.f * margin) }, vh { std::max(1.f, view.height() - 2.f * margin) };
    float zoom;

    if (m_doc->pdf() && m_layout == Layout::Continuous && !m_presentation)
    {
        float maxWidth { 1.f };

        float maxHeight { 1.f };

        for (size_t i = 0; i < m_doc->pageCount(); i++)
        {
            const SkSize page { m_doc->pageSize(i) };
            maxWidth = std::max(maxWidth, page.width());
            maxHeight = std::max(maxHeight, page.height());
        }

        // Each whole page fits, a gap above and below: centered (see goToPage()), the pages
        // before and after it are just out of the view
        const float pageVh { std::max(1.f, view.height() - 2.f * PageGap) };
        zoom = std::min(vw / maxWidth, pageVh / maxHeight);
    }
    else
    {
        const SkSize page { m_doc->pageSize(m_currentPage) };
        zoom = std::min(vw / std::max(1.f, page.width()), vh / std::max(1.f, page.height()));
    }

    if (!allowUpscale)
        zoom = std::min(zoom, 1.f);

    return std::clamp(zoom, MinZoom, MaxZoom);
}

void DocumentView::relayout() noexcept
{
    m_pageRects.clear();
    m_contentSize = {};

    if (!m_doc || size().isEmpty())
        return;

    const size_t count { m_doc->pageCount() };
    const float margin { m_presentation ? 0.f : Margin };
    m_currentPage = std::min(m_currentPage, count - 1);
    m_pageRects.resize(count, SkRect::MakeEmpty());

    if (m_layout == Layout::Single || !m_doc->pdf())
    {
        const SkSize page { m_doc->pageSize(m_currentPage) };
        m_pageRects[m_currentPage] = SkRect::MakeXYWH(margin, margin, page.width() * m_zoom, page.height() * m_zoom);
        m_contentSize = SkSize::Make(page.width() * m_zoom + 2.f * margin, page.height() * m_zoom + 2.f * margin);
    }
    else
    {
        float width { 0.f };

        for (size_t i = 0; i < count; i++)
            width = std::max(width, m_doc->pageSize(i).width() * m_zoom);

        const float contentWidth { width + 2.f * margin };
        float y { margin };

        for (size_t i = 0; i < count; i++)
        {
            const SkSize page { m_doc->pageSize(i) };
            const float w { page.width() * m_zoom }, h { page.height() * m_zoom };
            m_pageRects[i] = SkRect::MakeXYWH((contentWidth - w) / 2.f, y, w, h);
            y += h + PageGap;
        }

        m_contentSize = SkSize::Make(contentWidth, y - PageGap + margin);
    }

    clampScroll();
}

void DocumentView::clampScroll() noexcept
{
    // Rubber-banded past an edge: it springs back by itself
    if (m_kinetic.active())
        return;

    const SkSize view { size() };
    m_scroll.fX = std::clamp(m_scroll.x(), 0.f, std::max(0.f, m_contentSize.width() - view.width()));
    m_scroll.fY = std::clamp(m_scroll.y(), 0.f, std::max(0.f, m_contentSize.height() - view.height()));
}

SkPoint DocumentView::origin() const noexcept
{
    const SkSize view { size() };
    return {
        m_contentSize.width() < view.width() ? (view.width() - m_contentSize.width()) / 2.f : -m_scroll.x(),
        m_contentSize.height() < view.height() ? (view.height() - m_contentSize.height()) / 2.f : -m_scroll.y() };
}

SkRect DocumentView::pageViewRect(size_t page) const noexcept
{
    if (page >= m_pageRects.size())
        return SkRect::MakeEmpty();

    if ((m_layout == Layout::Single || !m_doc->pdf()) && page != m_currentPage)
        return SkRect::MakeEmpty();

    return m_pageRects[page].makeOffset(origin());
}

float DocumentView::pageScrollY(size_t page) const noexcept
{
    // Centered if it fits (zoomed to fit: exactly), else from its top
    const SkRect &r { m_pageRects[page] };
    return r.height() + 2.f * PageGap <= size().height() + 0.5f ? r.centerY() - size().height() / 2.f : r.top() - Margin / 2.f;
}

bool DocumentView::fitsWidth() const noexcept
{
    if (!m_doc || m_currentPage >= m_pageRects.size())
        return true;

    return m_pageRects[m_currentPage].width() <= size().width() + 0.5f;
}

SkMatrix DocumentView::pageMatrix(size_t page) const noexcept
{
    const SkRect r { pageViewRect(page) };
    const SkSize size { m_doc ? m_doc->unrotatedPageSize(page) : SkSize::Make(1.f, 1.f) };
    const float w { size.width() }, h { size.height() };
    SkMatrix rot;

    // Unrotated page units → as shown (quarter turns clockwise)
    switch (m_doc && m_doc->pdf() ? m_doc->state().rotation : 0)
    {
    case 1: rot.setAll(0.f, -1.f, h, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f); break;
    case 2: rot.setAll(-1.f, 0.f, w, 0.f, -1.f, h, 0.f, 0.f, 1.f); break;
    case 3: rot.setAll(0.f, 1.f, 0.f, -1.f, 0.f, w, 0.f, 0.f, 1.f); break;
    default: break;
    }

    SkMatrix m { SkMatrix::Translate(r.x(), r.y()) };
    m.preScale(m_zoom, m_zoom);
    m.preConcat(rot);
    return m;
}

std::optional<std::pair<size_t, SkPoint>> DocumentView::pageAt(const SkPoint &view, bool clampToPage) const noexcept
{
    if (!m_doc)
        return std::nullopt;

    std::optional<size_t> best;
    float bestDistance { 0.f };

    for (size_t i = 0; i < m_pageRects.size(); i++)
    {
        const SkRect r { pageViewRect(i) };

        if (r.isEmpty())
            continue;

        if (r.contains(view.x(), view.y()))
        {
            best = i;
            break;
        }

        if (clampToPage)
        {
            const float dx { std::max({ r.left() - view.x(), 0.f, view.x() - r.right() }) };
            const float dy { std::max({ r.top() - view.y(), 0.f, view.y() - r.bottom() }) };
            const float d { dx + dy };

            if (!best || d < bestDistance)
            {
                best = i;
                bestDistance = d;
            }
        }
    }

    if (!best)
        return std::nullopt;

    SkMatrix inverse;

    if (!pageMatrix(*best).invert(&inverse))
        return std::nullopt;

    SkPoint p { inverse.mapPoint(view) };

    if (clampToPage)
    {
        const SkSize s { m_doc->unrotatedPageSize(*best) };
        p.fX = std::clamp(p.x(), 0.f, s.width());
        p.fY = std::clamp(p.y(), 0.f, s.height());
    }

    return std::pair { *best, p };
}

void DocumentView::updateCurrentPage() noexcept
{
    if (!m_doc || m_layout == Layout::Single || !m_doc->pdf())
        return;

    // The page under the view's middle (or the closest one)
    const float middle { size().height() / 2.f };
    size_t current { m_currentPage };
    float best { -1.f };

    for (size_t i = 0; i < m_pageRects.size(); i++)
    {
        const SkRect r { pageViewRect(i) };
        const float d { r.top() > middle ? r.top() - middle : (r.bottom() < middle ? middle - r.bottom() : 0.f) };

        if (best < 0.f || d < best)
        {
            best = d;
            current = i;
        }
    }

    m_currentPage = current;
}

void DocumentView::layoutEvent(const CZLayoutEvent &e)
{
    AKCanvas::layoutEvent(e);

    if (e.changes.has(CZLayoutChangeSize))
        m_kinetic.stop();

    // Where in its current page the view is (continuous pages): the same once laid out again,
    // e.g. a page gone to before the window got its final size
    // (just gone to: gone to again)
    std::optional<std::pair<size_t, float>> anchor;
    bool atPage { false };

    if (m_doc && m_doc->pdf() && m_layout == Layout::Continuous && m_currentPage < m_pageRects.size() && m_pageRects[m_currentPage].height() > 0.f)
    {
        const SkRect &r { m_pageRects[m_currentPage] };
        anchor = { m_currentPage, (m_scroll.fY + m_lastHeight / 2.f - r.top()) / r.height() };
        atPage = std::abs(m_scroll.fY - m_lastPageScrollY) < 1.f && m_lastPage == m_currentPage;
    }

    if (m_fit)
        m_zoom = fitZoom(m_doc && (m_doc->pdf() || m_zoom > 1.f || m_presentation));

    relayout();

    if (anchor && !m_pendingPage && anchor->first < m_pageRects.size())
    {
        if (atPage)
            m_pendingPage = anchor->first;
        else
        {
            const SkRect &r { m_pageRects[anchor->first] };
            m_scroll.fY = r.top() + anchor->second * r.height() - size().height() / 2.f;
            clampScroll();
        }
    }

    m_lastHeight = size().height();

    if (m_pendingPage && !m_pageRects.empty())
    {
        const size_t page { *m_pendingPage };
        m_pendingPage.reset();
        goToPage(page);
    }
    else
        updateCurrentPage();

    redraw();
}

/* ------------------------------------------ Zoom ------------------------------------------ */

void DocumentView::setZoom(float zoom, std::optional<SkPoint> anchor) noexcept
{
    m_kinetic.stop(); // Moved by something else
    if (!m_doc)
        return;

    zoom = std::clamp(zoom, MinZoom, MaxZoom);
    const SkPoint at { anchor.value_or(SkPoint::Make(size().width() / 2.f, size().height() / 2.f)) };
    const auto before { pageAt(at, true) };

    m_zoom = zoom;
    m_fit = false;
    relayout();

    // The point under the anchor stays there
    if (before)
    {
        const SkPoint now { pageMatrix(before->first).mapPoint(before->second) };
        m_scroll += now - at;
        clampScroll();
    }

    updateCurrentPage();
    redraw();
    changed();
}

void DocumentView::zoomLive(float zoom) noexcept
{
    m_zooming = true;
    m_zoomTimer.start(ZoomPauseMs);
    setZoom(zoom, pointerPos());
}

void DocumentView::endLiveZoom() noexcept
{
    m_zoomTimer.stop();

    if (!m_zooming)
        return;

    m_zooming = false;
    redraw();
}

void DocumentView::zoomIn() noexcept { setZoom(m_zoom * 1.25f); }
void DocumentView::zoomOut() noexcept { setZoom(m_zoom / 1.25f); }
void DocumentView::actualSize() noexcept { setZoom(1.f); }

void DocumentView::zoomToFit() noexcept
{
    if (!m_doc)
        return;

    const size_t page { m_currentPage };
    m_fit = true;
    m_zoom = fitZoom(true);
    relayout();
    goToPage(page);
    changed();
}

void DocumentView::zoomToSelection() noexcept
{
    if (!m_doc || !m_selection)
        return;

    const SkRect area { m_selection->rect };

    if (area.width() < 1.f || area.height() < 1.f)
        return;

    const SkSize view { size() };
    const float zoom { std::clamp(std::min((view.width() - 2.f * Margin) / area.width(), (view.height() - 2.f * Margin) / area.height()), MinZoom, MaxZoom) };
    m_zoom = zoom;
    m_fit = false;
    relayout();

    // The area's center at the view's
    const SkPoint center { pageMatrix(m_selection->page).mapPoint(SkPoint::Make(area.centerX(), area.centerY())) };
    m_scroll += center - SkPoint::Make(view.width() / 2.f, view.height() / 2.f);
    clampScroll();
    updateCurrentPage();
    redraw();
    changed();
}

void DocumentView::setPageLayout(Layout layout) noexcept
{
    m_kinetic.stop(); // Moved by something else
    if (m_layout == layout)
        return;

    const size_t page { m_currentPage };
    m_layout = layout;

    if (m_fit)
        m_zoom = fitZoom(true);

    relayout();
    goToPage(page);
    changed();
}

void DocumentView::goToPage(size_t page) noexcept
{
    m_kinetic.stop(); // Moved by something else
    if (!m_doc || page >= m_doc->pageCount())
        return;

    if (m_layout == Layout::Single || !m_doc->pdf())
    {
        m_currentPage = page;

        if (m_fit)
            m_zoom = fitZoom(m_doc->pdf() || m_presentation);

        relayout();
        m_scroll = {};
    }
    else
    {
        // Not laid out yet: once it is
        if (page >= m_pageRects.size())
            m_pendingPage = page;
        else
        {
            m_scroll.fY = pageScrollY(page);
            clampScroll();
            m_lastPageScrollY = m_scroll.fY;
            m_lastPage = page;
        }

        m_currentPage = page;
    }

    m_textSelection.reset();
    redraw();
    changed();
}

void DocumentView::scrollBy(float dx, float dy) noexcept
{
    m_kinetic.stop(); // Keys and pictures move it right away
    const SkPoint before { m_scroll };
    m_scroll += SkVector::Make(dx, dy);
    clampScroll();

    if (before == m_scroll)
        return;

    const size_t page { m_currentPage };
    updateCurrentPage();
    redraw();

    if (page != m_currentPage)
        changed();
}

bool DocumentView::pageDown(bool down) noexcept
{
    if (!m_doc)
        return false;

    const SkPoint before { m_scroll };
    scrollBy(0.f, (down ? 1.f : -1.f) * std::max(40.f, size().height() - 40.f));

    if (before != m_scroll)
        return true;

    // At the end of a page shown alone: the next one
    if (m_layout == Layout::Single && m_doc->pdf())
    {
        if (down && m_currentPage + 1 < m_doc->pageCount())
        {
            goToPage(m_currentPage + 1);
            return true;
        }

        if (!down && m_currentPage > 0)
        {
            goToPage(m_currentPage - 1);
            m_scroll.fY = m_contentSize.height(); // Its bottom
            clampScroll();
            return true;
        }
    }

    return false;
}

void DocumentView::setPresentation(bool presentation) noexcept
{
    m_kinetic.stop(); // Moved by something else
    m_presentation = presentation;
    m_fit = true;
    m_zoom = fitZoom(true);
    relayout();
    goToPage(m_currentPage);
}

/* ------------------------------------------ Draw ------------------------------------------ */

sk_sp<SkImage> DocumentView::pageImage(size_t page, float scale, bool &rendered) noexcept
{
    const Document::PageImage last { m_doc->pageImage(page) };
    const float ratio { last.scale / scale };

    if (std::abs(ratio - 1.f) < 0.01f)
        return last.image;

    if (m_zooming)
    {
        // Drawing it again for every step would be slow: only if it's too blurry (or there's none)
        if (ratio < 1.f / 3.f || ratio > 3.f)
            m_doc->requestPage(page, scale);

        return last.image;
    }

    // Nothing to show meanwhile (or in a slideshow, always sharp): drawn now, one page per frame
    if (!rendered && (last.scale == 0.f || m_presentation))
    {
        rendered = true;
        return m_doc->renderPage(page, scale).image;
    }

    // Once it's done the view is drawn again, which asks for the next one
    m_doc->requestPage(page, scale);
    return last.image;
}

void DocumentView::drawPage(SkCanvas &c, size_t page, float deviceScale, bool &rendered) noexcept
{
    const SkRect r { pageViewRect(page) };
    const SkSize unrotated { m_doc->unrotatedPageSize(page) };

    if (!m_presentation)
    {
        // A soft shadow under it
        SkPaint shadow;
        shadow.setAntiAlias(true);
        shadow.setColor(m_doc->pdf() ? 0x50000000 : 0x30000000);
        shadow.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 3.f));
        c.drawRect(r.makeOffset(0.f, 1.5f), shadow);
    }

    c.save();
    c.concat(pageMatrix(page));
    const SkRect pageRect { SkRect::MakeWH(unrotated.width(), unrotated.height()) };

    if (m_doc->pdf())
    {
        SkPaint white;
        white.setColor(SK_ColorWHITE);
        c.drawRect(pageRect, white);

        const sk_sp<SkImage> image { pageImage(page, m_zoom * deviceScale, rendered) };

        if (image)
            c.drawImageRect(image, pageRect, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone), nullptr);
    }
    else if (auto image { m_doc->pictureImage() })
    {
        // Smooth, but sharp pixels when zoomed far in (like Preview)
        const bool pixels { m_zoom * deviceScale >= 4.f };
        const SkSamplingOptions sampling { pixels ? SkSamplingOptions(SkFilterMode::kNearest) : SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear) };
        SkPaint paint;
        paint.setImageFilter(m_doc->state().adjust.imageFilter(1.f));
        c.save();
        c.clipRect(pageRect);
        c.drawImageRect(image, pageRect, sampling, &paint);
        c.restore();
    }

    c.restore();
}

void DocumentView::drawOverlays(SkCanvas &c, size_t page) noexcept
{
    const SkSize unrotated { m_doc->unrotatedPageSize(page) };

    c.save();
    c.concat(pageMatrix(page));
    c.clipRect(SkRect::MakeWH(unrotated.width(), unrotated.height()));

    // Search matches (the current one stronger)
    for (size_t i = 0; i < m_matches.size(); i++)
    {
        if (m_matches[i].page != page)
            continue;

        SkPaint paint;
        paint.setColor(i == m_currentMatch ? 0x99FF9F0A : 0x66FFD60A);
        paint.setBlendMode(SkBlendMode::kMultiply);

        for (const SkRect &box : m_matches[i].boxes)
            c.drawRect(box.makeOutset(1.f, 1.f), paint);
    }

    // The text selected
    if (m_textSelection && m_textSelection->page == page)
    {
        SkPaint paint;
        paint.setColor(0x553D8BFF);

        for (const SkRect &box : textSelectionBoxes())
            c.drawRect(box, paint);
    }

    // Marks: drawn on the CPU (the same smooth edges as the saved file, whatever the GPU and its
    // driver do with paths), into a picture of only the part of the screen they cover
    const auto &marks { m_doc->state().annotations };
    std::vector<const Annotation*> shown;
    SkRect area { SkRect::MakeEmpty() };

    for (size_t i = 0; i < marks.size(); i++)
        if (marks[i].page == page && i != m_hiddenAnnotation)
            shown.push_back(&marks[i]);

    if (m_creating && m_creating->page == page)
        shown.push_back(&*m_creating);

    for (const Annotation *a : shown)
        area.join(a->bounds().makeOutset(2.f, 2.f)); // Antialiased edges

    SkIRect pixels { c.getTotalMatrix().mapRect(area).roundOut() };

    if (!shown.empty() && pixels.intersect(c.getDeviceClipBounds()))
    {
        const SkImageInfo info { SkImageInfo::MakeN32Premul(pixels.width(), pixels.height()) };

        if (m_marksBitmap.width() < info.width() || m_marksBitmap.height() < info.height())
            m_marksBitmap.allocPixels(SkImageInfo::MakeN32Premul(std::max(info.width(), m_marksBitmap.width()), std::max(info.height(), m_marksBitmap.height())));

        SkBitmap target;
        m_marksBitmap.extractSubset(&target, SkIRect::MakeSize(info.dimensions()));
        target.eraseColor(SK_ColorTRANSPARENT);

        {
            SkCanvas cpu { target };
            SkMatrix m { c.getTotalMatrix() };
            m.postTranslate(-float(pixels.x()), -float(pixels.y()));
            cpu.setMatrix(m);
            cpu.clipRect(SkRect::MakeWH(unrotated.width(), unrotated.height()));

            for (const Annotation *a : shown)
                a->draw(cpu);
        }

        // Pixel for pixel: no filtering
        c.save();
        c.resetMatrix();
        c.drawImage(target.asImage(), float(pixels.x()), float(pixels.y()));
        c.restore();
    }

    c.restore();
}

void DocumentView::draw(SkCanvas &c, const SkSize &size)
{
    const float deviceScale { std::max(1.f, c.getTotalMatrix().getScaleX()) };

    // Preview's gray (black for slideshows)
    const bool dark { colorScheme() == CZColorScheme::Dark };
    c.clear(m_presentation ? SK_ColorBLACK : (dark ? 0xFF1E1E1E : 0xFFE3E3E3));
    setOpaque();

    if (!m_doc)
        return;

    const SkRect view { SkRect::MakeSize(size) };
    bool rendered { false };

    for (size_t i = 0; i < m_pageRects.size(); i++)
    {
        const SkRect r { pageViewRect(i) };

        if (r.isEmpty() || !SkRect::Intersects(r.makeOutset(8.f, 8.f), view))
            continue;

        drawPage(c, i, deviceScale, rendered);
        drawOverlays(c, i);
    }

    // The marks selected with it: dashed frames
    for (size_t i : m_alsoSelected)
    {
        if (i >= m_doc->state().annotations.size())
            continue;

        const Annotation &a { m_doc->state().annotations[i] };

        if (pageViewRect(a.page).isEmpty())
            continue;

        SkPaint frame;
        frame.setAntiAlias(true);
        frame.setStyle(SkPaint::kStroke_Style);
        frame.setStrokeWidth(1.f);
        frame.setColor(SelectionBlue);
        const SkScalar dash[] { 4.f, 3.f };
        frame.setPathEffect(SkDashPathEffect::Make(dash, 2, 0.f));
        c.drawRect(pageMatrix(a.page).mapRect(a.bounds()).makeOutset(2.f, 2.f), frame);
    }

    // The selected mark: its handles, or a dashed frame
    if (m_selectedAnnotation && *m_selectedAnnotation < m_doc->state().annotations.size() &&
        !pageViewRect(m_doc->state().annotations[*m_selectedAnnotation].page).isEmpty())
    {
        const Annotation &a { m_doc->state().annotations[*m_selectedAnnotation] };
        const std::vector<SkPoint> points { handles(*m_selectedAnnotation) };

        SkPaint frame;
        frame.setAntiAlias(true);
        frame.setStyle(SkPaint::kStroke_Style);
        frame.setStrokeWidth(1.f);
        frame.setColor(SelectionBlue);

        if (points.empty() || a.kind == Annotation::Kind::Text || a.kind == Annotation::Kind::Image)
        {
            const SkRect bounds { pageMatrix(a.page).mapRect(a.bounds()) };
            const SkScalar dash[] { 4.f, 3.f };
            frame.setPathEffect(SkDashPathEffect::Make(dash, 2, 0.f));
            c.drawRect(bounds.makeOutset(2.f, 2.f), frame);
            frame.setPathEffect(nullptr);
        }

        SkPaint fill;
        fill.setAntiAlias(true);
        fill.setColor(SK_ColorWHITE);
        SkPaint ring { frame };
        ring.setStrokeWidth(1.5f);

        for (const SkPoint &p : points)
        {
            c.drawCircle(p, HandleRadius, fill);
            c.drawCircle(p, HandleRadius, ring);
        }
    }

    // The selected area: marching ants (white under black dashes) with handles
    if (m_selection && !pageViewRect(m_selection->page).isEmpty())
    {
        const SkRect r { pageMatrix(m_selection->page).mapRect(m_selection->rect) };
        SkPaint line;
        line.setStyle(SkPaint::kStroke_Style);
        line.setStrokeWidth(1.f);
        line.setColor(SK_ColorWHITE);
        c.drawRect(r, line);
        const SkScalar dash[] { 5.f, 4.f };
        line.setPathEffect(SkDashPathEffect::Make(dash, 2, 0.f));
        line.setColor(SK_ColorBLACK);
        c.drawRect(r, line);

        if (m_drag != Drag::Area)
        {
            SkPaint fill;
            fill.setAntiAlias(true);
            fill.setColor(SK_ColorWHITE);
            SkPaint ring;
            ring.setAntiAlias(true);
            ring.setStyle(SkPaint::kStroke_Style);
            ring.setStrokeWidth(1.5f);
            ring.setColor(SelectionBlue);

            for (const SkPoint &p : { SkPoint { r.left(), r.top() }, SkPoint { r.right(), r.top() }, SkPoint { r.right(), r.bottom() }, SkPoint { r.left(), r.bottom() } })
            {
                c.drawCircle(p, HandleRadius - 1.f, fill);
                c.drawCircle(p, HandleRadius - 1.f, ring);
            }
        }
    }
}

/* ------------------------------------------ Marks ------------------------------------------ */

std::vector<SkPoint> DocumentView::handles(size_t index) const noexcept
{
    const Annotation &a { m_doc->state().annotations[index] };
    const SkMatrix m { pageMatrix(a.page) };

    switch (a.kind)
    {
    case Annotation::Kind::Line:
    case Annotation::Kind::Arrow:
        return { m.mapPoint(a.a), m.mapPoint(a.b) };
    case Annotation::Kind::Rectangle:
    case Annotation::Kind::Oval:
    case Annotation::Kind::Text:
    case Annotation::Kind::Image:
    {
        const SkRect r { a.rect() };
        return { m.mapPoint({ r.left(), r.top() }), m.mapPoint({ r.right(), r.top() }),
                 m.mapPoint({ r.right(), r.bottom() }), m.mapPoint({ r.left(), r.bottom() }) };
    }
    default:
        return {};
    }
}

std::optional<int> DocumentView::handleAt(const SkPoint &view) const noexcept
{
    if (!m_doc || !m_selectedAnnotation || *m_selectedAnnotation >= m_doc->state().annotations.size() ||
        pageViewRect(m_doc->state().annotations[*m_selectedAnnotation].page).isEmpty())
        return std::nullopt;

    const auto points { handles(*m_selectedAnnotation) };

    for (size_t i = 0; i < points.size(); i++)
        if (SkPoint::Distance(points[i], view) <= HandleRadius + 3.f)
            return int(i);

    return std::nullopt;
}

std::optional<size_t> DocumentView::annotationAt(const SkPoint &view) const noexcept
{
    if (!m_doc)
        return std::nullopt;

    const auto &annotations { m_doc->state().annotations };

    for (size_t i = annotations.size(); i-- > 0; )
    {
        SkMatrix inverse;

        if (pageViewRect(annotations[i].page).isEmpty() || !pageMatrix(annotations[i].page).invert(&inverse))
            continue;

        if (annotations[i].hitTest(inverse.mapPoint(view), 4.f / m_zoom))
            return i;
    }

    return std::nullopt;
}

void DocumentView::addImage(const sk_sp<SkImage> &image) noexcept
{
    if (!m_doc || !image || image->width() <= 0 || image->height() <= 0)
        return;

    // The page shown at the view's center, and what's shown of it (page units)
    const SkPoint center { size().width() / 2.f, size().height() / 2.f };
    const auto at { pageAt(center, true) };
    const size_t page { at ? at->first : m_currentPage };
    const SkSize pageSize { m_doc->unrotatedPageSize(page) };
    SkRect shown { SkRect::MakeSize(pageSize) };
    SkMatrix inverse;

    if (pageMatrix(page).invert(&inverse))
        if (!shown.intersect(inverse.mapRect(SkRect::MakeSize(size()))))
            shown = SkRect::MakeSize(pageSize);

    // At most 80% of it, keeping the proportions
    const float scale { std::min({ 1.f, shown.width() * 0.8f / float(image->width()), shown.height() * 0.8f / float(image->height()) }) };
    const SkSize box { std::max(1.f, image->width() * scale), std::max(1.f, image->height() * scale) };

    Annotation a;
    a.kind = Annotation::Kind::Image;
    a.page = page;
    a.image = image;
    a.style.width = 0.f;
    a.a = { shown.centerX() - box.width() / 2.f, shown.centerY() - box.height() / 2.f };
    a.b = { a.a.x() + box.width(), a.a.y() + box.height() };

    m_doc->apply("Paste", [&a](Document::State &s){ s.annotations.push_back(a); });
    selectAnnotation(m_doc->state().annotations.size() - 1);

    if (onAnnotationAdded)
        onAnnotationAdded(m_doc->state().annotations.size() - 1);

    redraw();
}

SkRect DocumentView::annotationViewRect(size_t index) const noexcept
{
    if (!m_doc || index >= m_doc->state().annotations.size())
        return SkRect::MakeEmpty();

    const Annotation &a { m_doc->state().annotations[index] };
    return pageMatrix(a.page).mapRect(a.kind == Annotation::Kind::Note ? a.bounds() : a.rect());
}

void DocumentView::setHiddenAnnotation(std::optional<size_t> index) noexcept
{
    if (m_hiddenAnnotation == index)
        return;

    m_hiddenAnnotation = index;
    redraw();
}

std::vector<size_t> DocumentView::selectedAnnotations() const noexcept
{
    std::vector<size_t> out { m_alsoSelected };

    if (m_selectedAnnotation)
        out.push_back(*m_selectedAnnotation);

    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void DocumentView::selectAnnotations(const std::vector<size_t> &indexes, size_t primary) noexcept
{
    m_alsoSelected.clear();

    for (size_t i : indexes)
        if (i != primary)
            m_alsoSelected.push_back(i);

    if (m_selectedAnnotation == primary)
    {
        redraw();
        changed();
        return;
    }

    std::vector<size_t> also;
    std::swap(also, m_alsoSelected);
    selectAnnotation(primary); // Clears m_alsoSelected
    m_alsoSelected = std::move(also);
    redraw();
}

void DocumentView::selectAnnotation(std::optional<size_t> index) noexcept
{
    commitStyle(); // The colors being chosen were for the one selected until now

    if (!m_alsoSelected.empty())
    {
        m_alsoSelected.clear();
        redraw();

        if (m_selectedAnnotation == index)
            changed();
    }

    if (m_selectedAnnotation == index)
        return;

    m_selectedAnnotation = index;

    // Its style becomes the one of new marks (the style buttons show it)
    if (index && m_doc && *index < m_doc->state().annotations.size())
    {
        m_style = m_doc->state().annotations[*index].style;
        m_selection.reset();
    }

    redraw();
    changed();
}

void DocumentView::setStyle(const Style &style, const std::string &actionName) noexcept
{
    if (style.fontSize != m_style.fontSize || style.width != m_style.width)
        m_sizesChosen = true;

    m_style = style;

    if (m_doc && m_selectedAnnotation && *m_selectedAnnotation < m_doc->state().annotations.size())
    {
        const size_t i { *m_selectedAnnotation };
        m_doc->apply(actionName, [i, style](Document::State &s){ s.annotations[i].style = style; });
    }

    changed();
}

void DocumentView::setStyleLive(const Style &style, const std::string &actionName) noexcept
{
    m_style = style;

    if (m_doc && m_selectedAnnotation && *m_selectedAnnotation < m_doc->state().annotations.size())
    {
        const size_t i { *m_selectedAnnotation };
        m_doc->setLive([i, style](Document::State &s){ s.annotations[i].style = style; });
        m_styleAction = actionName;
        m_styleCommit.start(500);
    }

    changed();
}

void DocumentView::commitStyle() noexcept
{
    m_styleCommit.stop();

    if (m_doc && !m_styleAction.empty())
        m_doc->commit(m_styleAction);

    m_styleAction.clear();
}

void DocumentView::setTool(Tool tool) noexcept
{
    m_tool = tool;

    // A finger scrolls (held a moment first, it selects), unless it draws
    userCaps.setFlag(UCTouchScrollEvents, !Marks(tool));

    if (tool != Tool::TextSelect && tool != Tool::Highlight)
        m_textSelection.reset();

    if (tool != Tool::Select)
        m_selection.reset();

    m_pickColor = nullptr;
    updateCursor();
    redraw();
    changed();
}

// The Sketch tool's cursor, in a 24 pt box: a pencil pointing down-left, black with a white outline
static void DrawPenCursor(SkCanvas &c) noexcept
{
    SkPathBuilder b;
    b.moveTo(3.5f, 20.5f);
    b.lineTo(5.5f, 14.8f);
    b.lineTo(15.6f, 4.7f);
    b.lineTo(19.3f, 8.4f);
    b.lineTo(9.2f, 18.5f);
    b.close();
    const SkPath body { b.detach() };

    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStrokeAndFill_Style);
    p.setStrokeJoin(SkPaint::kRound_Join);
    p.setStrokeWidth(3.f);
    p.setColor(SK_ColorWHITE);
    c.drawPath(body, p);

    p.setStyle(SkPaint::kFill_Style);
    p.setColor(SK_ColorBLACK);
    c.drawPath(body, p);

    // The tip's collar and the eraser's band
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1.f);
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setColor(SK_ColorWHITE);
    c.drawLine(5.9f, 15.2f, 8.8f, 18.1f, p);
    c.drawLine(13.6f, 6.7f, 17.3f, 10.4f, p);
}

void DocumentView::updateCursor() noexcept
{
    const Tool tool { m_tool };
    const bool crosshair { m_pickColor || tool == Tool::Select || (Marks(tool) && tool != Tool::Highlight) };
    setCursor(crosshair ? CZCursorShape::Crosshair : (tool == Tool::TextSelect || tool == Tool::Highlight ? CZCursorShape::Text : CZCursorShape::Default));

    // The pen: an image for the whole app, so only while the pointer is over the view
    const bool pen { !m_pickColor && tool == Tool::Sketch && m_pointerInside };

    if (pen == m_penCursorShown)
        return;

    auto app { MApp::Get() };

    if (!app)
        return;

    m_penCursorShown = false;

    if (!pen)
    {
        app->clearCursorImage();
        return;
    }

    Int32 scale { 1 };

    for (const MScreen *screen : app->screens())
        scale = std::max(scale, screen->props().scale);

    constexpr Int32 Size { 24 };
    SkBitmap bitmap;

    if (!bitmap.tryAllocPixels(SkImageInfo::MakeN32Premul(Size * scale, Size * scale)))
        return;

    bitmap.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas { bitmap };
    canvas.scale(float(scale), float(scale));
    DrawPenCursor(canvas);
    m_penCursorShown = app->setCursorImage(bitmap.pixmap(), SkIPoint::Make(3, 21), scale);
}

void DocumentView::pointerEnterEvent(const CZPointerEnterEvent &e)
{
    AKCanvas::pointerEnterEvent(e);
    m_pointerInside = true;
    updateCursor();
}

void DocumentView::pointerLeaveEvent(const CZPointerLeaveEvent &e)
{
    AKCanvas::pointerLeaveEvent(e);
    m_pointerInside = false;
    updateCursor();
}

void DocumentView::pickColor(std::function<void(SkColor)> done) noexcept
{
    m_pickColor = std::move(done);
    updateCursor();
}

/* ---------------------------------------- Selection ---------------------------------------- */

SkIRect DocumentView::selectionPixels() const noexcept
{
    if (!m_doc || m_doc->pdf() || !m_selection)
        return SkIRect::MakeEmpty();

    SkIRect r { m_selection->rect.round() };
    const SkSize page { m_doc->unrotatedPageSize(0) };

    if (!r.intersect(SkIRect::MakeWH(int(page.width()), int(page.height()))))
        return SkIRect::MakeEmpty();

    return r;
}

void DocumentView::selectAll() noexcept
{
    if (!m_doc)
        return;

    if (m_doc->pdf())
    {
        // The page's text
        const auto &text { m_doc->pdfFile()->text(m_currentPage) };
        m_textSelection = TextSelection { m_currentPage, 0, text.boxes.size() };
    }
    else
    {
        const SkSize page { m_doc->unrotatedPageSize(0) };
        m_selection = AreaSelection { 0, SkRect::MakeWH(page.width(), page.height()), page };
        m_selectedAnnotation.reset();
        m_alsoSelected.clear();
    }

    redraw();
    changed();
}

void DocumentView::clearSelection() noexcept
{
    m_selection.reset();
    m_textSelection.reset();
    m_selectedAnnotation.reset();
    m_alsoSelected.clear();
    redraw();
    changed();
}

void DocumentView::deleteSelection() noexcept
{
    if (!m_doc)
        return;

    if (m_selectedAnnotation && *m_selectedAnnotation < m_doc->state().annotations.size())
    {
        const std::vector<size_t> doomed { selectedAnnotations() };
        m_selectedAnnotation.reset();
        m_alsoSelected.clear();

        // One step to undo, from the last (the indexes before it stay right)
        m_doc->apply("Delete", [doomed](Document::State &s){
            for (auto i = doomed.rbegin(); i != doomed.rend(); i++)
                if (*i < s.annotations.size())
                    s.annotations.erase(s.annotations.begin() + long(*i));
        });
        changed();
        return;
    }

    // The selected pixels made transparent
    const SkIRect area { selectionPixels() };

    if (area.isEmpty() || !m_doc->state().bitmap)
        return;

    SkBitmap bitmap;

    if (!bitmap.tryAllocPixels(m_doc->state().bitmap->info()))
        return;

    m_doc->state().bitmap->readPixels(bitmap.pixmap());
    bitmap.erase(SK_ColorTRANSPARENT, area);
    bitmap.setImmutable();
    auto shared { std::make_shared<const SkBitmap>(bitmap) };
    m_doc->apply("Delete", [shared](Document::State &s){ s.bitmap = shared; });
}

/* ------------------------------------------ Text ------------------------------------------ */

size_t DocumentView::charAt(size_t page, const SkPoint &p) const noexcept
{
    const auto &boxes { m_doc->pdfFile()->text(page).boxes };
    size_t best { 0 };
    float bestScore { -1.f };

    for (size_t i = 0; i < boxes.size(); i++)
    {
        const SkRect &b { boxes[i] };

        if (b.isEmpty())
            continue;

        // Same line first: the vertical distance weighs more
        const float dy { std::max({ b.top() - p.y(), 0.f, p.y() - b.bottom() }) };
        const float dx { std::max({ b.left() - p.x(), 0.f, p.x() - b.right() }) };
        const float score { dy * 8.f + dx };

        if (bestScore < 0.f || score < bestScore)
        {
            bestScore = score;
            best = i;
        }
    }

    // Past its middle: after it
    if (best < boxes.size() && p.x() > boxes[best].centerX())
        best++;

    return std::min(best, boxes.size());
}

static std::vector<SkRect> Merged(const std::vector<SkRect> &boxes, size_t from, size_t to) noexcept
{
    std::vector<SkRect> out;

    for (size_t i = from; i < to && i < boxes.size(); i++)
    {
        const SkRect &b { boxes[i] };

        if (b.isEmpty())
            continue;

        // The same line: joined
        if (!out.empty() && std::abs(out.back().centerY() - b.centerY()) < b.height() * 0.5f && b.left() >= out.back().left() - 1.f)
            out.back().join(b);
        else
            out.push_back(b);
    }

    return out;
}

std::vector<SkRect> DocumentView::textSelectionBoxes() const noexcept
{
    if (!m_doc || !m_doc->pdfFile() || !m_textSelection)
        return {};

    const auto [from, to] { std::minmax(m_textSelection->from, m_textSelection->to) };
    return Merged(m_doc->pdfFile()->text(m_textSelection->page).boxes, from, to);
}

std::string DocumentView::selectedText() const noexcept
{
    if (!hasTextSelection() || !m_doc->pdfFile())
        return {};

    const auto &text { m_doc->pdfFile()->text(m_textSelection->page) };
    const auto [from, to] { std::minmax(m_textSelection->from, m_textSelection->to) };

    if (to >= text.offsets.size())
        return {};

    return text.utf8.substr(text.offsets[from], text.offsets[to] - text.offsets[from]);
}

void DocumentView::highlightSelection(SkColor color) noexcept
{
    if (!hasTextSelection())
        return;

    Annotation a;
    a.kind = Annotation::Kind::Highlight;
    a.page = m_textSelection->page;
    a.boxes = textSelectionBoxes();
    a.style = m_style;
    a.style.fill = color;
    m_textSelection.reset();
    m_doc->apply("Highlight", [&a](Document::State &s){ s.annotations.push_back(a); });
    changed();

    if (onAnnotationAdded)
        onAnnotationAdded(m_doc->state().annotations.size() - 1);
}

static std::string Lower(std::string s) noexcept
{
    for (char &c : s)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return s;
}

void DocumentView::setSearch(const std::string &query) noexcept
{
    m_query = query;
    m_matches.clear();
    m_currentMatch = 0;

    if (!m_doc || !m_doc->pdfFile() || query.empty())
    {
        redraw();
        changed();
        return;
    }

    const std::string q { Lower(query) };

    for (size_t page = 0; page < m_doc->pageCount(); page++)
    {
        const auto &text { m_doc->pdfFile()->text(page) };
        const std::string lower { Lower(text.utf8) };

        for (size_t at = lower.find(q); at != std::string::npos; at = lower.find(q, at + q.size()))
        {
            // Bytes → characters
            const size_t from { size_t(std::lower_bound(text.offsets.begin(), text.offsets.end(), at) - text.offsets.begin()) };
            const size_t to { size_t(std::lower_bound(text.offsets.begin(), text.offsets.end(), at + q.size()) - text.offsets.begin()) };
            m_matches.push_back({ page, Merged(text.boxes, from, to) });
        }
    }

    // From the page shown
    for (size_t i = 0; i < m_matches.size(); i++)
        if (m_matches[i].page >= m_currentPage)
        {
            m_currentMatch = i;
            break;
        }

    if (!m_matches.empty())
    {
        m_currentMatch = std::min(m_currentMatch, m_matches.size() - 1);
        nextMatch(true);
        nextMatch(false); // Shows the current one
    }

    redraw();
    changed();
}

void DocumentView::nextMatch(bool forward) noexcept
{
    if (m_matches.empty())
        return;

    m_currentMatch = (m_currentMatch + (forward ? 1 : m_matches.size() - 1)) % m_matches.size();
    const Match &match { m_matches[m_currentMatch] };

    if (m_layout == Layout::Single && match.page != m_currentPage)
        goToPage(match.page);

    // In view, about a third from the top
    if (!match.boxes.empty())
    {
        const SkRect r { pageMatrix(match.page).mapRect(match.boxes.front()) };

        if (r.top() < 0.f || r.bottom() > size().height() || r.left() < 0.f || r.right() > size().width())
        {
            m_kinetic.stop();
            m_scroll.fY += r.top() - size().height() / 3.f;
            m_scroll.fX += r.centerX() - size().width() / 2.f;
            clampScroll();
            updateCurrentPage();
        }
    }

    redraw();
    changed();
}

/* ------------------------------------------ Input ------------------------------------------ */

void DocumentView::pointerScrollEvent(const CZPointerScrollEvent &e)
{
    AKCanvas::pointerScrollEvent(e);

    if (!m_doc)
        return;

    const bool wheel { e.source == CZPointerScrollEvent::Wheel || e.source == CZPointerScrollEvent::WheelLegacy };

    // Ctrl + wheel: zoom around the pointer
    if (Ctrl())
    {
        if (e.hasY && e.axes.y() != 0.f)
            zoomLive(m_zoom * std::pow(1.0025f, -e.axes.y() * (wheel ? 4.f : 1.f)));
        return;
    }

    if (m_doc->pdf())
    {
        m_kinetic.scrollEvent(e);
        return;
    }

    const float speed { wheel ? 3.f : 1.f };
    scrollBy(e.hasX ? e.axes.x() * speed : 0.f, e.hasY ? e.axes.y() * speed : 0.f);
}

void DocumentView::setScrollPosition(SkPoint pos) noexcept
{
    if (pos == m_scroll)
        return;

    m_scroll = pos;
    const size_t page { m_currentPage };
    updateCurrentPage();
    redraw();

    if (page != m_currentPage)
        changed();
}

bool DocumentView::event(const CZEvent &e) noexcept
{
    // Touchpad pinches zoom around the pointer
    switch (e.type())
    {
    case CZEvent::Type::PointerPinchBegin:
        m_pinchStartZoom = m_zoom;
        return true;
    case CZEvent::Type::PointerPinchUpdate:
        if (m_doc)
            zoomLive(m_pinchStartZoom * static_cast<const CZPointerPinchUpdateEvent&>(e).scale);
        return true;
    case CZEvent::Type::PointerPinchEnd:
        endLiveZoom();
        return true;
    default:
        return AKCanvas::event(e);
    }
}

static Annotation::Kind KindFor(Tool tool) noexcept
{
    switch (tool)
    {
    case Tool::Line:      return Annotation::Kind::Line;
    case Tool::Arrow:     return Annotation::Kind::Arrow;
    case Tool::Oval:      return Annotation::Kind::Oval;
    case Tool::Sketch:    return Annotation::Kind::Sketch;
    case Tool::Text:      return Annotation::Kind::Text;
    case Tool::Note:      return Annotation::Kind::Note;
    case Tool::Highlight: return Annotation::Kind::Highlight;
    default:              return Annotation::Kind::Rectangle;
    }
}

static const char *NameOf(Annotation::Kind kind) noexcept
{
    switch (kind)
    {
    case Annotation::Kind::Line:      return "Add Line";
    case Annotation::Kind::Arrow:     return "Add Arrow";
    case Annotation::Kind::Rectangle: return "Add Rectangle";
    case Annotation::Kind::Oval:      return "Add Oval";
    case Annotation::Kind::Sketch:    return "Add Sketch";
    case Annotation::Kind::Text:      return "Add Text";
    case Annotation::Kind::Note:      return "Add Note";
    case Annotation::Kind::Highlight: return "Highlight";
    case Annotation::Kind::Image:     return "Paste";
    }
    return "Add";
}

void DocumentView::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    AKCanvas::pointerButtonEvent(e);

    if (!m_doc)
        return;

    const SkPoint p { pointerPos() };

    if (e.button == BTN_MIDDLE)
    {
        m_drag = e.pressed ? Drag::Pan : Drag::None;
        m_lastView = p;
        grabPointer(e.pressed);
        return;
    }

    if (e.button != BTN_LEFT)
        return;

    if (m_pickColor)
    {
        if (!e.pressed)
            return;

        auto done { std::move(m_pickColor) };
        m_pickColor = nullptr;
        updateCursor();
        const auto at { pageAt(p) };
        const auto &bitmap { m_doc->state().bitmap };

        if (!at || m_doc->pdf() || !bitmap)
            return;

        // The average of a few pixels around it (a single one may be noise)
        const int cx { int(at->second.x()) }, cy { int(at->second.y()) };
        float r {}, g {}, b {}, n {};

        for (int y = cy - 2; y <= cy + 2; y++)
            for (int x = cx - 2; x <= cx + 2; x++)
            {
                if (x < 0 || y < 0 || x >= bitmap->width() || y >= bitmap->height())
                    continue;

                const SkColor c { bitmap->getColor(x, y) };
                r += SkColorGetR(c); g += SkColorGetG(c); b += SkColorGetB(c); n++;
            }

        if (n > 0.f)
            done(SkColorSetRGB(U8CPU(r / n), U8CPU(g / n), U8CPU(b / n)));
        return;
    }

    if (!e.pressed)
    {
        const Drag drag { m_drag };
        m_drag = Drag::None;
        grabPointer(false);

        switch (drag)
        {
        case Drag::Create:
            if (m_creating)
            {
                Annotation a { std::move(*m_creating) };
                m_creating.reset();
                const float min { 3.f / m_zoom };
                const bool big { a.kind == Annotation::Kind::Sketch ? a.points.size() >= 2
                                 : (std::abs(a.b.x() - a.a.x()) > min || std::abs(a.b.y() - a.a.y()) > min) };

                if (big)
                {
                    m_doc->apply(NameOf(a.kind), [&a](Document::State &s){ s.annotations.push_back(a); });
                    selectAnnotation(m_doc->state().annotations.size() - 1);

                    if (onAnnotationAdded)
                        onAnnotationAdded(m_doc->state().annotations.size() - 1);
                }
            }
            break;
        case Drag::Move:
            if (m_dragMoved)
                m_doc->commit("Move");
            break;
        case Drag::Handle:
            if (m_dragMoved)
                m_doc->commit("Resize");
            break;
        case Drag::Area:
            if (m_selection && (m_selection->rect.width() * m_zoom < 3.f || m_selection->rect.height() * m_zoom < 3.f))
                m_selection.reset();
            break;
        case Drag::Text:
            if (m_tool == Tool::Highlight)
                highlightSelection(m_highlightColor);
            break;
        default:
            break;
        }

        redraw();
        changed();
        return;
    }

    // Pressed
    m_pressView = m_lastView = p;
    m_dragMoved = false;
    const bool twice { doubleClick() };
    grabPointer(true);

    // A handle of the selected mark
    if (const auto handle { handleAt(p) })
    {
        m_drag = Drag::Handle;
        m_dragHandle = *handle;
        return;
    }

    // A mark (not while sketching or highlighting: they draw over marks)
    if (m_tool != Tool::Sketch && m_tool != Tool::Highlight)
        if (const auto index { annotationAt(p) })
        {
            selectAnnotation(index);
            const auto kind { m_doc->state().annotations[*index].kind };

            if (twice && (kind == Annotation::Kind::Text || kind == Annotation::Kind::Note) && onEditText)
            {
                m_drag = Drag::None;
                grabPointer(false);
                onEditText(*index);
                return;
            }

            m_drag = Drag::Move;
            return;
        }

    // The selected area: moved, or resized from a corner
    if (m_selection && m_tool == Tool::Select)
    {
        const SkRect r { pageMatrix(m_selection->page).mapRect(m_selection->rect) };
        const SkPoint corners[] { { r.left(), r.top() }, { r.right(), r.top() }, { r.right(), r.bottom() }, { r.left(), r.bottom() } };

        for (int i = 0; i < 4; i++)
            if (SkPoint::Distance(corners[i], p) <= HandleRadius + 3.f)
            {
                m_drag = Drag::AreaHandle;
                m_dragHandle = i;
                return;
            }

        if (r.contains(p.x(), p.y()))
        {
            m_drag = Drag::AreaMove;
            return;
        }
    }

    selectAnnotation(std::nullopt);
    const auto hit { pageAt(p) };

    if (!hit)
    {
        m_selection.reset();
        m_textSelection.reset();
        m_drag = Drag::None;
        redraw();
        changed();
        return;
    }

    const auto [page, point] { *hit };
    m_dragPage = page;
    m_pressPage = point;

    switch (m_tool)
    {
    case Tool::Select:
        m_selection = AreaSelection { page, SkRect::MakeXYWH(point.x(), point.y(), 0.f, 0.f), m_doc->unrotatedPageSize(page) };
        m_drag = Drag::Area;
        break;
    case Tool::TextSelect:
    case Tool::Highlight:
    {
        if (!m_doc->pdfFile())
            break;

        const size_t c { charAt(page, point) };
        m_textSelection = TextSelection { page, c, c };
        m_drag = Drag::Text;
        break;
    }
    case Tool::Note:
    case Tool::Text:
    {
        // Made right away, its text edited
        Annotation a;
        a.kind = KindFor(m_tool);
        a.page = page;
        a.style = m_style;
        a.a = point;
        a.b = m_tool == Tool::Note ? point + SkVector::Make(Annotation::NoteSize, Annotation::NoteSize)
                                   : point + SkVector::Make(std::max(160.f, m_style.fontSize * 9.f), m_style.fontSize * 1.6f);
        m_drag = Drag::None;
        grabPointer(false);
        m_doc->apply(NameOf(a.kind), [&a](Document::State &s){ s.annotations.push_back(a); });
        selectAnnotation(m_doc->state().annotations.size() - 1);

        if (onAnnotationAdded) // Before its text is edited: the sidebar shown may move it
            onAnnotationAdded(m_doc->state().annotations.size() - 1);

        if (onEditText)
            onEditText(m_doc->state().annotations.size() - 1);
        break;
    }
    default:
    {
        Annotation a;
        a.kind = KindFor(m_tool);
        a.page = page;
        a.style = m_style;
        a.a = a.b = point;
        a.points = { point };
        m_creating = std::move(a);
        m_drag = Drag::Create;
        break;
    }
    }

    redraw();
    changed();
}

void DocumentView::pointerMoveEvent(const CZPointerMoveEvent &e)
{
    AKCanvas::pointerMoveEvent(e);

    if (!m_doc || m_drag == Drag::None)
        return;

    const SkPoint p { pointerPos() };
    const SkVector delta { p - m_lastView };
    m_lastView = p;

    if (SkPoint::Distance(p, m_pressView) > 2.f)
        m_dragMoved = true;

    // The pointer in the page the drag started in (clamped to it)
    const auto pagePoint { [this](const SkPoint &view, size_t page) {
        SkMatrix inverse;
        if (!pageMatrix(page).invert(&inverse))
            inverse.reset(); // A page with no size: as is
        SkPoint pt { inverse.mapPoint(view) };
        const SkSize s { m_doc->unrotatedPageSize(page) };
        return SkPoint::Make(std::clamp(pt.x(), 0.f, s.width()), std::clamp(pt.y(), 0.f, s.height()));
    } };

    // A view vector in page units
    const auto pageVector { [this](const SkVector &v, size_t page) {
        SkMatrix inverse;
        if (!pageMatrix(page).invert(&inverse))
            inverse.reset(); // A page with no size: as is
        return inverse.mapVector(v.x(), v.y());
    } };

    switch (m_drag)
    {
    case Drag::Pan:
        scrollBy(-delta.x(), -delta.y());
        break;
    case Drag::Create:
    {
        if (!m_creating)
            break;

        const SkPoint pt { pagePoint(p, m_creating->page) };

        if (m_creating->kind == Annotation::Kind::Sketch)
        {
            if (SkPoint::Distance(pt, m_creating->points.back()) * m_zoom >= 1.5f)
                m_creating->points.push_back(pt);
        }
        else if (Shift() && (m_creating->kind == Annotation::Kind::Rectangle || m_creating->kind == Annotation::Kind::Oval))
        {
            // Square, circle
            const SkVector d { pt - m_creating->a };
            const float side { std::max(std::abs(d.x()), std::abs(d.y())) };
            m_creating->b = m_creating->a + SkVector::Make(std::copysign(side, d.x()), std::copysign(side, d.y()));
        }
        else
            m_creating->b = pt;

        redraw();
        break;
    }
    case Drag::Move:
    {
        if (!m_selectedAnnotation)
            break;

        const size_t i { *m_selectedAnnotation };
        const SkVector d { pageVector(delta, m_doc->state().annotations[i].page) };
        m_doc->setLive([i, d](Document::State &s){ s.annotations[i].offset(d.x(), d.y()); });
        break;
    }
    case Drag::Handle:
    {
        if (!m_selectedAnnotation)
            break;

        const size_t i { *m_selectedAnnotation };
        const SkPoint pt { pagePoint(p, m_doc->state().annotations[i].page) };
        const int handle { m_dragHandle };

        m_doc->setLive([i, pt, handle](Document::State &s){
            Annotation &a { s.annotations[i] };

            if (a.kind == Annotation::Kind::Line || a.kind == Annotation::Kind::Arrow)
            {
                (handle == 0 ? a.a : a.b) = pt;
                return;
            }

            // The corner dragged follows, the opposite one stays
            SkRect r { a.rect() };

            // A picture keeps its proportions: the corner goes as far as the larger move allows
            if (a.kind == Annotation::Kind::Image && a.image && a.image->height() > 0)
            {
                const SkPoint fixed { handle == 0 || handle == 3 ? r.right() : r.left(),
                                      handle == 0 || handle == 1 ? r.bottom() : r.top() };
                const float aspect { float(a.image->width()) / float(a.image->height()) };
                const float sx { handle == 0 || handle == 3 ? -1.f : 1.f }, sy { handle == 0 || handle == 1 ? -1.f : 1.f };
                const float w { std::max({ 1.f, (pt.x() - fixed.x()) * sx, (pt.y() - fixed.y()) * sy * aspect }) };
                const SkPoint corner { fixed.x() + sx * w, fixed.y() + sy * w / aspect };
                a.a = fixed;
                a.b = corner;
                return;
            }

            if (handle == 0 || handle == 3) r.fLeft = pt.x(); else r.fRight = pt.x();
            if (handle == 0 || handle == 1) r.fTop = pt.y(); else r.fBottom = pt.y();
            a.a = { r.left(), r.top() };
            a.b = { r.right(), r.bottom() };
        });
        break;
    }
    case Drag::Area:
    {
        if (!m_selection)
            break;

        SkPoint pt { pagePoint(p, m_selection->page) };

        // Square with Shift
        if (Shift())
        {
            const SkVector d { pt - m_pressPage };
            const float side { std::max(std::abs(d.x()), std::abs(d.y())) };
            pt = m_pressPage + SkVector::Make(std::copysign(side, d.x()), std::copysign(side, d.y()));
        }

        m_selection->rect = SkRect::MakeLTRB(std::min(pt.x(), m_pressPage.x()), std::min(pt.y(), m_pressPage.y()),
                                             std::max(pt.x(), m_pressPage.x()), std::max(pt.y(), m_pressPage.y()));
        redraw();
        changed();
        break;
    }
    case Drag::AreaMove:
    {
        if (!m_selection)
            break;

        const SkVector d { pageVector(delta, m_selection->page) };
        const SkSize s { m_doc->unrotatedPageSize(m_selection->page) };
        SkRect r { m_selection->rect.makeOffset(d.x(), d.y()) };
        r.offset(std::clamp(r.left(), 0.f, std::max(0.f, s.width() - r.width())) - r.left(),
                 std::clamp(r.top(), 0.f, std::max(0.f, s.height() - r.height())) - r.top());
        m_selection->rect = r;
        redraw();
        break;
    }
    case Drag::AreaHandle:
    {
        if (!m_selection)
            break;

        const SkPoint pt { pagePoint(p, m_selection->page) };
        SkRect r { m_selection->rect };
        if (m_dragHandle == 0 || m_dragHandle == 3) r.fLeft = pt.x(); else r.fRight = pt.x();
        if (m_dragHandle == 0 || m_dragHandle == 1) r.fTop = pt.y(); else r.fBottom = pt.y();
        r.sort();
        m_selection->rect = r;
        redraw();
        changed();
        break;
    }
    case Drag::Text:
    {
        if (!m_textSelection)
            break;

        m_textSelection->to = charAt(m_textSelection->page, pagePoint(p, m_textSelection->page));
        redraw();
        break;
    }
    default:
        break;
    }
}

}
