#include <Core/Pdf.h>
#include <CZ/skia/core/SkBitmap.h>
#include <CZ/skia/core/SkCanvas.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <algorithm>
#include <mutex>
#include <optional>
#include <string_view>

#ifdef RT_PDF
#include <poppler.h>
#include <cairo.h>
#include <cairo-pdf.h>
#endif

namespace fs = std::filesystem;

namespace RT
{

#ifdef RT_PDF

struct Pdf::Imp
{
    PopplerDocument *doc {};
    std::vector<PopplerPage*> pages;
    std::mutex mutex; // Poppler's documents can't be used by two threads at a time

    ~Imp()
    {
        for (PopplerPage *page : pages)
            if (page)
                g_object_unref(page);

        if (doc)
            g_object_unref(doc);
    }
};

bool Pdf::Supported() noexcept { return true; }

static std::string Uri(const fs::path &path) noexcept
{
    gchar *uri { g_filename_to_uri(fs::absolute(path).c_str(), nullptr, nullptr) };
    std::string result { uri ? uri : "" };
    g_free(uri);
    return result;
}

static PopplerDocument *OpenDocument(const fs::path &path, const std::string &password, bool &needsPassword, std::string &error) noexcept
{
    GError *e {};
    PopplerDocument *doc { poppler_document_new_from_file(Uri(path).c_str(), password.empty() ? nullptr : password.c_str(), &e) };
    needsPassword = false;

    if (!doc)
    {
        needsPassword = e && e->domain == POPPLER_ERROR && e->code == POPPLER_ERROR_ENCRYPTED;
        error = needsPassword ? "The document is locked with a password." : std::string("The PDF couldn't be read") + (e ? std::string(": ") + e->message : std::string()) + ".";

        if (e)
            g_error_free(e);
    }

    return doc;
}

// The outline: each entry and its children, depth first
static void ReadOutline(PopplerDocument *doc, PopplerIndexIter *iter, int level, std::vector<Pdf::OutlineItem> &out) noexcept
{
    do
    {
        PopplerAction *action { poppler_index_iter_get_action(iter) };

        if (action && action->type == POPPLER_ACTION_GOTO_DEST && action->goto_dest.title)
        {
            int pageNum { 0 };
            PopplerDest *dest { action->goto_dest.dest };

            if (dest && dest->type == POPPLER_DEST_NAMED && dest->named_dest)
            {
                if (PopplerDest *named { poppler_document_find_dest(doc, dest->named_dest) })
                {
                    pageNum = named->page_num;
                    poppler_dest_free(named);
                }
            }
            else if (dest)
                pageNum = dest->page_num;

            out.push_back({ action->goto_dest.title, size_t(std::max(1, pageNum) - 1), level });
        }

        if (action)
            poppler_action_free(action);

        if (PopplerIndexIter *child { poppler_index_iter_get_child(iter) })
        {
            ReadOutline(doc, child, level + 1, out);
            poppler_index_iter_free(child);
        }
    }
    while (poppler_index_iter_next(iter));
}

static PopplerColor Color(SkColor c) noexcept
{
    return { guint16(SkColorGetR(c) * 257), guint16(SkColorGetG(c) * 257), guint16(SkColorGetB(c) * 257) };
}

static SkColor Color(const PopplerColor &c, U8CPU alpha = 0xFF) noexcept
{
    return SkColorSetARGB(alpha, (c.red + 128) / 257, (c.green + 128) / 257, (c.blue + 128) / 257);
}

// Marks PDF annotations can't keep as they are (lines lack a vertices getter, arrows and sketches are
// pictures) carry their geometry in their contents, after this
static constexpr std::string_view MarkTag { "Retina mark " };

static std::string MarkData(const Annotation &a) noexcept
{
    char head[96];
    snprintf(head, sizeof(head), "%d %08X %g", int(a.kind), unsigned(a.style.stroke), double(a.style.width));
    std::string data { std::string(MarkTag) + head };
    const auto add { [&data](const SkPoint &p) {
        char point[48];
        snprintf(point, sizeof(point), " %g %g", double(p.x()), double(p.y()));
        data += point;
    } };

    if (a.kind == Annotation::Kind::Sketch)
        for (const SkPoint &p : a.points)
            add(p);
    else
    {
        add(a.a);
        add(a.b);
    }

    return data;
}

static bool ReadMarkData(const char *contents, Annotation &a) noexcept
{
    if (!contents || std::string_view(contents).substr(0, MarkTag.size()) != MarkTag)
        return false;

    const char *c { contents + MarkTag.size() };
    int kind, n;
    unsigned stroke;
    double width;

    if (sscanf(c, "%d %X %lf%n", &kind, &stroke, &width, &n) != 3 ||
        (kind != int(Annotation::Kind::Line) && kind != int(Annotation::Kind::Arrow) && kind != int(Annotation::Kind::Sketch)))
        return false;

    c += n;
    a.kind = Annotation::Kind(kind);
    a.style.stroke = stroke;
    a.style.width = float(width);
    std::vector<SkPoint> points;
    double x, y;

    while (sscanf(c, " %lf %lf%n", &x, &y, &n) == 2)
    {
        points.push_back(SkPoint::Make(float(x), float(y)));
        c += n;
    }

    if (a.kind == Annotation::Kind::Sketch)
    {
        if (points.empty())
            return false;

        a.points = std::move(points);
    }
    else
    {
        if (points.size() != 2)
            return false;

        a.a = points[0];
        a.b = points[1];
    }

    return true;
}

/**
 * The mark @p annot is, if Retina can edit it: squares, circles, free text, notes and highlights from
 * any app, and Retina's own lines, arrows and sketches. Saving replaces exactly these, so the
 * same test decides what's read and what's dropped.
 */
static std::optional<Annotation> Import(PopplerAnnot *annot, size_t page, double ph) noexcept
{
    if (poppler_annot_get_flags(annot) & (POPPLER_ANNOT_FLAG_HIDDEN | POPPLER_ANNOT_FLAG_INVISIBLE))
        return std::nullopt;

    Annotation a;
    a.page = page;
    PopplerRectangle pr;
    poppler_annot_get_rectangle(annot, &pr);
    const SkRect r { SkRect::MakeLTRB(float(std::min(pr.x1, pr.x2)), float(ph - std::max(pr.y1, pr.y2)),
                                      float(std::max(pr.x1, pr.x2)), float(ph - std::min(pr.y1, pr.y2))) };
    a.a = { r.left(), r.top() };
    a.b = { r.right(), r.bottom() };
    gchar *contents { poppler_annot_get_contents(annot) };
    const std::string text { contents ? contents : "" };
    g_free(contents);

    PopplerColor *color { poppler_annot_get_color(annot) };
    const std::optional<PopplerColor> c { color ? std::optional<PopplerColor>(*color) : std::nullopt };
    g_free(color);
    gdouble width;
    const bool hasWidth { poppler_annot_get_border_width(annot, &width) != FALSE };

    switch (poppler_annot_get_annot_type(annot))
    {
    case POPPLER_ANNOT_SQUARE:
    case POPPLER_ANNOT_CIRCLE:
    {
        const bool square { poppler_annot_get_annot_type(annot) == POPPLER_ANNOT_SQUARE };
        a.kind = square ? Annotation::Kind::Rectangle : Annotation::Kind::Oval;
        a.style.stroke = c && (!hasWidth || width > 0.0) ? Color(*c) : SK_ColorTRANSPARENT;
        a.style.width = hasWidth && width > 0.0 ? float(width) : 1.f;
        PopplerColor *interior { square ? poppler_annot_square_get_interior_color(POPPLER_ANNOT_SQUARE(annot))
                                        : poppler_annot_circle_get_interior_color(POPPLER_ANNOT_CIRCLE(annot)) };
        a.style.fill = interior ? Color(*interior) : SK_ColorTRANSPARENT;
        g_free(interior);
        return a;
    }
    case POPPLER_ANNOT_FREE_TEXT:
    {
        a.kind = Annotation::Kind::Text;
        a.text = text;

        if (PopplerFontDescription *font { poppler_annot_free_text_get_font_desc(POPPLER_ANNOT_FREE_TEXT(annot)) })
        {
            if (font->size_pt > 0.0)
                a.style.fontSize = float(font->size_pt);

            a.style.bold = font->weight >= POPPLER_WEIGHT_SEMIBOLD;
            a.style.italic = font->style != POPPLER_STYLE_NORMAL;
            poppler_font_description_free(font);
        }

        PopplerColor *fontColor { poppler_annot_free_text_get_font_color(POPPLER_ANNOT_FREE_TEXT(annot)) };
        a.style.stroke = fontColor ? Color(*fontColor) : SK_ColorBLACK;
        g_free(fontColor);
        a.style.fill = c ? Color(*c) : SK_ColorTRANSPARENT;

        switch (poppler_annot_free_text_get_quadding(POPPLER_ANNOT_FREE_TEXT(annot)))
        {
        case POPPLER_ANNOT_FREE_TEXT_QUADDING_CENTERED: a.style.align = Style::Align::Center; break;
        case POPPLER_ANNOT_FREE_TEXT_QUADDING_RIGHT_JUSTIFIED: a.style.align = Style::Align::Right; break;
        default: break;
        }
        return a;
    }
    case POPPLER_ANNOT_TEXT:
        a.kind = Annotation::Kind::Note;
        a.text = text;
        a.b = { a.a.x() + Annotation::NoteSize, a.a.y() + Annotation::NoteSize };
        a.style.fill = Color(c ? *c : Color(0xFFFFD93B));
        return a;
    case POPPLER_ANNOT_HIGHLIGHT:
    {
        a.kind = Annotation::Kind::Highlight;
        GArray *quads { poppler_annot_text_markup_get_quadrilaterals(POPPLER_ANNOT_TEXT_MARKUP(annot)) };

        if (quads)
        {
            for (guint i = 0; i < quads->len; i++)
            {
                const PopplerQuadrilateral &q { g_array_index(quads, PopplerQuadrilateral, i) };
                const double xs[] { q.p1.x, q.p2.x, q.p3.x, q.p4.x }, ys[] { q.p1.y, q.p2.y, q.p3.y, q.p4.y };
                a.boxes.push_back(SkRect::MakeLTRB(float(*std::min_element(xs, xs + 4)), float(ph - *std::max_element(ys, ys + 4)),
                                                   float(*std::max_element(xs, xs + 4)), float(ph - *std::min_element(ys, ys + 4))));
            }

            g_array_unref(quads);
        }

        if (a.boxes.empty())
            a.boxes.push_back(r);

        // Translucent, like Retina's own (one of them when it matches)
        a.style.fill = Color(c ? *c : Color(HighlightColors[0]), 0x80);

        for (SkColor known : HighlightColors)
            if ((known & 0xFFFFFF) == (a.style.fill & 0xFFFFFF))
                a.style.fill = known;
        return a;
    }
    case POPPLER_ANNOT_LINE:
    case POPPLER_ANNOT_STAMP:
    {
        if (!ReadMarkData(text.c_str(), a))
            return std::nullopt;

        // Lines Retina wrote keep the color of the annotation, in case another app changed it
        if (a.kind == Annotation::Kind::Line && c)
            a.style.stroke = Color(*c);
        return a;
    }
    default:
        return std::nullopt;
    }
}

// Takes the marks Retina can edit off @p page, adding them to @p out
static void TakeAnnotations(PopplerPage *page, size_t index, std::vector<Annotation> *out) noexcept
{
    double pw, ph;
    poppler_page_get_size(page, &pw, &ph);
    std::vector<PopplerAnnot*> taken;
    GList *mapping { poppler_page_get_annot_mapping(page) };

    for (GList *l = mapping; l; l = l->next)
    {
        PopplerAnnot *annot { static_cast<PopplerAnnotMapping*>(l->data)->annot };

        if (auto a { Import(annot, index, ph) })
        {
            if (out)
                out->push_back(std::move(*a));

            taken.push_back(POPPLER_ANNOT(g_object_ref(annot)));
        }
    }

    poppler_page_free_annot_mapping(mapping);

    for (PopplerAnnot *annot : taken)
    {
        poppler_page_remove_annot(page, annot);
        g_object_unref(annot);
    }
}

std::unique_ptr<Pdf> Pdf::Open(const fs::path &path, const std::string &password, bool &needsPassword, std::string &error) noexcept
{
    PopplerDocument *doc { OpenDocument(path, password, needsPassword, error) };

    if (!doc)
        return nullptr;

    std::unique_ptr<Pdf> pdf { new Pdf() };
    pdf->m_imp = std::make_unique<Imp>();
    pdf->m_imp->doc = doc;
    const int count { poppler_document_get_n_pages(doc) };

    if (count <= 0)
    {
        error = "The PDF has no pages.";
        return nullptr;
    }

    for (int i = 0; i < count; i++)
    {
        PopplerPage *page { poppler_document_get_page(doc, i) };
        double w { 612.0 }, h { 792.0 };

        if (page)
        {
            poppler_page_get_size(page, &w, &h);

            // Edited by Retina from now on (drawn by DocumentView, not by render())
            TakeAnnotations(page, size_t(i), &pdf->m_annotations);
        }

        pdf->m_imp->pages.push_back(page);
        pdf->m_sizes.push_back(SkSize::Make(float(w), float(h)));
    }

    pdf->m_texts.resize(size_t(count));

    if (PopplerIndexIter *iter { poppler_index_iter_new(doc) })
    {
        ReadOutline(doc, iter, 0, pdf->m_outline);
        poppler_index_iter_free(iter);
    }

    return pdf;
}

Pdf::~Pdf() noexcept = default;

sk_sp<SkImage> Pdf::render(size_t page, float scale) const noexcept
{
    if (page >= m_imp->pages.size() || !m_imp->pages[page])
        return nullptr;

    const SkSize size { pageSize(page) };
    const int w { std::max(1, int(std::ceil(size.width() * scale))) };
    const int h { std::max(1, int(std::ceil(size.height() * scale))) };

    // Pages bigger than this are drawn smaller (a huge zoom of a poster)
    if (int64_t(w) * h > 8192 * 8192)
        return render(page, scale * 0.5f);

    const std::lock_guard<std::mutex> lock { m_imp->mutex };

    cairo_surface_t *surface { cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h) };

    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS)
    {
        cairo_surface_destroy(surface);
        return nullptr;
    }

    cairo_t *cr { cairo_create(surface) };
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);
    cairo_scale(cr, double(w) / size.width(), double(h) / size.height());
    poppler_page_render(m_imp->pages[page], cr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);

    // Cairo's ARGB32 is premultiplied BGRA in memory (little endian)
    const SkImageInfo info { SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kPremul_SkAlphaType) };
    const SkPixmap pixmap { info, cairo_image_surface_get_data(surface), size_t(cairo_image_surface_get_stride(surface)) };
    auto image { SkImages::RasterFromPixmapCopy(pixmap) };
    cairo_surface_destroy(surface);
    return image;
}

