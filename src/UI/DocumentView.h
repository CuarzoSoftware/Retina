#ifndef RT_DOCUMENTVIEW_H
#define RT_DOCUMENTVIEW_H

#include <Core/Document.h>
#include <CZ/AK/Nodes/AKCanvas.h>
#include <CZ/skia/core/SkBitmap.h>
#include <CZ/AK/Input/AKKineticScroller.h>
#include <CZ/Core/CZSignal.h>
#include <CZ/Core/CZTimer.h>
#include <functional>
#include <optional>

namespace RT
{

/// What a drag in the view does (Preview's markup tools).
enum class Tool { TextSelect, Select, Sketch, Line, Arrow, Rectangle, Oval, Text, Note, Highlight };

/// Whether @p tool makes marks (not a selection tool).
inline bool Marks(Tool tool) noexcept { return tool != Tool::TextSelect && tool != Tool::Select; }

/**
 * @brief Shows a document's pages, zoomed and scrolled, and edits its marks.
 *
 * A picture is shown alone, centered. A PDF's pages are stacked (Continuous Scroll) or shown one
 * at a time (Single Page), over a gray background, each with a shadow.
 *
 * Wheel and touchpad scroll it; Ctrl + wheel and pinches zoom it around the pointer. The middle
 * button pans it.
 *
 * Drags do what the tool says: select an area (Select: pictures are cropped or copied by it),
 * select text (TextSelect, PDFs), or make a mark (the others). Pressing a mark selects it and
 * moves it; its handles resize it. Double clicking a text box or a note edits its text (see
 * onEditText).
 */
class DocumentView final : public CZ::AKCanvas
{
public:
    explicit DocumentView(CZ::AKNode *parent = nullptr) noexcept;
    ~DocumentView() noexcept;

    /// Shows @p doc (nullptr: nothing), zoomed to fit.
    void setDocument(Document *doc) noexcept;
    Document *document() const noexcept { return m_doc; }

    /* Zoom */

    /// View points per page unit.
    float zoom() const noexcept { return m_zoom; }

    /// Zooms around @p anchor (view coordinates; the center if none).
    void setZoom(float zoom, std::optional<SkPoint> anchor = std::nullopt) noexcept;
    void zoomIn() noexcept;
    void zoomOut() noexcept;
    void actualSize() noexcept;
    void zoomToFit() noexcept;
    void zoomToSelection() noexcept;
    bool fitting() const noexcept { return m_fit; }
    /// The current page is no wider than the view (nothing to scroll sideways).
    bool fitsWidth() const noexcept;
    static constexpr float MinZoom { 0.02f }, MaxZoom { 64.f };

    /* Pages */

    enum class Layout { Continuous, Single };
    void setPageLayout(Layout layout) noexcept;
    Layout pageLayout() const noexcept { return m_layout; }

    /// The page most in view.
    size_t currentPage() const noexcept { return m_currentPage; }
    /// goToPage() waits for the view to be laid out (currentPage() isn't that page yet).
    bool goingToPage() const noexcept { return m_pendingPage.has_value(); }

    /// Shows @p page at the top.
    void goToPage(size_t page) noexcept;

    void scrollBy(float dx, float dy) noexcept;

    /// Scrolls by a screen (PDFs: past the end, to the next page). Returns false at the end.
    bool pageDown(bool down) noexcept;

    /* Tools and marks */

    void setTool(Tool tool) noexcept;
    Tool tool() const noexcept { return m_tool; }

    /// The style of new marks (and of the selected one, see setStyle()).
    const Style &style() const noexcept { return m_style; }

    /// Sets the style of new marks, and of the selected mark (recorded).
    void setStyle(const Style &style, const std::string &actionName) noexcept;

    /// As setStyle(), for changes that come many in a row (e.g. a color dragged in the Colors
    /// window): recorded together, once they stop.
    void setStyleLive(const Style &style, const std::string &actionName) noexcept;

    /// The selected mark (index into the document's annotations).
    std::optional<size_t> selectedAnnotation() const noexcept { return m_selectedAnnotation; }
    void selectAnnotation(std::optional<size_t> index) noexcept;

    /// Every selected mark, sorted: the selected one (dragged, restyled) and those selected with it
    /// (from the marks' list), deleted together.
    std::vector<size_t> selectedAnnotations() const noexcept;

    /// Selects @p indexes, @p primary (one of them) the one dragged and restyled.
    void selectAnnotations(const std::vector<size_t> &indexes, size_t primary) noexcept;

