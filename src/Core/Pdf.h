#ifndef RT_PDF_H
#define RT_PDF_H

#include <Core/Annotation.h>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/core/SkPixmap.h>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace RT
{

/**
 * @brief A PDF file, read with poppler: its pages rendered as pictures, their text (to search
 *        and select it), its outline and its info. Saving adds marks to it as PDF annotations.
 *
 * Without poppler (built without RT_PDF) Open() always fails.
 */
class Pdf
{
public:
    /// Whether Retina was built with PDF support.
    static bool Supported() noexcept;

    /// Opens @p path (@p password for encrypted ones; @p needsPassword set if it's missing or wrong).
    static std::unique_ptr<Pdf> Open(const std::filesystem::path &path, const std::string &password, bool &needsPassword, std::string &error) noexcept;

    ~Pdf() noexcept;

    size_t pageCount() const noexcept { return m_sizes.size(); }

    /// A page's size, in points (as it's shown: its /Rotate applied).
    SkSize pageSize(size_t page) const noexcept { return page < m_sizes.size() ? m_sizes[page] : SkSize::Make(612.f, 792.f); }

    /// The page drawn at @p scale pixels per point, over white. The only method other threads can
    /// call (the ones that need the file wait for it meanwhile).
    sk_sp<SkImage> render(size_t page, float scale) const noexcept;

    /// A page's text and where each character is (points, top left origin).
    struct Text
    {
        std::string utf8;
        std::vector<SkRect> boxes;   ///< One per character
        std::vector<size_t> offsets; ///< Byte offset of each character in utf8 (plus the end)
    };

    /// The text of @p page (read the first time it's asked for).
    const Text &text(size_t page) const noexcept;

    /// An entry of the outline (table of contents).
    struct OutlineItem
    {
        std::string title;
        size_t page;
        int level;
    };

    const std::vector<OutlineItem> &outline() const noexcept { return m_outline; }

    /// Title, Author, Subject, Creator, Producer, Version, Created (only those it has).
    std::vector<std::pair<std::string, std::string>> info() const noexcept;

    /**
     * @brief The annotations Retina can edit, read from the file (and no longer drawn by render()):
     *        squares, circles, free text, notes and highlights from any app, and Retina's own lines,
     *        arrows and sketches.
     */
    const std::vector<Annotation> &annotations() const noexcept { return m_annotations; }

    /**
     * @brief Saves a copy of @p source as @p destination with @p annotations added (as PDF
     *        annotations: squares, circles, lines, free text, notes, highlights, sketches as
     *        stamps). The annotations of @p source that annotations() would read are replaced:
     *        @p annotations is the whole set (deleted ones are dropped).
     */
    static bool Save(const std::filesystem::path &source, const std::string &password, const std::filesystem::path &destination,
                     const std::vector<Annotation> &annotations, std::string &error) noexcept;

    /// Writes a one page PDF showing @p pixmap at @p dpi.
    static bool WritePicture(const SkPixmap &pixmap, float dpi, const std::filesystem::path &path, std::string &error) noexcept;

private:
    Pdf() = default;
    struct Imp;
    std::unique_ptr<Imp> m_imp;
    std::vector<SkSize> m_sizes;
    std::vector<OutlineItem> m_outline;
    std::vector<Annotation> m_annotations;
    mutable std::vector<std::unique_ptr<Text>> m_texts;
};

}

#endif