const Pdf::Text &Pdf::text(size_t page) const noexcept
{
    static const Text empty;

    if (page >= m_texts.size())
        return empty;

    if (m_texts[page])
        return *m_texts[page];

    const std::lock_guard<std::mutex> lock { m_imp->mutex };

    auto text { std::make_unique<Text>() };
    PopplerPage *p { m_imp->pages[page] };

    if (p)
    {
        if (gchar *utf8 { poppler_page_get_text(p) })
        {
            text->utf8 = utf8;
            g_free(utf8);
        }

        PopplerRectangle *rects {};
        guint count {};

        if (poppler_page_get_text_layout(p, &rects, &count))
        {
            for (guint i = 0; i < count; i++)
                text->boxes.push_back(SkRect::MakeLTRB(float(rects[i].x1), float(rects[i].y1), float(rects[i].x2), float(rects[i].y2)));

            g_free(rects);
        }

        // One box per character (code point)
        for (size_t i = 0; i < text->utf8.size(); )
        {
            text->offsets.push_back(i);
            const unsigned char c { static_cast<unsigned char>(text->utf8[i]) };
            i += c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
        }

        text->offsets.push_back(text->utf8.size());
        text->boxes.resize(text->offsets.size() - 1, SkRect::MakeEmpty());
    }

    m_texts[page] = std::move(text);
    return *m_texts[page];
}