    /**
     * @brief Adds @p image (e.g. pasted) to the current page as a mark that can be moved and resized.
     *
     * Centered in what's shown of the page, at its size unless larger than most of it (then
     * smaller, keeping its proportions), and selected. Recorded for undo as "Paste".
     */
    void addImage(const sk_sp<SkImage> &image) noexcept;

    /// Where a mark is in the view (to edit its text over it).
    SkRect annotationViewRect(size_t index) const noexcept;

    /// A mark not drawn (its text being edited over it), or none.
    void setHiddenAnnotation(std::optional<size_t> index) noexcept;

    /// Emitted to edit the text of a text box or a note (just made, or double clicked).
    std::function<void(size_t annotation)> onEditText;

    /// Emitted when a mark was added: highlighted text, a shape, a text box, a note... (@p annotation: its index).
    std::function<void(size_t annotation)> onAnnotationAdded;

    /* Area selection (Select tool) */

    bool hasSelection() const noexcept { return m_selection.has_value(); }

    /// The selected area of the picture, in pixels.
    SkIRect selectionPixels() const noexcept;
    void selectAll() noexcept;
    void clearSelection() noexcept;

    /// Deletes the selected marks, or the selected pixels (made transparent).
    void deleteSelection() noexcept;

    /* Text (PDFs) */

    bool hasTextSelection() const noexcept { return m_textSelection.has_value() && m_textSelection->from != m_textSelection->to; }
    std::string selectedText() const noexcept;

    /// The color the Highlight tool marks text with.
    void setHighlightColor(SkColor color) noexcept { m_highlightColor = color; }
    SkColor highlightColor() const noexcept { return m_highlightColor; }

    /// Marks the selected text (Highlight).
    void highlightSelection(SkColor color) noexcept;

    /// Finds @p query in every page (case insensitive), showing the first match.
    void setSearch(const std::string &query) noexcept;
    void nextMatch(bool forward) noexcept;
    size_t matchCount() const noexcept { return m_matches.size(); }
    size_t currentMatch() const noexcept { return m_currentMatch; }
    const std::string &searchQuery() const noexcept { return m_query; }

    /**
     * @brief The next left press on the picture picks the color under it (Adjust Color's eyedropper),
     *        given to @p done, instead of the tool's work. nullptr: stops picking.
     */
    void pickColor(std::function<void(SkColor)> done) noexcept;
    bool pickingColor() const noexcept { return (bool)m_pickColor; }

    /// Black background, no shadows (Slideshow).
    void setPresentation(bool presentation) noexcept;

    /// Zoom, page, selection or tool changed (toolbars and menus follow).
    CZ::CZSignal<> onStateChanged;

protected:
    void draw(SkCanvas &canvas, const SkSize &size) override;
    void layoutEvent(const CZ::CZLayoutEvent &e) override;
    void pointerButtonEvent(const CZ::CZPointerButtonEvent &e) override;
    void pointerMoveEvent(const CZ::CZPointerMoveEvent &e) override;
    void pointerEnterEvent(const CZ::CZPointerEnterEvent &e) override;
    void pointerLeaveEvent(const CZ::CZPointerLeaveEvent &e) override;
    void pointerScrollEvent(const CZ::CZPointerScrollEvent &e) override;
    bool event(const CZ::CZEvent &e) noexcept override;

private:
    std::function<void(SkColor)> m_pickColor;
    void updateCursor() noexcept;
    bool m_pointerInside { false };
    bool m_penCursorShown { false }; // The Sketch tool's pen (MApp::setCursorImage()) is shown
    /// Lays the pages out (for the zoom and the view's size), keeping the scroll in bounds.
    void relayout() noexcept;
    void clampScroll() noexcept;

    /// Where the content's origin is in the view (it's centered while smaller than the view).
    SkPoint origin() const noexcept;

    /// A page's rect in the view.
    SkRect pageViewRect(size_t page) const noexcept;

    /// Page units (unrotated) → view.
    SkMatrix pageMatrix(size_t page) const noexcept;

    /// The page under @p view (and where in it, in page units), if any (@p clampToPage: the nearest page).
    std::optional<std::pair<size_t, SkPoint>> pageAt(const SkPoint &view, bool clampToPage = false) const noexcept;

    float fitZoom(bool allowUpscale) const noexcept;
    void updateCurrentPage() noexcept;
    void changed() noexcept { onStateChanged.notify(); }

