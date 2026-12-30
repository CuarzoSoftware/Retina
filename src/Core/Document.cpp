#include <Core/Document.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkPaint.h>
#include <CZ/skia/core/SkSamplingOptions.h>
#include <algorithm>
#include <cmath>

namespace fs = std::filesystem;
using namespace CZ;

namespace RT
{

static constexpr size_t MaxUndo { 60 };
static constexpr size_t MaxPageImages { 12 }; // Pages kept drawn (more if they're small)
static constexpr int64_t MaxPagePixels { 32 * 1024 * 1024 };
static constexpr size_t MaxThumbnails { 400 };

static std::string Lower(std::string s) noexcept
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return std::tolower(c); });
    return s;
}

std::unique_ptr<Document> Document::Open(const fs::path &path, const std::string &password, bool &needsPassword, std::string &error) noexcept
{
    std::unique_ptr<Document> doc { new Document() };
    doc->m_path = fs::absolute(path);
    needsPassword = false;

    std::error_code ec;

    if (fs::is_directory(path, ec))
    {
        error = "It's a folder.";
        return nullptr;
    }

    // A PDF by its extension or its first bytes
    bool isPdf { Lower(path.extension().string()) == ".pdf" };

    if (!isPdf)
        if (FILE *f { fopen(path.c_str(), "rb") })
        {
            char head[5] {};
            isPdf = fread(head, 1, 5, f) == 5 && std::string_view(head, 5) == "%PDF-";
            fclose(f);
        }

    if (isPdf)
    {
        doc->m_kind = Kind::PDF;
        doc->m_kindName = "PDF document";
        doc->m_password = password;
        doc->m_pdf = Pdf::Open(path, password, needsPassword, error);

        if (!doc->m_pdf)
            return nullptr;

        // Its marks, editable (they were saved as annotations)
        doc->m_state.annotations = doc->m_pdf->annotations();
        return doc;
    }

    SkBitmap bitmap;

    if (!Decode(path, bitmap, doc->m_kindName, error))
        return nullptr;

    bitmap.setImmutable();
    doc->m_state.bitmap = std::make_shared<const SkBitmap>(bitmap);
    return doc;
}

std::unique_ptr<Document> Document::FromBitmap(const SkBitmap &bitmap) noexcept
{
    std::unique_ptr<Document> doc { new Document() };
    doc->m_kindName = "PNG image";
    SkBitmap copy { bitmap };
    copy.setImmutable();
    doc->m_state.bitmap = std::make_shared<const SkBitmap>(copy);

    // Never saved: it's new
    doc->m_version = doc->m_nextVersion++;
    return doc;
}

std::string Document::name() const noexcept
{
    return m_path.empty() ? "Untitled" : m_path.filename().string();
}

size_t Document::pageCount() const noexcept
{
    return m_pdf ? m_pdf->pageCount() : 1;
}

SkSize Document::unrotatedPageSize(size_t page) const noexcept
{
    if (m_pdf)
        return m_pdf->pageSize(page);

    if (m_state.bitmap)
        return SkSize::Make(float(m_state.bitmap->width()), float(m_state.bitmap->height()));

    return SkSize::Make(1.f, 1.f);
}

SkSize Document::pageSize(size_t page) const noexcept
{
    const SkSize size { unrotatedPageSize(page) };
    return (m_pdf && (m_state.rotation & 1)) ? SkSize::Make(size.height(), size.width()) : size;
}

sk_sp<SkImage> Document::pictureImage() const noexcept
{
    if (!m_state.bitmap)
        return nullptr;

    if (m_pictureImageOf != m_state.bitmap.get() || !m_pictureImage)
    {
        m_pictureImage = m_state.bitmap->asImage();
        m_pictureImageOf = m_state.bitmap.get();
    }

    return m_pictureImage;
}