std::vector<std::pair<std::string, std::string>> Pdf::info() const noexcept
{
    const std::lock_guard<std::mutex> lock { m_imp->mutex };
    std::vector<std::pair<std::string, std::string>> out;
    PopplerDocument *doc { m_imp->doc };
    const auto add { [&out](const char *name, gchar *value) {
        if (value && *value)
            out.emplace_back(name, value);
        g_free(value);
    } };

    add("Title", poppler_document_get_title(doc));
    add("Author", poppler_document_get_author(doc));
    add("Subject", poppler_document_get_subject(doc));
    add("Creator", poppler_document_get_creator(doc));
    add("Producer", poppler_document_get_producer(doc));
    add("Version", poppler_document_get_pdf_version_string(doc));

    if (GDateTime *created { poppler_document_get_creation_date_time(doc) })
    {
        add("Created", g_date_time_format(created, "%x %X"));
        g_date_time_unref(created);
    }

    return out;
}


// A mark drawn as a picture (sketches and arrows, which PDF annotations can't show as they are)
static cairo_surface_t *Picture(const Annotation &annotation, const SkRect &bounds, float scale) noexcept
{
    const int w { std::max(1, int(std::ceil(bounds.width() * scale))) };
    const int h { std::max(1, int(std::ceil(bounds.height() * scale))) };
    cairo_surface_t *surface { cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h) };

    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS)
    {
        cairo_surface_destroy(surface);
        return nullptr;
    }

    SkBitmap bitmap;
    bitmap.installPixels(SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kPremul_SkAlphaType),
                         cairo_image_surface_get_data(surface), size_t(cairo_image_surface_get_stride(surface)));
    bitmap.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas canvas { bitmap };
    canvas.scale(scale, scale);
    canvas.translate(-bounds.x(), -bounds.y());
    annotation.draw(canvas);
    cairo_surface_mark_dirty(surface);
    return surface;
}

