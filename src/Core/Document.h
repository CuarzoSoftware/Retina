#ifndef RT_DOCUMENT_H
#define RT_DOCUMENT_H

#include <Core/Adjustments.h>
#include <Core/Annotation.h>
#include <Core/Codec.h>
#include <Core/Pdf.h>
#include <CZ/Core/CZSignal.h>
#include <CZ/Core/CZWorker.h>
#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkImage.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace RT
{

/**
 * @brief A picture or a PDF opened in a window: its pages, the edits made to it and how to save it.
 *
 * A picture has one page, its pixels (State::bitmap). Rotating, flipping, cropping and resizing
 * it change them (its marks move along); its color adjustments are drawn through filters until
 * it's saved. Its marks (State::annotations) stay editable: saving draws everything into the file
 * (the document keeps them apart, so it can be saved again).
 *
 * A PDF's pages are drawn by poppler. Its marks are added to the file as PDF annotations when
 * it's saved (they're then part of its pages). Rotating turns the pages shown.
 *
 * Every edit goes through apply() (or setLive() and commit(), for a slider being dragged), which
 * records the state it replaces: undo() and redo() go back and forth through them.
 */
class Document
{
public:
    enum class Kind { Picture, PDF };

    struct State
    {
        std::shared_ptr<const SkBitmap> bitmap; ///< Picture
        std::vector<Annotation> annotations;
        Adjustments adjust;                     ///< Picture
        int rotation { 0 };                     ///< PDF: quarter turns clockwise, every page
    };

    /// Opens @p path (a picture or a PDF). @p needsPassword: a locked PDF (try again with @p password).
    static std::unique_ptr<Document> Open(const std::filesystem::path &path, const std::string &password, bool &needsPassword, std::string &error) noexcept;

    /// An untitled picture (e.g. New from Clipboard).
    static std::unique_ptr<Document> FromBitmap(const SkBitmap &bitmap) noexcept;

    Kind kind() const noexcept { return m_kind; }
    bool pdf() const noexcept { return m_kind == Kind::PDF; }

    /// Its file (empty if untitled).
    const std::filesystem::path &path() const noexcept { return m_path; }

    /// Its file's name ("Untitled" if none).
    std::string name() const noexcept;

    /// "PNG image", "PDF document"...
    const std::string &kindName() const noexcept { return m_kindName; }

    size_t pageCount() const noexcept;

    /// A page's size as it's shown (its rotation applied): pixels (pictures) or points (PDFs).
    SkSize pageSize(size_t page) const noexcept;

    /// A page's size before its rotation (the units of its marks).
    SkSize unrotatedPageSize(size_t page) const noexcept;

    /* Pictures */

    /// The picture (its pixels as they are, without adjustments or marks).
    sk_sp<SkImage> pictureImage() const noexcept;

    /// The picture as it would be saved: adjustments and marks drawn into it.
    bool flatten(SkBitmap &out) const noexcept;

    /* PDFs */

    Pdf *pdfFile() const noexcept { return m_pdf.get(); }

    /// A page as it was last drawn.
    struct PageImage
    {
        sk_sp<SkImage> image; ///< nullptr if it wasn't drawn yet (or it can't be)
        float scale { 0.f };  ///< The pixels per point asked for (0 if it wasn't drawn yet)
        uint64_t used { 0 };
    };

    /// A page as it was last drawn, at any scale. The last pages drawn are kept.
    PageImage pageImage(size_t page) noexcept;

    /// Draws a page at @p scale pixels per point, now (a complex page can take long).
    PageImage renderPage(size_t page, float scale) noexcept;

    /**
     * @brief Draws a page at @p scale pixels per point in another thread: onPageRendered is
     *        emitted once pageImage() has it.
     *
     * One page at a time: does nothing while there's another one being drawn (ask again once it's done).
     */
    void requestPage(size_t page, float scale) noexcept;

    /// Emitted when the page asked for with requestPage() is drawn.
    CZ::CZSignal<> onPageRendered;

    /// A small picture of a page (its longest side @p side pixels), kept.
    sk_sp<SkImage> thumbnail(size_t page, float side) noexcept;

    /* Edits */

    const State &state() const noexcept { return m_state; }

    /// Changes the state, recording it for undo as @p name ("Rotate", "Add Rectangle"...).
    void apply(const std::string &name, const std::function<void(State&)> &change) noexcept;

    /// Changes the state without recording it yet (e.g. while a slider is dragged): commit() does.
    void setLive(const std::function<void(State&)> &change) noexcept;

    /// Records the changes made with setLive() since the last commit as @p name.
    void commit(const std::string &name) noexcept;

    bool canUndo() const noexcept { return !m_undo.empty(); }
    bool canRedo() const noexcept { return !m_redo.empty(); }
    std::string undoName() const noexcept { return m_undo.empty() ? std::string() : m_undo.back().name; }
    std::string redoName() const noexcept { return m_redo.empty() ? std::string() : m_redo.back().name; }
    void undo() noexcept;
    void redo() noexcept;

    /// Whether it changed since it was opened or saved.
    bool modified() const noexcept { return m_version != m_savedVersion; }

    /* Picture edits (recorded) */

    /// Turns it a quarter (PDFs: the pages shown).
    void rotate(bool clockwise) noexcept;
    void flip(bool horizontal) noexcept;
    void crop(const SkIRect &rect) noexcept;
    void resize(SkISize size) noexcept;

    /* Saving */

    /// Whether save() writes its own file (a PDF, or a picture in a format Retina writes).
    bool canSave() const noexcept;

    /// Saves it over its file.
    bool save(std::string &error) noexcept;

    /// Writes it to @p path as @p format (a PDF's page @p page, unless as a PDF).
    bool exportTo(const std::filesystem::path &path, Format format, float quality, size_t page, std::string &error) noexcept;

    /// Its file's size (0 if untitled).
    uint64_t fileSize() const noexcept;

    /// Emitted after its state changes (edits, undo, redo, saved).
    CZ::CZSignal<> onChanged;

private:
    Document() = default;
    struct Entry
    {
        State state;
        std::string name;
        uint64_t version;
    };

    void changed() noexcept;
    void dropPageImages() noexcept;
    PageImage keepPageImage(size_t page, sk_sp<SkImage> image, float scale) noexcept;

    Kind m_kind { Kind::Picture };
    std::filesystem::path m_path;
    std::string m_kindName;
    std::string m_password;
    std::unique_ptr<Pdf> m_pdf;

    State m_state;
    std::optional<State> m_liveBase;
    std::vector<Entry> m_undo, m_redo;
    uint64_t m_version { 0 }, m_savedVersion { 0 }, m_nextVersion { 1 };

    // The picture as an image (made again when its bitmap changes)
    mutable sk_sp<SkImage> m_pictureImage;
    mutable const SkBitmap *m_pictureImageOf {};

    std::unordered_map<size_t, PageImage> m_pageImages, m_thumbnails;
    uint64_t m_useCounter { 0 };

    // Draws pages of m_pdf: destroyed before it (it waits for the one being drawn)
    std::unique_ptr<CZ::CZWorker> m_worker;
    bool m_requested { false }; // requestPage() is drawing one
};

}

#endif