bool Document::flatten(SkBitmap &out) const noexcept
{
    if (!m_state.bitmap)
        return false;

    const SkBitmap &src { *m_state.bitmap };

    if (!out.tryAllocPixels(src.info()))
        return false;

    out.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas { out };
    SkPaint paint;
    paint.setImageFilter(m_state.adjust.imageFilter());
    canvas.drawImage(pictureImage(), 0.f, 0.f, SkSamplingOptions(), &paint);

    for (const Annotation &a : m_state.annotations)
        a.draw(canvas);

    return true;
}

Document::PageImage Document::pageImage(size_t page) noexcept
{
    auto it { m_pageImages.find(page) };

    if (it == m_pageImages.end())
        return {};

    it->second.used = ++m_useCounter;
    return it->second;
}

Document::PageImage Document::keepPageImage(size_t page, sk_sp<SkImage> image, float scale) noexcept
{
    PageImage &kept { m_pageImages[page] };

    // It couldn't be drawn: the one there was, not tried again at this scale
    if (image)
        kept.image = std::move(image);

    kept.scale = scale;
    kept.used = ++m_useCounter;
    const PageImage result { kept };

    // The least recently used ones forgotten (many small ones can be on screen at once)
    int64_t pixels { 0 };

    for (const auto &[_, i] : m_pageImages)
        pixels += i.image ? int64_t(i.image->width()) * i.image->height() : 0;

    while (m_pageImages.size() > MaxPageImages && pixels > MaxPagePixels)
    {
        const auto oldest { std::min_element(m_pageImages.begin(), m_pageImages.end(),
            [](const auto &a, const auto &b){ return a.second.used < b.second.used; }) };
        pixels -= oldest->second.image ? int64_t(oldest->second.image->width()) * oldest->second.image->height() : 0;
        m_pageImages.erase(oldest);
    }

    return result;
}

Document::PageImage Document::renderPage(size_t page, float scale) noexcept
{
    return m_pdf ? keepPageImage(page, m_pdf->render(page, scale), scale) : PageImage {};
}

void Document::requestPage(size_t page, float scale) noexcept
{
    if (!m_pdf || m_requested)
        return;

    if (!m_worker)
        m_worker = std::make_unique<CZWorker>(CZWorker::Options { .name = "retina-pages" });

    m_requested = true;
    m_worker->run([this, pdf = m_pdf.get(), page, scale]() -> CZWorker::Completion {
        return [this, image = pdf->render(page, scale), page, scale]{
            m_requested = false;
            keepPageImage(page, image, scale);
            onPageRendered.notify();
        };
    });
}

sk_sp<SkImage> Document::thumbnail(size_t page, float side) noexcept
{
    if (!m_pdf)
        return pictureImage();

    if (auto it { m_thumbnails.find(page) }; it != m_thumbnails.end() && it->second.scale >= side * 0.9f)
        return it->second.image;

    const SkSize size { unrotatedPageSize(page) };
    auto image { m_pdf->render(page, side / std::max(size.width(), size.height())) };

    if (!image)
        return nullptr;

    m_thumbnails[page] = { image, side, ++m_useCounter };

    if (m_thumbnails.size() > MaxThumbnails)
        m_thumbnails.erase(std::min_element(m_thumbnails.begin(), m_thumbnails.end(),
            [](const auto &a, const auto &b){ return a.second.used < b.second.used; }));

    return image;
}

void Document::dropPageImages() noexcept
{
    m_pageImages.clear();
    m_thumbnails.clear();
}

void Document::changed() noexcept
{
    onChanged.notify();
}

void Document::apply(const std::string &name, const std::function<void(State&)> &change) noexcept
{
    // Pending live changes: recorded with this one
    State before { m_liveBase ? std::move(*m_liveBase) : m_state };
    m_liveBase.reset();
    m_undo.push_back({ std::move(before), name, m_version });

    if (m_undo.size() > MaxUndo)
        m_undo.erase(m_undo.begin());

    m_redo.clear();
    change(m_state);
    m_version = m_nextVersion++;
    changed();
}

void Document::setLive(const std::function<void(State&)> &change) noexcept
{
    if (!m_liveBase)
        m_liveBase = m_state;

    change(m_state);
    changed();
}