bool Pdf::Save(const fs::path &source, const std::string &password, const fs::path &destination,
               const std::vector<Annotation> &annotations, std::string &error) noexcept
{
    bool needsPassword;
    PopplerDocument *doc { OpenDocument(source, password, needsPassword, error) };

    if (!doc)
        return false;

    const int count { poppler_document_get_n_pages(doc) };

    // The marks it had are in annotations (or were deleted)
    for (int i = 0; i < count; i++)
        if (PopplerPage *page { poppler_document_get_page(doc, i) })
        {
            TakeAnnotations(page, size_t(i), nullptr);
            g_object_unref(page);
        }

    for (const Annotation &a : annotations)
    {
        if (int(a.page) >= count)
            continue;

        PopplerPage *page { poppler_document_get_page(doc, int(a.page)) };

        if (!page)
            continue;

        double pw, ph;
        poppler_page_get_size(page, &pw, &ph);

        // PDF coordinates: the origin at the bottom left
        const auto flip { [ph](const SkRect &r) {
            return PopplerRectangle { r.left(), ph - r.bottom(), r.right(), ph - r.top() };
        } };

        PopplerAnnot *annot {};
        cairo_surface_t *picture {};
        PopplerColor stroke { Color(a.style.stroke) };
        PopplerColor fill { Color(a.style.fill) };
        const bool filled { SkColorGetA(a.style.fill) > 0 };

        switch (a.kind)
        {
        case Annotation::Kind::Rectangle:
        case Annotation::Kind::Oval:
        {
            PopplerRectangle r { flip(a.rect()) };
            annot = a.kind == Annotation::Kind::Rectangle ? poppler_annot_square_new(doc, &r) : poppler_annot_circle_new(doc, &r);
            poppler_annot_set_color(annot, &stroke);

            // No border: none wide
            poppler_annot_set_border_width(annot, SkColorGetA(a.style.stroke) ? a.style.width : 0.0);

            if (filled)
            {
                if (a.kind == Annotation::Kind::Rectangle)
                    poppler_annot_square_set_interior_color(POPPLER_ANNOT_SQUARE(annot), &fill);
                else
                    poppler_annot_circle_set_interior_color(POPPLER_ANNOT_CIRCLE(annot), &fill);
            }
            break;
        }
        case Annotation::Kind::Line:
        {
            PopplerRectangle r { flip(a.bounds()) };
            PopplerPoint start { a.a.x(), ph - a.a.y() }, end { a.b.x(), ph - a.b.y() };
            annot = poppler_annot_line_new(doc, &r, &start, &end);
            poppler_annot_set_contents(annot, MarkData(a).c_str());
            poppler_annot_set_color(annot, &stroke);
            poppler_annot_set_border_width(annot, a.style.width);
            break;
        }
        case Annotation::Kind::Arrow:
        case Annotation::Kind::Sketch:
        {
            const SkRect bounds { a.bounds() };
            PopplerRectangle r { flip(bounds) };
            annot = poppler_annot_stamp_new(doc, &r);
            poppler_annot_set_contents(annot, MarkData(a).c_str());

            // Its picture once it's on the page (set before, poppler leaves it out of the file and
            // viewers show a "Draft" stamp)
            picture = Picture(a, bounds, 3.f);
            break;
        }
        case Annotation::Kind::Text:
        {
            PopplerRectangle r { flip(a.rect()) };
            annot = poppler_annot_free_text_new(doc, &r);
            poppler_annot_set_contents(annot, a.text.c_str());
            PopplerFontDescription *font { poppler_font_description_new("Helvetica") };
            font->size_pt = a.style.fontSize;
            font->weight = a.style.bold ? POPPLER_WEIGHT_BOLD : POPPLER_WEIGHT_NORMAL;
            font->style = a.style.italic ? POPPLER_STYLE_ITALIC : POPPLER_STYLE_NORMAL;
            poppler_annot_free_text_set_font_desc(POPPLER_ANNOT_FREE_TEXT(annot), font);
            poppler_font_description_free(font);
            poppler_annot_free_text_set_font_color(POPPLER_ANNOT_FREE_TEXT(annot), &stroke);

            if (filled)
                poppler_annot_set_color(annot, &fill);
            break;
        }
        case Annotation::Kind::Note:
        {
            PopplerRectangle r { flip(a.bounds()) };
            annot = poppler_annot_text_new(doc, &r);
            poppler_annot_set_contents(annot, a.text.c_str());
            poppler_annot_text_set_icon(POPPLER_ANNOT_TEXT(annot), POPPLER_ANNOT_TEXT_ICON_NOTE);
            PopplerColor yellow { Color(filled ? a.style.fill : 0xFFFFD93B) };
            poppler_annot_set_color(annot, &yellow);
            break;
        }
        case Annotation::Kind::Highlight:
        {
            if (a.boxes.empty())
                break;

            PopplerRectangle r { flip(a.bounds()) };
            GArray *quads { g_array_new(FALSE, FALSE, sizeof(PopplerQuadrilateral)) };

            for (const SkRect &box : a.boxes)
            {
                // Upper left, upper right, lower left, lower right
                PopplerQuadrilateral q {
                    { box.left(), ph - box.top() }, { box.right(), ph - box.top() },
                    { box.left(), ph - box.bottom() }, { box.right(), ph - box.bottom() } };
                g_array_append_val(quads, q);
            }

            annot = poppler_annot_text_markup_new_highlight(doc, &r, quads);
            g_array_unref(quads);
            PopplerColor color { Color(a.style.fill) };
            poppler_annot_set_color(annot, &color);
            break;
        }
        case Annotation::Kind::Image:
            break; // Pasted into pictures only (see ViewerWindow::paste())
        }

        if (annot)
        {
            poppler_annot_set_flags(annot, POPPLER_ANNOT_FLAG_PRINT);
            poppler_page_add_annot(page, annot);

            if (picture)
            {
                poppler_annot_stamp_set_custom_image(POPPLER_ANNOT_STAMP(annot), picture, nullptr);
                cairo_surface_destroy(picture);
            }

            g_object_unref(annot);
        }

        g_object_unref(page);
    }

    // Next to it, then over it (never half written)
    const fs::path tmp { destination.parent_path() / ("." + destination.filename().string() + ".retina-" + std::to_string(getpid())) };
    GError *e {};
    const bool saved { poppler_document_save(doc, Uri(tmp).c_str(), &e) != FALSE };
    g_object_unref(doc);

    if (!saved)
    {
        error = std::string("The PDF couldn't be saved") + (e ? std::string(": ") + e->message : std::string()) + ".";

        if (e)
            g_error_free(e);

        unlink(tmp.c_str());
        return false;
    }

    std::error_code ec;
    fs::rename(tmp, destination, ec);

    if (ec)
    {
        error = "The PDF couldn't be saved: " + ec.message() + ".";
        unlink(tmp.c_str());
        return false;
    }

    return true;
}