    /// The mark under @p view (topmost).
    std::optional<size_t> annotationAt(const SkPoint &view) const noexcept;

    /// The handle of the selected mark (0…3 corners or 0…1 ends) under @p view.
    std::optional<int> handleAt(const SkPoint &view) const noexcept;
    std::vector<SkPoint> handles(size_t index) const noexcept;

    /// The character nearest to @p pagePoint on @p page.
    size_t charAt(size_t page, const SkPoint &pagePoint) const noexcept;

    /// The selected text's boxes (merged per line).
    std::vector<SkRect> textSelectionBoxes() const noexcept;

    void drawPage(SkCanvas &c, size_t page, float deviceScale, bool &rendered) noexcept;

    /// The picture of a PDF's page to draw at @p scale pixels per point: sharp, or the one there is
    /// (scaled) while it's drawn again. nullptr if there's none yet.
    sk_sp<SkImage> pageImage(size_t page, float scale, bool &rendered) noexcept;

    /// Zooms as part of a gesture (pinch, Ctrl + wheel).
    void zoomLive(float zoom) noexcept;
    void endLiveZoom() noexcept;
    void drawOverlays(SkCanvas &c, size_t page) noexcept;
    SkBitmap m_marksBitmap; // Where drawOverlays() draws the marks (on the CPU), kept between frames

    Document *m_doc {};
    CZ::CZListener *m_docListener {}, *m_pageListener {};
    float m_zoom { 1.f };
    bool m_fit { true }, m_presentation { false };
    Layout m_layout { Layout::Continuous };
    SkPoint m_scroll {};

    // PDFs scroll kinetically (momentum, rubber band at the edges), like Preview. Pictures don't
    CZ::AKKineticScroller m_kinetic {
        [this]{ return m_scroll; },
        [this]{ return SkRect::MakeWH(std::max(0.f, m_contentSize.width() - size().width()), std::max(0.f, m_contentSize.height() - size().height())); },
        [this](SkPoint pos){ setScrollPosition(pos); },
        [this]{ return size(); } };
    void setScrollPosition(SkPoint pos) noexcept; // Unclamped (the rubber band)
    SkSize m_contentSize {};
    std::vector<SkRect> m_pageRects; // Content coordinates (Single: only the current page's is used)
    size_t m_currentPage { 0 };
    std::optional<size_t> m_pendingPage; // goToPage() before the view was laid out
    float pageScrollY(size_t page) const noexcept; // Where goToPage() scrolls to (continuous)
    float m_lastPageScrollY { -1.f }, m_lastHeight { 0.f }; // The scroll goToPage() left, the height at the last layout
    size_t m_lastPage { SIZE_MAX };
    Tool m_tool { Tool::Select };
    Style m_style;
    bool m_sizesChosen { false }; // By the user (see setStyle()): kept for other documents
    std::optional<size_t> m_hiddenAnnotation;
    SkColor m_highlightColor { HighlightColors[0] };

    std::optional<size_t> m_selectedAnnotation;
    std::vector<size_t> m_alsoSelected; // With m_selectedAnnotation (never without it)

    struct AreaSelection { size_t page; SkRect rect; SkSize pageSize; }; // pageSize: when made (resized, rotated: dropped)
    std::optional<AreaSelection> m_selection;

    struct TextSelection { size_t page; size_t from, to; };
    std::optional<TextSelection> m_textSelection;

    struct Match { size_t page; std::vector<SkRect> boxes; };
    std::string m_query;
    std::vector<Match> m_matches;
    size_t m_currentMatch { 0 };

    // A drag in progress
    enum class Drag { None, Pan, Create, Move, Handle, Area, AreaMove, AreaHandle, Text };
    Drag m_drag { Drag::None };
    SkPoint m_pressView {}, m_lastView {};
    size_t m_dragPage { 0 };
    SkPoint m_pressPage {};
    int m_dragHandle { 0 };
    std::optional<Annotation> m_creating;
    bool m_dragMoved { false };

    float m_pinchStartZoom { 1.f };
    CZ::CZTimer m_styleCommit; // See setStyleLive()
    std::string m_styleAction;
    void commitStyle() noexcept;

    // While zooming with a gesture the pages' pictures are only scaled: they're drawn again sharp
    // when it ends or pauses (m_zoomTimer)
    bool m_zooming { false };
    CZ::CZTimer m_zoomTimer;
};

}

#endif