void Document::commit(const std::string &name) noexcept
{
    if (!m_liveBase)
        return;

    apply(name, [](State&){});
}

void Document::undo() noexcept
{
    if (m_liveBase)
        commit("Change");

    if (m_undo.empty())
        return;

    Entry entry { std::move(m_undo.back()) };
    m_undo.pop_back();
    m_redo.push_back({ std::move(m_state), entry.name, m_version });
    m_state = std::move(entry.state);
    m_version = entry.version;
    changed();
}

void Document::redo() noexcept
{
    if (m_redo.empty())
        return;

    Entry entry { std::move(m_redo.back()) };
    m_redo.pop_back();
    m_undo.push_back({ std::move(m_state), entry.name, m_version });
    m_state = std::move(entry.state);
    m_version = entry.version;
    changed();
}

// A new picture drawn from the current one through @p m (into @p size)
static std::shared_ptr<const SkBitmap> Transformed(const SkBitmap &src, SkISize size, const SkMatrix &m, bool smooth) noexcept
{
    SkBitmap out;

    if (size.isEmpty() || !out.tryAllocPixels(src.info().makeDimensions(size)))
        return nullptr;

    out.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas { out };
    canvas.concat(m);
    const SkSamplingOptions sampling { smooth ? SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear) : SkSamplingOptions() };
    canvas.drawImage(src.asImage(), 0.f, 0.f, sampling);
    out.setImmutable();
    return std::make_shared<const SkBitmap>(out);
}

void Document::rotate(bool clockwise) noexcept
{
    if (m_pdf)
    {
        apply(clockwise ? "Rotate Right" : "Rotate Left", [clockwise](State &s){
            s.rotation = (s.rotation + (clockwise ? 1 : 3)) % 4;
        });
        dropPageImages();
        return;
    }

    if (!m_state.bitmap)
        return;

    const SkBitmap &src { *m_state.bitmap };
    const float w { float(src.width()) }, h { float(src.height()) };
    SkMatrix m;

    // A quarter turn about the origin, then back into view
    if (clockwise)
        m.setAll(0.f, -1.f, h, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f);
    else
        m.setAll(0.f, 1.f, 0.f, -1.f, 0.f, w, 0.f, 0.f, 1.f);

    auto bitmap { Transformed(src, SkISize::Make(src.height(), src.width()), m, false) };

    if (!bitmap)
        return;

    apply(clockwise ? "Rotate Right" : "Rotate Left", [&](State &s){
        s.bitmap = bitmap;

        for (Annotation &a : s.annotations)
            a.transform(m, 1.f);
    });
}

void Document::flip(bool horizontal) noexcept
{
    if (!m_state.bitmap)
        return;

    const SkBitmap &src { *m_state.bitmap };
    SkMatrix m;

    if (horizontal)
        m.setAll(-1.f, 0.f, float(src.width()), 0.f, 1.f, 0.f, 0.f, 0.f, 1.f);
    else
        m.setAll(1.f, 0.f, 0.f, 0.f, -1.f, float(src.height()), 0.f, 0.f, 1.f);

    auto bitmap { Transformed(src, src.dimensions(), m, false) };

    if (!bitmap)
        return;

    apply(horizontal ? "Flip Horizontal" : "Flip Vertical", [&](State &s){
        s.bitmap = bitmap;

        for (Annotation &a : s.annotations)
            a.transform(m, 1.f);
    });
}

void Document::crop(const SkIRect &requested) noexcept
{
    if (!m_state.bitmap)
        return;

    SkIRect rect { requested };

    if (!rect.intersect(SkIRect::MakeSize(m_state.bitmap->dimensions())) || rect.isEmpty())
        return;

    const SkMatrix m { SkMatrix::Translate(-float(rect.x()), -float(rect.y())) };
    auto bitmap { Transformed(*m_state.bitmap, rect.size(), m, false) };

    if (!bitmap)
        return;

    apply("Crop", [&](State &s){
        s.bitmap = bitmap;

        for (Annotation &a : s.annotations)
            a.transform(m, 1.f);

        // Marks left out of the picture go away
        const SkRect inside { SkRect::MakeWH(float(rect.width()), float(rect.height())) };
        std::erase_if(s.annotations, [&](const Annotation &a){ return !SkRect::Intersects(a.bounds(), inside); });
    });
}