bool Pdf::WritePicture(const SkPixmap &pixmap, float dpi, const fs::path &path, std::string &error) noexcept
{
    const double points { 72.0 / std::max(1.f, dpi) };
    cairo_surface_t *pdf { cairo_pdf_surface_create(path.c_str(), pixmap.width() * points, pixmap.height() * points) };

    if (cairo_surface_status(pdf) != CAIRO_STATUS_SUCCESS)
    {
        error = "The PDF couldn't be written.";
        cairo_surface_destroy(pdf);
        return false;
    }

    // The picture as cairo wants it (premultiplied BGRA)
    cairo_surface_t *image { cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixmap.width(), pixmap.height()) };
    SkPixmap dst { SkImageInfo::Make(pixmap.width(), pixmap.height(), kBGRA_8888_SkColorType, kPremul_SkAlphaType),
                   cairo_image_surface_get_data(image), size_t(cairo_image_surface_get_stride(image)) };
    pixmap.readPixels(dst);
    cairo_surface_mark_dirty(image);

    cairo_t *cr { cairo_create(pdf) };
    cairo_scale(cr, points, points);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(image);
    cairo_surface_finish(pdf);
    const bool ok { cairo_surface_status(pdf) == CAIRO_STATUS_SUCCESS };
    cairo_surface_destroy(pdf);

    if (!ok)
        error = "The PDF couldn't be written.";

    return ok;
}

#else // Without poppler

struct Pdf::Imp {};

bool Pdf::Supported() noexcept { return false; }

std::unique_ptr<Pdf> Pdf::Open(const fs::path &, const std::string &, bool &needsPassword, std::string &error) noexcept
{
    needsPassword = false;
    error = "This version of Retina can't open PDFs.";
    return nullptr;
}

Pdf::~Pdf() noexcept = default;
sk_sp<SkImage> Pdf::render(size_t, float) const noexcept { return nullptr; }
const Pdf::Text &Pdf::text(size_t) const noexcept { static const Text empty; return empty; }
std::vector<std::pair<std::string, std::string>> Pdf::info() const noexcept { return {}; }

bool Pdf::Save(const fs::path &, const std::string &, const fs::path &, const std::vector<Annotation> &, std::string &error) noexcept
{
    error = "This version of Retina can't save PDFs.";
    return false;
}

bool Pdf::WritePicture(const SkPixmap &, float, const fs::path &, std::string &error) noexcept
{
    error = "This version of Retina can't write PDFs.";
    return false;
}

#endif

}