void Document::resize(SkISize size) noexcept
{
    if (!m_state.bitmap || size.isEmpty() || size == m_state.bitmap->dimensions())
        return;

    const SkBitmap &src { *m_state.bitmap };
    const float sx { float(size.width()) / float(src.width()) }, sy { float(size.height()) / float(src.height()) };
    const SkMatrix m { SkMatrix::Scale(sx, sy) };
    auto bitmap { Transformed(src, size, m, true) };

    if (!bitmap)
        return;

    apply("Adjust Size", [&](State &s){
        s.bitmap = bitmap;

        for (Annotation &a : s.annotations)
            a.transform(m, std::sqrt(sx * sy));
    });
}

bool Document::canSave() const noexcept
{
    if (m_path.empty())
        return false;

    return m_pdf ? true : WritableFormat(m_path).has_value();
}

bool Document::save(std::string &error) noexcept
{
    if (!canSave())
    {
        error = "Retina can't save this kind of file: export it instead.";
        return false;
    }

    if (m_pdf)
    {
        // Rotated pages aren't saved (only shown): the marks are (all of them, the deleted ones dropped)
        if (!Pdf::Save(m_path, m_password, m_path, m_state.annotations, error))
            return false;

        // Read again: the marks are the file's now, still editable
        bool needsPassword;
        auto pdf { Pdf::Open(m_path, m_password, needsPassword, error) };

        if (!pdf)
            return false;

        // The page being drawn of the old one, if any, isn't needed
        m_worker.reset();
        m_requested = false;
        m_pdf = std::move(pdf);
        dropPageImages();
        m_state.annotations = m_pdf->annotations();
        m_undo.clear();
        m_redo.clear();
        m_liveBase.reset();
        m_savedVersion = m_version;
        changed();
        return true;
    }

    if (!exportTo(m_path, *WritableFormat(m_path), 0.92f, 0, error))
        return false;

    m_savedVersion = m_version;
    changed();
    return true;
}

bool Document::exportTo(const fs::path &path, Format format, float quality, size_t page, std::string &error) noexcept
{
    SkBitmap pixels;

    if (m_pdf)
    {
        if (format == Format::PDF)
            return Pdf::Save(m_path, m_password, path, m_state.annotations, error);

        // The page at 150 DPI, with its marks
        const float scale { 150.f / 72.f };
        auto image { m_pdf->render(page, scale) };

        if (!image || !pixels.tryAllocPixels(SkImageInfo::MakeN32Premul(image->width(), image->height())))
        {
            error = "The page couldn't be drawn.";
            return false;
        }

        SkCanvas canvas { pixels };
        canvas.drawImage(image, 0.f, 0.f);
        canvas.scale(float(image->width()) / unrotatedPageSize(page).width(), float(image->height()) / unrotatedPageSize(page).height());

        for (const Annotation &a : m_state.annotations)
            if (a.page == page)
                a.draw(canvas);
    }
    else if (!flatten(pixels))
    {
        error = "Not enough memory to save the picture.";
        return false;
    }

    if (format == Format::PDF)
        return Pdf::WritePicture(pixels.pixmap(), 72.f, path, error);

    auto data { Encode(pixels.pixmap(), format, quality) };

    if (!data)
    {
        error = std::string("The picture couldn't be encoded as ") + Info(format).name + ".";
        return false;
    }

    return WriteFile(path, data->data(), data->size(), error);
}

uint64_t Document::fileSize() const noexcept
{
    std::error_code ec;
    const auto size { m_path.empty() ? 0 : fs::file_size(m_path, ec) };
    return ec ? 0 : size;
}

}
