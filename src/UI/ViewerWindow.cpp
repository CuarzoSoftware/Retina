#include <CZ/Marco/Roles/MHelpTag.h>
#include <UI/ViewerWindow.h>
#include <UI/Panels.h>
#include <UI/Widgets.h>
#include <App.h>
#include <CZ/Core/Events/CZLayoutEvent.h>
#include <Core/Codec.h>
#include <CZ/AK/AKApp.h>
#include <CZ/AK/AKClipboard.h>
#include <CZ/AK/AKTheme.h>
#include <CZ/AK/Input/AKKeyboard.h>
#include <CZ/AK/Input/AKPointer.h>
#include <CZ/AK/Nodes/AKCheckBox.h>
#include <CZ/AK/Nodes/AKCoreTextEditor.h>
#include <CZ/AK/Nodes/AKSlider.h>
#include <CZ/Marco/Nodes/MPopUpButton.h>
#include <CZ/Marco/Roles/MDND.h>
#include <CZ/Marco/MDNDOffer.h>
#include <CZ/Heaven/Client/HNClient.h>
#include <CZ/Heaven/Client/HNTopbar.h>
#include <CZ/Heaven/Client/HNMenu.h>
#include <CZ/Heaven/Client/HNAction.h>
#include <CZ/Core/Utils/CZProcess.h>
#include <CZ/Heaven/Client/HNToggle.h>
#include <CZ/Heaven/Client/HNDivider.h>
#include <CZ/Core/Events/CZCloseEvent.h>
#include <CZ/Core/Events/CZKeyboardKeyEvent.h>
#include <CZ/Core/Events/CZPointerButtonEvent.h>
#include <CZ/Core/Events/CZWindowStateEvent.h>
#include <CZ/skia/core/SkCanvas.h>
#include <CZ/skia/core/SkStream.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <format>

using namespace CZ;
using namespace CZ::HNClientAPI;
namespace fs = std::filesystem;

namespace RT
{

/* ----------------------------------------- Helpers ----------------------------------------- */

// The input event a clipboard change answers to (menu bar clicks come from the bar's process)
static const CZInputEvent &LatestInput() noexcept
{
    auto app { AKApp::Get() };
    const CZInputEvent &button { app->pointer().history().button };
    const CZInputEvent &key { app->keyboard().history().key };
    return key.serial > button.serial ? key : button;
}

static AKClipboard *Clipboard() noexcept
{
    return AKApp::Get() ? AKApp::Get()->clipboard() : nullptr;
}

// What a shortcut's last part is ("S", "+", "PgDn"...)
static uint32_t KeyOf(const std::string &key, bool &shift) noexcept
{
    static const char *letters { "ABCDEFGHIJKLMNOPQRSTUVWXYZ" };
    static const uint32_t letterCodes[] { KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
                                          KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z };

    if (key.size() == 1)
    {
        const char c { key[0] };

        if (c >= 'A' && c <= 'Z')
            return letterCodes[std::string_view(letters).find(c)];

        if (c == '0')
            return KEY_0;

        if (c >= '1' && c <= '9')
            return KEY_1 + uint32_t(c - '1');

        if (c == '+' || c == '=')
            return KEY_EQUAL;

        if (c == '-')
            return KEY_MINUS;

        if (c == '*')
        {
            shift = true;
            return KEY_8;
        }
    }

    static const std::pair<const char*, uint32_t> named[] {
        { "−", KEY_MINUS }, { "⌫", KEY_BACKSPACE }, { "↑", KEY_UP }, { "↓", KEY_DOWN }, { "←", KEY_LEFT }, { "→", KEY_RIGHT },
        { "PgUp", KEY_PAGEUP }, { "PgDn", KEY_PAGEDOWN }, { "Home", KEY_HOME }, { "End", KEY_END }, { "F11", KEY_F11 },
        { "Esc", KEY_ESC }, { "Space", KEY_SPACE } };

    for (const auto &[name, code] : named)
        if (key == name)
            return code;

    return 0;
}

static std::string ReadAll(int fd, int timeoutMs) noexcept
{
    std::string out;
    char buf[4096];
    pollfd p { fd, POLLIN, 0 };

    while (poll(&p, 1, timeoutMs) > 0)
    {
        const ssize_t n { read(fd, buf, sizeof(buf)) };

        if (n <= 0)
            break;

        out.append(buf, size_t(n));
    }

    return out;
}

static std::string ToolName(Tool tool) noexcept
{
    switch (tool)
    {
    case Tool::Line:      return "Line";
    case Tool::Arrow:     return "Arrow";
    case Tool::Rectangle: return "Rectangle";
    case Tool::Oval:      return "Oval";
    default:              return "";
    }
}

static const char *ToolIcon(Tool tool) noexcept
{
    switch (tool)
    {
    case Tool::Line:      return "horizontal_rule";
    case Tool::Arrow:     return "arrow_right_alt";
    case Tool::Rectangle: return "crop_square";
    case Tool::Oval:      return "circle";
    default:              return "interests";
    }
}

/* ------------------------------------------ Window ------------------------------------------ */

ViewerWindow::ViewerWindow() noexcept
{
    setTitle("Retina");
    setColor(CZAdaptiveColor(0)); // Transparent: the sidebar shows the background blur
    layout().setFlexDirection(YGFlexDirectionRow);
    layout().setWidth(900.f);
    layout().setHeight(680.f);
    setMinSize(SkISize::Make(420, 300));

    // Its size when neither maximized nor full screen: what a PDF's window is remembered with.
    // Back from maximized or full screen, the compositor may suggest the enlarged size again (e.g.
    // a window reopened maximized was never smaller on screen): its size from before instead
    const auto applyNormalSize = [this]{
        layout().setWidth(float(m_normalSize.width()));
        layout().setHeight(float(m_normalSize.height()));
    };

    onSuggestedSizeChanged.subscribe(this, [this, applyNormalSize]{
        const SkISize size { suggestedSize() };

        if (maximized() || fullscreen())
        {
            m_enlargedSize = size;
            return;
        }

        if (m_restoringNormalSize && (size.width() <= 0 || size.height() <= 0 || size == m_enlargedSize))
        {
            applyNormalSize();
            return;
        }

        m_restoringNormalSize = false; // Resized by the user, or the compositor's own choice

        if (size.width() > 0 && size.height() > 0)
            m_normalSize = size;
    });

    onStatesChanged.subscribe(this, [this, applyNormalSize](const auto &){
        const bool normal { !maximized() && !fullscreen() };

        if (!normal)
            m_enlargedSize = suggestedSize();
        else if (m_wasEnlarged)
        {
            m_restoringNormalSize = true;
            applyNormalSize();
        }

        m_wasEnlarged = !normal;
    });
    setKeyboardFocusable(true);

    m_updateTimer.setCallback([this](CZTimer*){ update(); });
    m_laterTimer.setCallback([this](CZTimer*){
        auto fns { std::move(m_later) };
        m_later.clear();

        for (auto &fn : fns)
            fn();
    });

    buildSidebar();
    buildToolbar();
    buildMarkupBar();
    setHelpTags();

    main.layout().setFlex(1.f);
    main.layout().setFlexDirection(YGFlexDirectionColumn);
    main.layout().setHeightPercent(100.f);
    main.enableChildrenClipping(false); // The sidebar's shadow is drawn just outside its left edge
    sidebarShadow.enableDiminishOpacityOnInactive(true);
    toolbarLine.layout().setHeight(1.f);
    toolbarLine.layout().setFlexShrink(0.f);
    viewArea.layout().setFlex(1.f);

    // The toolbars' shadow, over the document's top
    toolbarShadowArea.setPassive();
    toolbarShadowArea.layout().setPositionType(YGPositionTypeAbsolute);
    toolbarShadowArea.layout().setPosition(YGEdgeTop, 0.f);
    toolbarShadowArea.layout().setPosition(YGEdgeLeft, 0.f);
    toolbarShadowArea.layout().setWidthPercent(100.f);
    toolbarShadowArea.layout().setHeight(0.f);
    toolbarShadow.setStrength(0.6f); // Subtle, like cz-desk's
    toolbarShadow.enableDiminishOpacityOnInactive(true);

    // A mark added (highlight, shape, text, note) shows the marks' list, and it in it
    view.onAnnotationAdded = [this](size_t annotation){
        if (m_sidebarMode != SidebarMode::Notes && !m_slideshow)
            setSidebarMode(SidebarMode::Notes);

        update(); // The rows, now

        for (size_t i = 0; i < m_rows.size(); i++)
            if (m_rows[i].annotation == annotation)
            {
                rows.scrollToItem(i);
                break;
            }
    };

    // The view tells what changed: toolbars and menus follow
    view.onStateChanged.subscribe(this, [this]{
        // Where a PDF was left, to continue from there when opened again
        if (const Document *doc { view.document() }; doc && doc->pdf() && !doc->path().empty() && !view.goingToPage())
            App::SetLastPage(doc->path(), view.currentPage());

        revealThumbnail(); // The page's thumbnail stays in view (e.g. turned with the arrow keys)

        if (m_adjustColor)
            m_adjustColor->setPicking(view.pickingColor()); // Another tool stops it
        scheduleUpdate();
    });
    view.onEditText = [this](size_t index){ later([this, index]{ editText(index); }); };

    // The text of a text box or a note, over it
    textEditor.layout().setPositionType(YGPositionTypeAbsolute);
    textEditor.setVisible(false);
    // Once the key is handled: the window would take the same Enter (edit the mark again) or Escape
    textEditor.onSubmit.subscribe(this, [this](const std::string &){ later([this]{ finishTextEdit(true); }); });
    textEditor.onCancel.subscribe(this, [this]{ later([this]{ finishTextEdit(false); }); });
    textBoxEditor.layout().setPositionType(YGPositionTypeAbsolute);
    textBoxEditor.setVisible(false);
    textBoxEditor.onSubmit.subscribe(this, [this]{ later([this]{ finishTextEdit(true); }); });
    textBoxEditor.onCancel.subscribe(this, [this]{ later([this]{ finishTextEdit(false); }); });

    // The menu bar's: shown while it's the active window
    onStatesChanged.subscribe(this, [this](const auto &){
        if (states().has(CZWinActivated) && m_topbar)
            if (auto heaven { App::Heaven() })
            {
                updateMenuBar();
                heaven->setActiveTopbar(m_topbar.get());
                heaven->commit();
            }

        // The keys held aren't seen released elsewhere
        if (!states().has(CZWinActivated))
            m_ctrl = m_shift = m_alt = false;

        // Left fullscreen by the compositor: the slideshow ends
        if (m_slideshow && !fullscreen())
            setSlideshow(false);
    });

    // Unsaved changes: asked first
    onBeforeClose.subscribe(this, [this](const CZCloseEvent &e){
        if (m_closing)
            return;

        // Closed right away (e.g. its close button): its size and state remembered first
        if (!modifiedAny())
        {
            rememberWindowState();
            return;
        }

        e.ignore();
        later([this]{ close(); });
    });

    /* Files dropped on the window: opened in it */

    const auto offerFiles { [](MDNDOffer &offer, const SkPoint &){
        if (!offer.hasMimeType("text/uri-list"))
            return;

        offer.accept("text/uri-list");
        offer.setActions(MDNDOffer::Copy, MDNDOffer::Copy);
    } };

    onDNDEnter.subscribe(this, [offerFiles](MDNDOffer &offer, const SkPoint &pos){ offerFiles(offer, pos); });
    onDNDMotion.subscribe(this, [offerFiles](MDNDOffer &offer, const SkPoint &pos){ offerFiles(offer, pos); });
    onDNDDrop.subscribe(this, [this](MDNDOffer &offer, const SkPoint &){
        if (!offer.hasMimeType("text/uri-list"))
            return;

        const int fd { offer.receive("text/uri-list") };

        if (fd < 0)
            return;

        const std::string list { ReadAll(fd, 1000) };
        ::close(fd);
        offer.finish();

        std::vector<fs::path> files;

        for (size_t start = 0; start < list.size(); )
        {
            size_t end { list.find('\n', start) };
            end = end == std::string::npos ? list.size() : end;
            std::string line { list.substr(start, end - start) };
            start = end + 1;

            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();

            if (line.empty() || line[0] == '#')
                continue;

            if (const std::string path { MFileChooser::UriToPath(line) }; !path.empty())
                files.emplace_back(path);
        }

        if (!files.empty())
            later([this, files]{ openFiles(files); });
    });

    // The keyboard is the window's whenever no text field has it
    onMappedChanged.subscribe(this, [this]{
        if (mapped() && !scene().keyboardFocus())
            setKeyboardFocus(true);

        App::WindowsChanged(); // Their Window menus list it (or not anymore)
    });

    addCommands();
    buildMenuBar();
    update();
    setKeyboardFocus(true);
}

ViewerWindow::~ViewerWindow() noexcept
{
    m_popoverNodes.clear();
    m_popover.reset();
    m_dialogNodes.clear();
    m_dialog.reset();
    m_adjustColor.reset();
    m_inspector.reset();
    view.setDocument(nullptr);

    for (CZListener *listener : m_docListeners)
        delete listener;
}

/// The text under a highlight (its characters' centers in its boxes), on one line (a preview).
static std::string HighlightedText(const Document &doc, const Annotation &a) noexcept
{
    if (!doc.pdfFile() || a.page >= doc.pageCount())
        return {};

    constexpr size_t MaxBytes { 200 }; // Enough for a row
    const auto &text { doc.pdfFile()->text(a.page) };
    std::string out;
    bool space { false };

    for (size_t i = 0; i < text.boxes.size() && i + 1 < text.offsets.size() && out.size() < MaxBytes; i++)
    {
        const SkPoint c { text.boxes[i].center() };

        if (std::none_of(a.boxes.begin(), a.boxes.end(), [&c](const SkRect &box){ return box.makeOutset(0.5f, 0.5f).contains(c.x(), c.y()); }))
            continue;

        const std::string ch { text.utf8.substr(text.offsets[i], text.offsets[i + 1] - text.offsets[i]) };

        // Line breaks and runs of spaces: one space
        if (ch.find_first_not_of(" \t\r\n") == std::string::npos)
        {
            space = !out.empty();
            continue;
        }

        if (space)
            out += ' ';

        space = false;
        out += ch;
    }

    return out;
}

/* ----------------------------------------- Building ----------------------------------------- */

void ViewerWindow::buildSidebar() noexcept
{
    sidebar.setWidth(210.f);
    sidebar.setWidthRange(150.f, 360.f);
    sidebar.content.layout().setFlex(1.f);

    thumbs.setKeyboardScrolling(false); // The arrow keys move the document
    rows.setKeyboardScrolling(false);
    thumbs.layout().setFlex(1.f);
    thumbs.setRowHeight(ThumbCell::Height);
    thumbs.makeCell = []{ return std::make_unique<ThumbCell>(); };
    thumbs.bindCell = [this](AKNode &cell, size_t index){
        const Item &item { m_thumbItems[index] };
        Document *doc { m_docs[item.doc].get() };
        const bool selected { item.doc == m_current && (!doc->pdf() || item.page == view.currentPage()) };
        const std::string label { doc->pdf() ? std::to_string(item.page + 1) : doc->name() };
        static_cast<ThumbCell&>(cell).set(doc, item.page, selected, label);
    };

    rows.layout().setFlex(1.f);
    rows.setRowHeight(TextRow::Height);
    rows.makeCell = []{ return std::make_unique<TextRow>(); };
    rows.bindCell = [this](AKNode &cell, size_t index){
        const Row &row { m_rows[index] };
        bool selected { false };

        if (row.annotation && row.doc == m_current)
        {
            const auto all { view.selectedAnnotations() };
            selected = std::binary_search(all.begin(), all.end(), *row.annotation);
        }

        static_cast<TextRow&>(cell).set(row.text, row.detail, row.level, selected, row.icon);
    };

    sidebarEmpty.setFontSize(13.f);
    sidebarEmpty.setTextColor(AKTheme::SecondaryLabel);
    sidebarEmpty.layout().setAlignSelf(YGAlignCenter);
    sidebarEmpty.layout().setMargin(YGEdgeTop, 24.f);
    sidebarEmpty.setVisible(false);
}

void ViewerWindow::setHelpTags() noexcept
{
    // Their names and keys, once the pointer rests on them (Marco shows them, see MHelpTag)
    MHelpTag::Set(&sidebarButton, "Sidebar", "⌃⌥2");
    MHelpTag::Set(&infoButton, "Show Inspector", "⌃I");
    MHelpTag::Set(&zoomOutButton, "Zoom Out", "⌃−");
    MHelpTag::Set(&zoomInButton, "Zoom In", "⌃+");
    MHelpTag::Set(&highlightButton, "Highlight Text", "⌃⌥H");
    MHelpTag::Set(&rotateButton, "Rotate Left", "⌃L");
    MHelpTag::Set(&markupButton, "Show Markup Toolbar", "⌃⇧M");
    MHelpTag::Set(&searchField, "Search", "⌃F");

    MHelpTag::Set(&textSelectButton, "Text Selection");
    MHelpTag::Set(&selectButton, "Rectangular Selection");
    MHelpTag::Set(&sketchButton, "Sketch", "⌃⌥S");
    MHelpTag::Set(&shapesButton, "Shapes");
    MHelpTag::Set(&textButton, "Text", "⌃⌥T");
    MHelpTag::Set(&noteButton, "Note", "⌃⌥N");
    MHelpTag::Set(&adjustColorButton, "Adjust Color", "⌃⌥C");
    MHelpTag::Set(&adjustSizeButton, "Adjust Size");
    MHelpTag::Set(&shapeStyleButton, "Shape Style");
    MHelpTag::Set(&borderColorButton, "Border Color");
    MHelpTag::Set(&fillColorButton, "Fill Color");
    MHelpTag::Set(&textStyleButton, "Text Style");
    MHelpTag::Set(&rotateRightButton, "Rotate Right", "⌃R");
    MHelpTag::Set(&cropButton, "Crop", "⌃K");
}

void ViewerWindow::buildToolbar() noexcept
{
    toolbar.userCaps.add(UCWindowMove);
    toolbar.layout().setHeight(MSidebar::HeaderHeight);
    toolbar.layout().setFlexShrink(0.f);
    toolbar.layout().setAlignItems(YGAlignCenter);
    toolbar.layout().setPadding(YGEdgeHorizontal, 12.f);
    toolbar.layout().setGap(YGGutterColumn, 4.f);
    windowButtonsBox.layout().setMargin(YGEdgeRight, 8.f);

    // Where the sidebar's are (its header's padding): they don't move when it's shown or hidden
    windowButtonsBox.layout().setMargin(YGEdgeLeft, MSidebar::HeaderPadding - 12.f);

    titleBox.setPassive();
    titleBox.layout().setMargin(YGEdgeLeft, 8.f);
    titleBox.layout().setFlexShrink(1.f);
    title.setFontSize(13.f);
    title.setFontStyle(SkFontStyle(SkFontStyle::kBold_Weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant));
    title.setTextColor(AKTheme::Label);
    title.setTruncates(true);
    title.layout().setMaxWidthPercent(100.f); // In a column: cut to the box's width ("Long na…")
    subtitle.setFontSize(11.f);
    subtitle.setTextColor(AKTheme::SecondaryLabel);
    subtitle.setTruncates(true);
    subtitle.layout().setMaxWidthPercent(100.f);
    toolbarSpacer.setPassive();
    toolbarSpacer.layout().setFlex(1.f);

    sidebarButton.setMenuIndicator(true);
    highlightButton.setMenuIndicator(true);
    searchField.layout().setWidth(170.f);
    searchField.layout().setMinWidth(90.f);
    searchField.layout().setFlexShrink(1.f);
    searchField.layout().setMargin(YGEdgeLeft, 6.f);

    sidebarButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){
        // The icon toggles it; the chevron chooses what it shows
        if (AKApp::Get()->pointer().pos().x() > float(sidebarButton.worldRect().right()) - 12.f)
            showSidebarMenu(&e);
        else
            command(m_sidebarMode == SidebarMode::Hidden ? "sidebar-thumbnails" : "sidebar-hide");
    });
    infoButton.onClick.subscribe(this, [this](const auto &){ command("inspector"); });
    zoomOutButton.onClick.subscribe(this, [this](const auto &){ command("zoom-out"); });
    zoomInButton.onClick.subscribe(this, [this](const auto &){ command("zoom-in"); });
    rotateButton.onClick.subscribe(this, [this](const auto &){ command("rotate-left"); });
    markupButton.onClick.subscribe(this, [this](const auto &){ command("markup"); });
    highlightButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){
        if (AKApp::Get()->pointer().pos().x() > float(highlightButton.worldRect().right()) - 12.f)
        {
            showHighlightMenu(&e);
            return;
        }

        // Text selected: highlighted. Otherwise the Highlight tool, on or off
        if (view.hasTextSelection())
            view.highlightSelection(view.highlightColor());
        else
            setTool(view.tool() == Tool::Highlight ? Tool::TextSelect : Tool::Highlight);
    });

    // Searched once typing pauses; Enter: the next match
    searchField.onTextChanged.subscribe(this, [this](const std::string &text){
        if (text.empty())
            view.setSearch({});
        else
            later([this]{ if (searchField.text() != view.searchQuery()) view.setSearch(searchField.text()); });
    });
    searchField.onSubmit.subscribe(this, [this](const std::string &text){
        if (text != view.searchQuery())
            view.setSearch(text);
        else
            view.nextMatch(!AKCanvas::Shift());
    });
}

void ViewerWindow::buildMarkupBar() noexcept
{
    markupBar.layout().setHeight(36.f);
    markupBar.layout().setFlexShrink(0.f);
    markupBar.layout().setAlignItems(YGAlignCenter);
    markupBar.layout().setPadding(YGEdgeHorizontal, 12.f);
    markupBar.layout().setGap(YGGutterColumn, 3.f);
    markupBar.layout().setJustifyContent(YGJustifyCenter);
    markupBar.setVisible(false);

    for (AKSolidColor *separator : { &markupSeparator1, &markupSeparator2, &markupSeparator3 })
    {
        separator->layout().setWidth(1.f);
        separator->layout().setHeight(18.f);
        separator->layout().setMargin(YGEdgeHorizontal, 6.f);
    }

    shapesButton.setMenuIndicator(true);
    shapeStyleButton.setMenuIndicator(true);
    borderColorButton.setMenuIndicator(true);
    fillColorButton.setMenuIndicator(true);
    textStyleButton.setMenuIndicator(true);

    textSelectButton.onClick.subscribe(this, [this](const auto &){ setTool(Tool::TextSelect); });
    selectButton.onClick.subscribe(this, [this](const auto &){ setTool(Tool::Select); });
    sketchButton.onClick.subscribe(this, [this](const auto &){ setTool(Tool::Sketch); });
    shapesButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){ showShapesMenu(&e); });
    textButton.onClick.subscribe(this, [this](const auto &){ setTool(Tool::Text); });
    noteButton.onClick.subscribe(this, [this](const auto &){ setTool(Tool::Note); });
    adjustColorButton.onClick.subscribe(this, [this](const auto &){ command("adjust-color"); });
    adjustSizeButton.onClick.subscribe(this, [this](const auto &){ command("adjust-size"); });
    shapeStyleButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){ showStylePopover(shapeStyleButton, false, &e); });
    borderColorButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){ showColorPopover(borderColorButton, false, &e); });
    fillColorButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){ showColorPopover(fillColorButton, true, &e); });
    textStyleButton.onClick.subscribe(this, [this](const CZPointerButtonEvent &e){ showStylePopover(textStyleButton, true, &e); });
    rotateRightButton.onClick.subscribe(this, [this](const auto &){ command("rotate-right"); });
    cropButton.onClick.subscribe(this, [this](const auto &){ command("crop"); });
}

/* ----------------------------------------- Commands ----------------------------------------- */

void ViewerWindow::add(const std::string &id, const std::string &title, const std::string &shortcut, std::function<void()> run,
                       std::function<bool()> enabled, std::function<bool()> checked) noexcept
{
    Command c;
    c.title = title;
    c.shortcut = shortcut;
    c.run = std::move(run);
    c.enabled = std::move(enabled);
    c.checked = std::move(checked);

    // "⌃⇧S": modifiers, then the key
    size_t i { 0 };

    while (i < shortcut.size())
    {
        if (shortcut.compare(i, 3, "⌃") == 0) { c.ctrl = true; i += 3; }
        else if (shortcut.compare(i, 3, "⇧") == 0) { c.shift = true; i += 3; }
        else if (shortcut.compare(i, 3, "⌥") == 0) { c.alt = true; i += 3; }
        else break;
    }

    if (i < shortcut.size())
        c.key = KeyOf(shortcut.substr(i), c.shift);

    m_commands[id] = std::move(c);
    m_commandOrder.emplace_back(id);
}

void ViewerWindow::addCommands() noexcept
{
    const auto doc { [this]{ return document() != nullptr; } };
    const auto pdf { [this]{ return document() && document()->pdf(); } };
    const auto picture { [this]{ return document() && !document()->pdf(); } };

    /* File */

    add("new-from-clipboard", "New from Clipboard", "⌃N", []{ App::NewFromClipboard(); });
    add("open", "Open…", "⌃O", [this]{ App::ShowOpenDialog(this); });
    add("close", "Close Window", "⌃W", [this]{ close(); });
    add("save", "Save", "⌃S", [this]{ save(); }, [this]{ return document() && (document()->modified() || document()->path().empty()); });
    add("save-as", "Save As…", "⌃⇧S", [this]{ saveAs(false); }, doc);
    add("duplicate", "Duplicate", "", [this]{ saveAs(true); }, picture);
    add("export", "Export…", "", [this]{ exportDialog(false); }, doc);
    add("export-pdf", "Export as PDF…", "", [this]{ exportDialog(true); }, doc);
    add("quit", "Quit Retina", "⌃Q", []{ App::QuitAll(); });

    /* Edit */

    add("undo", "Undo", "⌃Z", [this]{ if (document()) document()->undo(); }, [this]{ return document() && document()->canUndo(); });
    add("redo", "Redo", "⌃⇧Z", [this]{ if (document()) document()->redo(); }, [this]{ return document() && document()->canRedo(); });
    add("cut", "Cut", "⌃X", [this]{ cut(); }, [this]{ return document() && !document()->pdf() && (view.hasSelection() || view.selectedAnnotation()); });
    add("copy", "Copy", "⌃C", [this]{ copy(); }, doc);
    add("paste", "Paste", "⌃V", [this]{ paste(); });
    add("delete", "Delete", "⌫", [this]{ deleteSelection(); }, [this, picture]{ return view.selectedAnnotation().has_value() || (picture() && view.hasSelection()); });
    add("select-all", "Select All", "⌃A", [this]{ view.selectAll(); }, doc);
    add("deselect", "Deselect All", "⌃⇧A", [this]{ view.clearSelection(); }, doc);
    add("find", "Find…", "⌃F", [this]{ focusSearch(); }, pdf);
    add("find-next", "Find Next", "⌃G", [this]{ view.nextMatch(true); }, [this]{ return view.matchCount() > 0; });
    add("find-previous", "Find Previous", "⌃⇧G", [this]{ view.nextMatch(false); }, [this]{ return view.matchCount() > 0; });

    /* View */

    using L = DocumentView::Layout;
    add("continuous", "Continuous Scroll", "⌃1", [this]{ view.setPageLayout(L::Continuous); }, pdf, [this]{ return view.pageLayout() == L::Continuous; });
    add("single", "Single Page", "⌃2", [this]{ view.setPageLayout(L::Single); }, pdf, [this]{ return view.pageLayout() == L::Single; });
    add("sidebar-hide", "Hide Sidebar", "⌃⌥1", [this]{ m_userSidebar = true; setSidebarMode(SidebarMode::Hidden); }, {}, [this]{ return m_sidebarMode == SidebarMode::Hidden; });
    add("sidebar-thumbnails", "Thumbnails", "⌃⌥2", [this]{ m_userSidebar = true; setSidebarMode(SidebarMode::Thumbnails); }, {}, [this]{ return m_sidebarMode == SidebarMode::Thumbnails; });
    add("sidebar-contents", "Table of Contents", "⌃⌥3", [this]{ m_userSidebar = true; setSidebarMode(SidebarMode::Contents); }, pdf, [this]{ return m_sidebarMode == SidebarMode::Contents; });
    add("sidebar-notes", "Highlights and Notes", "⌃⌥4", [this]{ m_userSidebar = true; setSidebarMode(SidebarMode::Notes); }, doc, [this]{ return m_sidebarMode == SidebarMode::Notes; });
    add("markup", "Show Markup Toolbar", "⌃⇧M", [this]{ setMarkupShown(!m_markupShown); }, doc, [this]{ return m_markupShown; });
    add("actual-size", "Actual Size", "⌃0", [this]{ view.actualSize(); }, doc);
    add("zoom-fit", "Zoom to Fit", "⌃9", [this]{ view.zoomToFit(); }, doc);
    add("zoom-in", "Zoom In", "⌃+", [this]{ view.zoomIn(); }, [this]{ return document() && view.zoom() < DocumentView::MaxZoom; });
    add("zoom-out", "Zoom Out", "⌃−", [this]{ view.zoomOut(); }, [this]{ return document() && view.zoom() > DocumentView::MinZoom; });
    add("zoom-selection", "Zoom to Selection", "⌃*", [this]{ view.zoomToSelection(); }, [this]{ return view.hasSelection(); });
    add("slideshow", "Slideshow", "⌃⇧F", [this]{ setSlideshow(!m_slideshow); }, doc);
    add("fullscreen", "Enter Full Screen", "F11", [this]{ setFullscreen(!fullscreen()); });

    /* Go */

    add("previous", "Previous", "PgUp", [this]{ if (!view.pageDown(false)) nextPage(false); }, doc);
    add("next", "Next", "PgDn", [this]{ if (!view.pageDown(true)) nextPage(true); }, doc);
    add("previous-page", "Previous Page", "⌥↑", [this]{ nextPage(false); }, [this]{ return document() && (view.currentPage() > 0 || m_current > 0); });
    add("next-page", "Next Page", "⌥↓", [this]{ nextPage(true); }, [this]{ return document() && (view.currentPage() + 1 < document()->pageCount() || m_current + 1 < m_docs.size()); });
    add("first-page", "First Page", "Home", [this]{ view.goToPage(0); }, pdf);
    add("last-page", "Last Page", "End", [this]{ view.goToPage(document()->pageCount() - 1); }, pdf);
    add("previous-document", "Previous Document", "⌥PgUp", [this]{ selectDocument(m_current - 1); }, [this]{ return m_current > 0; });
    add("next-document", "Next Document", "⌥PgDn", [this]{ selectDocument(m_current + 1); }, [this]{ return m_current + 1 < m_docs.size(); });
    add("go-to-page", "Go to Page…", "⌃⌥G", [this]{ goToPageDialog(); }, pdf);

    /* Tools */

    add("tool-text-select", "Text Selection", "", [this]{ setTool(Tool::TextSelect); }, pdf, [this]{ return view.tool() == Tool::TextSelect; });
    add("tool-select", "Rectangular Selection", "", [this]{ setTool(Tool::Select); }, doc, [this]{ return view.tool() == Tool::Select; });
    add("tool-highlight", "Highlight Text", "⌃⌥H", [this]{ setTool(Tool::Highlight); }, pdf, [this]{ return view.tool() == Tool::Highlight; });
    add("tool-rectangle", "Rectangle", "⌃⌥R", [this]{ setTool(Tool::Rectangle); }, doc, [this]{ return view.tool() == Tool::Rectangle; });
    add("tool-oval", "Oval", "⌃⌥O", [this]{ setTool(Tool::Oval); }, doc, [this]{ return view.tool() == Tool::Oval; });
    add("tool-line", "Line", "⌃⌥L", [this]{ setTool(Tool::Line); }, doc, [this]{ return view.tool() == Tool::Line; });
    add("tool-arrow", "Arrow", "⌃⌥A", [this]{ setTool(Tool::Arrow); }, doc, [this]{ return view.tool() == Tool::Arrow; });
    add("tool-text", "Text", "⌃⌥T", [this]{ setTool(Tool::Text); }, doc, [this]{ return view.tool() == Tool::Text; });
    add("tool-note", "Note", "⌃⌥N", [this]{ setTool(Tool::Note); }, pdf, [this]{ return view.tool() == Tool::Note; });
    add("tool-sketch", "Sketch", "⌃⌥S", [this]{ setTool(Tool::Sketch); }, doc, [this]{ return view.tool() == Tool::Sketch; });
    add("adjust-color", "Adjust Color…", "⌃⌥C", [this]{ showAdjustColor(); }, picture);
    add("adjust-size", "Adjust Size…", "", [this]{ adjustSize(); }, picture);
    add("crop", "Crop", "⌃K", [this]{ crop(); }, [this, picture]{ return picture() && view.hasSelection(); });
    add("rotate-left", "Rotate Left", "⌃L", [this]{ if (document()) document()->rotate(false); }, doc);
    add("rotate-right", "Rotate Right", "⌃R", [this]{ if (document()) document()->rotate(true); }, doc);
    add("flip-horizontal", "Flip Horizontal", "", [this]{ document()->flip(true); }, picture);
    add("flip-vertical", "Flip Vertical", "", [this]{ document()->flip(false); }, picture);
    add("inspector", "Show Inspector", "⌃I", [this]{ showInspector(); }, {}, [this]{ return m_inspector && m_inspector->mapped(); });

    // Window
    add("minimize", "Minimize", "⌃M", [this]{ setMinimized(); });
    add("zoom-window", "Zoom", "", [this]{ setMaximized(!maximized()); });
    add("bring-all-to-front", "Bring All to Front", "", [this]{
        // The others first, this one last (on top)
        for (ViewerWindow *window : App::Windows())
            if (window != this)
                window->activate();
        activate();
    });

    // Help
    add("help", "Retina Help", "", []{ CZProcess::SpawnDetached({ "xdg-open", "https://github.com/CuarzoSoftware/Retina#readme" }); });
}

void ViewerWindow::command(const std::string &id) noexcept
{
    const auto it { m_commands.find(id) };

    if (it == m_commands.end() || (it->second.enabled && !it->second.enabled()))
        return;

    it->second.run();
    scheduleUpdate();
}

void ViewerWindow::keyboardKeyEvent(const CZKeyboardKeyEvent &e)
{
    MToplevel::keyboardKeyEvent(e);

    // The modifiers as these events say (in order: the keymap's state may be ahead of them)
    switch (e.code)
    {
    case KEY_LEFTCTRL:  case KEY_RIGHTCTRL:  m_ctrl = e.isPressed; break;
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: m_shift = e.isPressed; break;
    case KEY_LEFTALT:   case KEY_RIGHTALT:   m_alt = e.isPressed; break;
    default: break;
    }

    if (!e.isPressed)
        return;

    // Typing in a field (search, a mark's text): the keys are its own
    if (dynamic_cast<AKCoreTextEditor*>(scene().keyboardFocus()))
        return;

    uint32_t code { e.code };

    if (code == KEY_DELETE)
        code = KEY_BACKSPACE;
    else if (code == KEY_KPPLUS)
        code = KEY_EQUAL;
    else if (code == KEY_KPMINUS)
        code = KEY_MINUS;

    const bool ctrl { m_ctrl }, shift { m_shift }, alt { m_alt };

    for (const auto &id : m_commandOrder)
    {
        const Command &c { m_commands[id] };

        // + is = with or without Shift
        if (c.key != 0 && c.key == code && c.ctrl == ctrl && c.alt == alt && (c.shift == shift || code == KEY_EQUAL))
        {
            command(id);
            return;
        }
    }

    if (ctrl || !document())
        return;

    // Keys of their own
    switch (code)
    {
    case KEY_ESC:
        if (m_menu.mapped() || (m_popover && m_popover->mapped()))
        {
            m_menu.setMapped(false);

            if (m_popover)
                m_popover->setMapped(false);
        }
        else if (m_slideshow)
            setSlideshow(false);
        else if (view.tool() != Tool::Select && view.tool() != Tool::TextSelect && !view.selectedAnnotation() && !view.hasSelection())
            setTool(document()->pdf() ? Tool::TextSelect : Tool::Select);
        else
            view.clearSelection();
        break;
    case KEY_SPACE:
        if (m_slideshow)
            nextPage(!shift);
        else if (!view.pageDown(!shift))
            nextPage(!shift);
        break;
    case KEY_UP:
    case KEY_DOWN:
        if (m_slideshow)
            nextPage(code == KEY_DOWN);
        else
            view.scrollBy(0.f, code == KEY_DOWN ? 40.f : -40.f);
        break;
    case KEY_LEFT:
    case KEY_RIGHT:
    {
        // The previous or next page (or document), unless zoomed in past the page's width
        if (m_slideshow || view.fitting() || view.fitsWidth())
            nextPage(code == KEY_RIGHT);
        else
            view.scrollBy(code == KEY_RIGHT ? 40.f : -40.f, 0.f);
        break;
    }
    case KEY_ENTER:
        if (const auto index { view.selectedAnnotation() })
        {
            const auto kind { document()->state().annotations[*index].kind };

            if (kind == Annotation::Kind::Text || kind == Annotation::Kind::Note)
                editText(*index);
        }
        break;
    default:
        break;
    }
}

void ViewerWindow::pointerButtonEvent(const CZPointerButtonEvent &e)
{
    MToplevel::pointerButtonEvent(e);
    const SkPoint pos { AKApp::Get()->pointer().pos() };

    // A click away from the text being edited: done
    if (e.pressed && m_editing && !SkRect::Make(activeTextEditor().worldRect()).contains(pos.x(), pos.y()))
        finishTextEdit(true);

    if (!e.pressed || e.button != BTN_LEFT)
        return;

    // Clicked out of a text field: the keyboard comes back to the window
    // (after the press is handled: a field losing it clears the scene's focus)
    const auto inside { [&pos](const AKNode &node){ return node.visible() && SkRect::Make(node.worldRect()).contains(pos.x(), pos.y()); } };

    if (!inside(searchField) && !(m_editing && inside(activeTextEditor())))
        later([this]{
            if (!dynamic_cast<AKCoreTextEditor*>(scene().keyboardFocus()))
                setKeyboardFocus(true);
        });

    // The sidebar's lists
    if (thumbs.visible() && SkRect::Make(thumbs.worldRect()).contains(pos.x(), pos.y()))
    {
        if (const auto index { thumbs.indexAt(pos) }; index && *index < m_thumbItems.size())
        {
            const Item item { m_thumbItems[*index] };

            if (item.doc != m_current)
                selectDocument(item.doc, item.page);
            else
                view.goToPage(item.page);
        }
        return;
    }

    if (rows.visible() && SkRect::Make(rows.worldRect()).contains(pos.x(), pos.y()))
    {
        if (const auto index { rows.indexAt(pos) }; index && *index < m_rows.size())
            selectRow(*index);
    }
}

/* ------------------------------------------ Menus ------------------------------------------ */

void ViewerWindow::buildMenuBar() noexcept
{
    auto heaven { App::Heaven() };

    if (!heaven)
        return;

    m_topbar = HNTopbar::Make();

    if (!m_topbar)
        return;

    const std::vector<std::pair<std::string, std::vector<std::string>>> menus {
        { "File", { "new-from-clipboard", "open", "recent", "-", "close", "save", "save-as", "duplicate", "-", "export", "export-pdf", "-", "quit" } },
        { "Edit", { "undo", "redo", "-", "cut", "copy", "paste", "delete", "select-all", "deselect", "-", "find", "find-next", "find-previous" } },
        { "View", { "continuous", "single", "-", "sidebar-hide", "sidebar-thumbnails", "sidebar-contents", "sidebar-notes", "-", "markup", "-",
                    "actual-size", "zoom-fit", "zoom-in", "zoom-out", "zoom-selection", "-", "slideshow", "fullscreen" } },
        { "Go", { "previous", "next", "-", "previous-page", "next-page", "first-page", "last-page", "-", "previous-document", "next-document", "-", "go-to-page" } },
        { "Tools", { "tool-text-select", "tool-select", "-",
                     ">Annotate:tool-highlight,tool-rectangle,tool-oval,tool-line,tool-arrow,tool-text,tool-note,tool-sketch", "-",
                     "adjust-color", "adjust-size", "-", "crop", "rotate-left", "rotate-right", "flip-horizontal", "flip-vertical", "-", "inspector" } },
        { "Window", { "minimize", "zoom-window", "-", "bring-all-to-front", "windows" } },
        { "Help", { "help" } } };

    const auto addItem { [this](const std::string &id, HNMenu *menu) {
        const Command &c { m_commands[id] };

        if (c.checked)
        {
            auto toggle { HNToggle::Make(c.title, "", c.shortcut, c.checked(), true, menu) };

            if (!toggle)
                return;

            toggle->onClicked.subscribe(this, [this, id](HNObject*){ command(id); });
            m_menuToggles.emplace_back(id, toggle);
            return;
        }

        auto action { HNAction::Make(c.title, "", c.shortcut, true, menu) };

        if (!action)
            return;

        action->onClicked.subscribe(this, [this, id](HNObject*){ command(id); });
        m_menuActions.emplace_back(id, action);
    } };

    for (const auto &[menuTitle, ids] : menus)
    {
        auto menu { HNMenu::Make(menuTitle, "", true, m_topbar.get()) };

        if (!menu)
            continue;

        m_menuObjects.emplace_back(menu);

        for (const auto &id : ids)
        {
            if (id == "-")
                m_menuObjects.emplace_back(HNDivider::Make("", menu.get()));
            else if (id == "recent")
            {
                m_recentMenu = HNMenu::Make("Open Recent", "", true, menu.get());

                if (!m_recentMenu)
                    continue;

                m_menuObjects.emplace_back(m_recentMenu);
                m_recentMenu->onAboutToShow.subscribe(this, [this](HNMenu*){ fillRecentMenu(); });
                fillRecentMenu();
            }
            else if (id == "windows")
            {
                // Listed at the menu's end, as they are when it opens
                m_windowMenu = menu;
                m_windowMenu->onAboutToShow.subscribe(this, [this](HNMenu*){ fillWindowMenu(); });
                fillWindowMenu();
            }
            else if (id[0] == '>')
            {
                // A submenu: ">Title:id,id…"
                const size_t colon { id.find(':') };
                auto sub { HNMenu::Make(id.substr(1, colon - 1), "", true, menu.get()) };

                if (!sub)
                    continue;

                m_menuObjects.emplace_back(sub);

                for (size_t start = colon + 1; start <= id.size(); )
                {
                    const size_t comma { std::min(id.find(',', start), id.size()) };
                    addItem(id.substr(start, comma - start), sub.get());
                    start = comma + 1;
                }
            }
            else
                addItem(id, menu.get());
        }
    }

    heaven->onQuit.subscribe(this, []{ App::QuitAll(); });
}

void ViewerWindow::fillWindowMenu() noexcept
{
    if (!m_windowMenu)
        return;

    m_windowItems.clear();
    const auto windows { App::Windows() };

    if (!windows.empty())
        m_windowItems.emplace_back(HNDivider::Make("", m_windowMenu.get()));

    for (ViewerWindow *window : windows)
    {
        // This one checked, like Preview's
        auto item { HNToggle::Make(window->windowName(), "", "", window == this, true, m_windowMenu.get()) };

        if (!item)
            continue;

        item->onClicked.subscribe(this, [window](HNObject*){
            const auto open { App::Windows() };

            if (std::find(open.begin(), open.end(), window) != open.end())
                window->activate();
        });
        m_windowItems.emplace_back(item);
    }

    if (auto heaven { App::Heaven() })
        heaven->commit();
}

void ViewerWindow::fillRecentMenu() noexcept
{
    if (!m_recentMenu)
        return;

    m_recentItems.clear();

    for (const fs::path &path : App::Recents())
    {
        auto item { HNAction::Make(path.filename().string(), "", "", true, m_recentMenu.get()) };

        if (!item)
            continue;

        item->onClicked.subscribe(this, [path](HNObject*){ App::Open({ path }); });
        m_recentItems.emplace_back(item);
    }

    if (!App::Recents().empty())
        m_recentItems.emplace_back(HNDivider::Make("", m_recentMenu.get()));

    auto clear { HNAction::Make("Clear Menu", "", "", !App::Recents().empty(), m_recentMenu.get()) };

    if (clear)
    {
        clear->onClicked.subscribe(this, [](HNObject*){ App::ClearRecents(); });
        m_recentItems.emplace_back(clear);
    }

    if (auto heaven { App::Heaven() })
        heaven->commit();
}

void ViewerWindow::updateMenuBar() noexcept
{
    auto heaven { App::Heaven() };

    if (!heaven || !m_topbar)
        return;

    for (const auto &[id, action] : m_menuActions)
    {
        const Command &c { m_commands[id] };
        action->setEnabled(!c.enabled || c.enabled());

        if (id == "undo")
            action->setTitle(document() && document()->canUndo() ? "Undo " + document()->undoName() : "Undo");
        else if (id == "redo")
            action->setTitle(document() && document()->canRedo() ? "Redo " + document()->redoName() : "Redo");
        else if (id == "fullscreen")
            action->setTitle(fullscreen() ? "Exit Full Screen" : "Enter Full Screen");
        else if (id == "slideshow")
            action->setTitle(m_slideshow ? "End Slideshow" : "Slideshow");
    }

    for (const auto &[id, toggle] : m_menuToggles)
    {
        const Command &c { m_commands[id] };
        toggle->setEnabled(!c.enabled || c.enabled());
        toggle->setChecked(c.checked());
    }

    heaven->commit();
}

/* ------------------------------------------ Update ------------------------------------------ */

void ViewerWindow::scheduleUpdate() noexcept
{
    if (!m_updateTimer.running())
        m_updateTimer.start(0);
}

void ViewerWindow::update() noexcept
{
    m_updateTimer.stop();
    updateTitle();
    updateToolbars();
    updateSidebar();

    if (states().has(CZWinActivated))
        updateMenuBar();

    // The text being edited follows its mark (zoom, scroll)
    if (m_editing)
    {
        const SkRect r { view.annotationViewRect(*m_editing) };

        if (m_editingInPlace)
        {
            // Where the mark draws its text, at its size (see Annotation::draw())
            textBoxEditor.layout().setPosition(YGEdgeLeft, r.left());
            textBoxEditor.layout().setPosition(YGEdgeTop, r.top());

            if (Document *doc { document() }; doc && *m_editing < doc->state().annotations.size())
            {
                const Style &style { doc->state().annotations[*m_editing].style };
                textBoxEditor.setLook(style, style.fontSize * view.zoom());
            }
        }
        else
        {
            textEditor.layout().setPosition(YGEdgeLeft, r.left());
            textEditor.layout().setPosition(YGEdgeTop, r.bottom() + 4.f);
        }
    }
}

void ViewerWindow::updateTitle() noexcept
{
    Document *doc { document() };

    if (!doc)
    {
        title.setText("Retina");
        subtitle.setText("");
        setTitle("Retina");
        return;
    }

    std::string name { doc->name() };
    const bool renamed { title.text() != name };
    title.setText(name);

    if (renamed)
        App::WindowsChanged(); // The Window menus show its name

    std::string sub;

    if (doc->pdf())
        sub = std::format("Page {} of {}", view.currentPage() + 1, doc->pageCount());
    else if (doc->state().bitmap)
        sub = std::format("{} × {}", doc->state().bitmap->width(), doc->state().bitmap->height());

    if (m_docs.size() > 1)
        sub = std::format("{} of {} · ", m_current + 1, m_docs.size()) + sub;

    if (doc->modified())
        sub += " · Edited";

    if (view.matchCount() > 0)
        sub += std::format(" · Match {} of {}", view.currentMatch() + 1, view.matchCount());
    else if (!view.searchQuery().empty())
        sub += " · Not found";

    subtitle.setText(sub);
    setTitle(name);
}

void ViewerWindow::updateToolbars() noexcept
{
    Document *doc { document() };
    const bool pdf { doc && doc->pdf() }, picture { doc && !doc->pdf() };
    const Tool tool { view.tool() };
    const auto enabled { [this](const char *id){ const Command &c { m_commands[id] }; return !c.enabled || c.enabled(); } };

    windowButtonsBox.setVisible(m_sidebarMode == SidebarMode::Hidden);
    zoomInButton.setEnabled(enabled("zoom-in"));
    zoomOutButton.setEnabled(enabled("zoom-out"));
    rotateButton.setEnabled(doc);
    infoButton.setChecked(m_inspector && m_inspector->mapped());
    markupButton.setEnabled(doc);
    markupButton.setChecked(m_markupShown);
    highlightButton.setVisible(pdf);
    highlightButton.setChecked(tool == Tool::Highlight);
    highlightButton.setIconColor(CZAdaptiveColor(SkColorSetA(view.highlightColor(), 0xFF)));
    searchField.setVisible(pdf);

    textSelectButton.setVisible(pdf);
    textSelectButton.setChecked(tool == Tool::TextSelect);
    selectButton.setChecked(tool == Tool::Select);
    sketchButton.setChecked(tool == Tool::Sketch);
    const bool shape { tool == Tool::Line || tool == Tool::Arrow || tool == Tool::Rectangle || tool == Tool::Oval };
    shapesButton.setChecked(shape);
    shapesButton.setIconName(ToolIcon(shape ? tool : m_lastShape));
    textButton.setChecked(tool == Tool::Text);
    noteButton.setVisible(pdf);
    noteButton.setChecked(tool == Tool::Note);
    markupSeparator1.setVisible(picture);
    adjustColorButton.setVisible(picture);
    adjustColorButton.setChecked(m_adjustColor && m_adjustColor->mapped());
    adjustSizeButton.setVisible(picture);
    cropButton.setVisible(picture);
    cropButton.setEnabled(enabled("crop"));

    const Style &style { view.style() };
    borderColorButton.setIconColor(CZAdaptiveColor(SkColorSetA(style.stroke, 0xFF)));
    fillColorButton.setIconColor(style.fill == SK_ColorTRANSPARENT ? std::nullopt : std::optional(CZAdaptiveColor(SkColorSetA(style.fill, 0xFF))));
}

void ViewerWindow::updateSidebar() noexcept
{
    const bool showThumbs { m_sidebarMode == SidebarMode::Thumbnails };
    const bool showRows { m_sidebarMode == SidebarMode::Contents || m_sidebarMode == SidebarMode::Notes };
    sidebar.setVisible(m_sidebarMode != SidebarMode::Hidden);
    sidebarShadow.setVisible(sidebar.visible());
    thumbs.setVisible(showThumbs);

    if (showThumbs)
    {
        std::vector<Item> items;

        for (size_t d = 0; d < m_docs.size(); d++)
            for (size_t p = 0; p < m_docs[d]->pageCount(); p++)
                items.push_back({ d, p });

        const bool same { items.size() == m_thumbItems.size() };
        m_thumbItems = std::move(items);

        if (!same)
        {
            thumbs.setItemCount(m_thumbItems.size());
            m_revealedThumb.reset(); // E.g. a PDF opened where it was left: its page in view
        }

        thumbs.reloadItems();
        revealThumbnail();
    }

    m_rows.clear();
    Document *doc { document() };

    if (showRows && doc)
    {
        if (m_sidebarMode == SidebarMode::Contents && doc->pdfFile())
        {
            for (const auto &item : doc->pdfFile()->outline())
                m_rows.push_back({ item.title, std::to_string(item.page + 1), item.level, m_current, item.page, std::nullopt });
        }
        else if (m_sidebarMode == SidebarMode::Notes)
        {
            const auto &annotations { doc->state().annotations };

            for (size_t i = 0; i < annotations.size(); i++)
            {
                const Annotation &a { annotations[i] };
                std::string text;

                const char *icon { "" };

                switch (a.kind)
                {
                case Annotation::Kind::Highlight: text = HighlightedText(*doc, a); if (text.empty()) text = "Highlight"; icon = "border_color"; break;
                case Annotation::Kind::Note:      text = a.text.empty() ? "Note" : a.text; icon = "sticky_note_2"; break;
                case Annotation::Kind::Text:      text = a.text.empty() ? "Text" : a.text; icon = "title"; break;
                case Annotation::Kind::Line:      text = "Line"; icon = ToolIcon(Tool::Line); break;
                case Annotation::Kind::Arrow:     text = "Arrow"; icon = ToolIcon(Tool::Arrow); break;
                case Annotation::Kind::Rectangle: text = "Rectangle"; icon = ToolIcon(Tool::Rectangle); break;
                case Annotation::Kind::Oval:      text = "Oval"; icon = ToolIcon(Tool::Oval); break;
                case Annotation::Kind::Sketch:    text = "Sketch"; icon = "gesture"; break;
                }

                // Text on one line (a text box's or note's may have several)
                std::replace(text.begin(), text.end(), '\n', ' ');
                m_rows.push_back({ text, doc->pdf() ? "Page " + std::to_string(a.page + 1) : "", 0, m_current, a.page, i, icon });
            }
        }
    }

    rows.setVisible(showRows && !m_rows.empty());

    if (showRows)
    {
        rows.setItemCount(m_rows.size());
        rows.reloadItems();
    }

    sidebarEmpty.setVisible(showRows && m_rows.empty());
    sidebarEmpty.setText(m_sidebarMode == SidebarMode::Contents ? "No Table of Contents" : "No Highlights or Notes");
}

/* ----------------------------------------- Documents ----------------------------------------- */

void ViewerWindow::openFiles(const std::vector<fs::path> &files) noexcept
{
    const bool idle { m_pending.empty() };
    m_pending.insert(m_pending.end(), files.begin(), files.end());

    if (idle)
        openNext();
}

void ViewerWindow::openNext() noexcept
{
    while (!m_pending.empty())
    {
        const fs::path path { m_pending.front() };
        bool needsPassword { false };
        std::string error;
        auto doc { Document::Open(path, "", needsPassword, error) };

        if (needsPassword)
        {
            askPassword(path, false);
            return;
        }

        m_pending.erase(m_pending.begin());

        if (doc)
        {
            App::AddRecent(path);
            addDocument(std::move(doc));
        }
        else
            m_failed.emplace_back(std::format("“{}”: {}", path.filename().string(), error));
    }

    // Done: what failed, told at once
    if (!m_failed.empty())
    {
        std::string message;

        for (const auto &line : m_failed)
            message += (message.empty() ? "" : "\n") + line;

        m_failed.clear();
        alert(m_docs.empty() ? "The file couldn’t be opened." : "Some files couldn’t be opened.", message, [this]{
            if (m_docs.empty())
                close();
        });
    }
    else if (m_docs.empty())
        close();
}

void ViewerWindow::askPassword(const fs::path &path, bool wrong) noexcept
{
    auto d { std::make_unique<MDialog>(std::format("“{}” is locked", path.filename().string()),
                                       wrong ? "The password is incorrect. Try again." : "Enter the password to open this PDF document.") };
    d->setIcon("lock", AKTheme::SystemGray);
    auto &field { d->own(std::make_unique<AKTextInput>("Password", &d->content)) };
    field.setPasswordMode(true);
    field.setShowsVisibilityToggle(true);
    AKTextInput *input { &field };

    const auto tryOpen { [this, path, input]{
        const std::string password { input->text() };
        later([this, path, password]{
            bool needsPassword { false };
            std::string error;
            auto doc { Document::Open(path, password, needsPassword, error) };

            if (needsPassword)
            {
                askPassword(path, true);
                return;
            }

            m_pending.erase(m_pending.begin());

            if (doc)
            {
                App::AddRecent(path);
                addDocument(std::move(doc));
            }
            else
                m_failed.emplace_back(std::format("“{}”: {}", path.filename().string(), error));

            openNext();
        });
        return true;
    } };

    field.onSubmit.subscribe(d.get(), [this](const std::string &){ if (m_dialog) m_dialog->accept(); });
    d->addButton("Cancel", MDialog::Role::Cancel, [this]{
        later([this]{
            if (!m_pending.empty())
                m_pending.erase(m_pending.begin());
            openNext();
        });
        return true;
    });
    d->addButton("Open", MDialog::Role::Default, tryOpen);
    dialog(std::move(d));
    later([input]{ input->focus(); });
}

void ViewerWindow::addDocument(std::unique_ptr<Document> doc) noexcept
{
    Document *raw { doc.get() };
    m_docs.emplace_back(std::move(doc));
    m_docListeners.emplace_back(raw->onChanged.subscribe(this, [this]{ scheduleUpdate(); }));

    // Several pages or documents: the thumbnails (unless the user chose otherwise)
    if (!m_userSidebar)
    {
        size_t pages { 0 };

        for (const auto &d : m_docs)
            pages += d->pageCount();

        setSidebarMode(pages > 1 ? SidebarMode::Thumbnails : SidebarMode::Hidden);
    }

    if (m_docs.size() == 1)
        selectDocument(0);
    else
        scheduleUpdate();
}

void ViewerWindow::removeDocument(size_t index) noexcept
{
    if (index >= m_docs.size())
        return;

    if (index == m_current)
        view.setDocument(nullptr);

    delete m_docListeners[index];
    m_docListeners.erase(m_docListeners.begin() + long(index));
    m_docs.erase(m_docs.begin() + long(index));

    if (m_docs.empty())
    {
        m_current = 0;
        update();
        return;
    }

    selectDocument(std::min(index, m_docs.size() - 1));
}

void ViewerWindow::selectDocument(size_t index, std::optional<size_t> page) noexcept
{
    if (index >= m_docs.size())
        return;

    finishTextEdit(true);
    if (index != m_current)
        rememberWindowState(); // The one shown until now (not before the first configure)
    m_current = index;

    // A PDF continues where it was left (looked up first: showing it notes its first page)
    if (!page && m_docs[index]->pdf())
        if (const auto last { App::LastPage(m_docs[index]->path()) }; last && *last < m_docs[index]->pageCount())
            page = last;

    view.setDocument(m_docs[index].get());
    view.goToPage(page.value_or(0));

    if (m_adjustColor)
        m_adjustColor->setDocument(document());

    if (m_inspector)
        m_inspector->setDocument(document());

    if (!m_markupShown && Marks(view.tool()))
        view.setTool(document()->pdf() ? Tool::TextSelect : Tool::Select);

    m_revealedThumb.reset();
    revealThumbnail();
    update();
}

void ViewerWindow::revealThumbnail() noexcept
{
    // Only when the page changes: the sidebar may be scrolled away from it meanwhile
    const std::pair<size_t, size_t> current { m_current, view.currentPage() };

    if (!document() || m_revealedThumb == current)
        return;

    for (size_t i = 0; i < m_thumbItems.size(); i++)
        if (m_thumbItems[i].doc == current.first && m_thumbItems[i].page == current.second)
        {
            m_revealedThumb = current; // Not before its thumbnail exists (tried again on the next change)
            thumbs.scrollToItem(i); // Just enough to be fully in view
            break;
        }
}

bool ViewerWindow::modifiedAny() const noexcept
{
    return std::any_of(m_docs.begin(), m_docs.end(), [](const auto &d){ return d->modified(); });
}

void ViewerWindow::save(std::function<void(bool)> then) noexcept
{
    Document *doc { document() };

    if (!doc)
        return;

    finishTextEdit(true);

    if (!doc->canSave())
    {
        saveAs(false);
        return;
    }

    std::string error;

    if (!doc->save(error))
    {
        alert(std::format("“{}” couldn’t be saved.", doc->name()), error);

        if (then)
            then(false);
        return;
    }

    App::AddRecent(doc->path());
    scheduleUpdate();

    if (then)
        then(true);
}

void ViewerWindow::saveAs(bool duplicate) noexcept
{
    Document *doc { document() };

    if (!doc || m_chooser.busy())
        return;

    finishTextEdit(true);

    // Pictures in what they were (or PNG); PDFs as PDFs
    MFileChooser::Options options;
    options.title = duplicate ? "Duplicate" : "Save As";
    options.acceptLabel = "Save";
    const Format current { doc->pdf() ? Format::PDF : WritableFormat(doc->path()).value_or(Format::PNG) };

    for (const FormatInfo &info : Formats())
    {
        if (doc->pdf() && info.format != Format::PDF)
            continue;

        if (info.format == current)
            options.currentFilter = options.filters.size();

        options.filters.push_back({ std::string(info.name), { std::string("*.") + info.extension }, { info.mimeType } });
    }

    const std::string stem { doc->path().empty() ? "Untitled" : doc->path().stem().string() };
    options.name = (duplicate ? stem + " copy" : stem) + "." + Info(current).extension;
    options.folder = doc->path().empty() ? fs::path() : doc->path().parent_path();

    m_chooser.save(this, options, [this, doc, duplicate, current](const std::vector<fs::path> &files, size_t filter){
        if (files.empty() || std::find_if(m_docs.begin(), m_docs.end(), [doc](const auto &d){ return d.get() == doc; }) == m_docs.end())
            return;

        // The format: the extension typed, or the filter's
        fs::path path { files.front() };
        Format format { current };

        if (doc->pdf())
            format = Format::PDF;
        else if (const auto byName { WritableFormat(path) })
            format = *byName;
        else
        {
            size_t i { 0 };

            for (const FormatInfo &info : Formats())
                if (i++ == filter)
                    format = info.format;

            path += std::string(".") + Info(format).extension;
        }

        std::string error;

        if (!doc->exportTo(path, format, 0.92f, view.currentPage(), error))
        {
            alert(std::format("“{}” couldn’t be saved.", path.filename().string()), error);
            return;
        }

        App::AddRecent(path);

        if (duplicate)
        {
            App::Open({ path });
            return;
        }

        // The file saved replaces it (Save As)
        bool needsPassword { false };
        auto saved { Document::Open(path, "", needsPassword, error) };

        if (!saved)
            return;

        const size_t index { size_t(std::find_if(m_docs.begin(), m_docs.end(), [doc](const auto &d){ return d.get() == doc; }) - m_docs.begin()) };
        view.setDocument(nullptr);
        delete m_docListeners[index];
        Document *raw { saved.get() };
        m_docListeners[index] = raw->onChanged.subscribe(this, [this]{ scheduleUpdate(); });
        m_docs[index] = std::move(saved);
        selectDocument(index);
    });
}

void ViewerWindow::exportDialog(bool asPdf) noexcept
{
    Document *doc { document() };

    if (!doc)
        return;

    finishTextEdit(true);

    if (asPdf)
    {
        exportTo(Format::PDF, 1.f);
        return;
    }

    // The format (and its quality), then where (the file chooser)
    auto d { std::make_unique<MDialog>(std::format("Export “{}”", doc->name()),
                                       doc->pdf() ? "A PDF is exported whole; as a picture, the page shown." : "") };
    d->setIcon("ios_share", AKTheme::SystemBlue);

    auto &formatRow { d->own(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &d->content)) };
    formatRow.layout().setAlignItems(YGAlignCenter);
    formatRow.layout().setGap(YGGutterColumn, 8.f);
    auto &formatLabel { d->own(std::make_unique<AKText>("Format:", &formatRow)) };
    formatLabel.setFontSize(12.f);
    formatLabel.layout().setWidth(60.f);

    std::vector<std::string> names;

    for (const FormatInfo &info : Formats())
        names.emplace_back(info.name);

    auto &popup { d->own(std::make_unique<MPopUpButton>(names, &formatRow)) };
    popup.layout().setFlex(1.f);

    auto &qualityRow { d->own(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &d->content)) };
    qualityRow.layout().setAlignItems(YGAlignCenter);
    qualityRow.layout().setGap(YGGutterColumn, 8.f);
    auto &qualityLabel { d->own(std::make_unique<AKText>("Quality:", &qualityRow)) };
    qualityLabel.setFontSize(12.f);
    qualityLabel.layout().setWidth(60.f);
    auto &quality { d->own(std::make_unique<AKSlider>(&qualityRow)) };
    quality.setStyle(AKSlider::Style::Linear);
    quality.layout().setFlex(1.f);
    quality.setValue(0.85f);

    // What it was (pictures), PNG otherwise
    const Format initial { doc->pdf() ? Format::PNG : WritableFormat(doc->path()).value_or(Format::PNG) };
    size_t initialIndex { 0 };

    for (size_t i = 0; i < Formats().size(); i++)
        if (Formats()[i].format == initial)
            initialIndex = i;

    popup.setSelectedIndex(initialIndex);
    qualityRow.setVisible(Formats()[initialIndex].quality);
    AKContainer *qualityRowPtr { &qualityRow };
    popup.onSelected.subscribe(d.get(), [qualityRowPtr](size_t index){
        qualityRowPtr->setVisible(index < Formats().size() && Formats()[index].quality);
    });

    MPopUpButton *popupPtr { &popup };
    AKSlider *qualityPtr { &quality };
    d->addButton("Cancel", MDialog::Role::Cancel);
    d->addButton("Export…", MDialog::Role::Default, [this, popupPtr, qualityPtr]{
        const size_t index { std::min(popupPtr->selectedIndex(), Formats().size() - 1) };
        const Format format { Formats()[index].format };
        const float q { std::max(0.05f, float(qualityPtr->value())) };
        later([this, format, q]{ exportTo(format, q); });
        return true;
    });
    dialog(std::move(d));
}

void ViewerWindow::exportTo(Format format, float quality) noexcept
{
    Document *doc { document() };

    if (!doc || m_chooser.busy())
        return;

    const FormatInfo &info { Info(format) };
    MFileChooser::Options options;
    options.title = "Export";
    options.acceptLabel = "Export";
    options.filters.push_back({ std::string(info.name), { std::string("*.") + info.extension }, { info.mimeType } });
    options.currentFilter = 0;
    std::string stem { doc->path().empty() ? "Untitled" : doc->path().stem().string() };

    if (doc->pdf() && format != Format::PDF)
        stem += std::format(" (page {})", view.currentPage() + 1);

    options.name = stem + "." + info.extension;
    options.folder = doc->path().empty() ? fs::path() : doc->path().parent_path();
    const size_t page { view.currentPage() };

    m_chooser.save(this, options, [this, doc, format, quality, page](const std::vector<fs::path> &files, size_t){
        if (files.empty() || std::find_if(m_docs.begin(), m_docs.end(), [doc](const auto &d){ return d.get() == doc; }) == m_docs.end())
            return;

        fs::path path { files.front() };

        if (path.extension().empty())
            path += std::string(".") + Info(format).extension;

        std::string error;

        if (!doc->exportTo(path, format, quality, page, error))
            alert(std::format("“{}” couldn’t be exported.", path.filename().string()), error);
    });
}

void ViewerWindow::confirmClose(size_t index, std::function<void()> then) noexcept
{
    // The next document with changes
    while (index < m_docs.size() && !m_docs[index]->modified())
        index++;

    if (index >= m_docs.size())
    {
        then();
        return;
    }

    selectDocument(index);
    Document *doc { m_docs[index].get() };
    auto d { std::make_unique<MDialog>(std::format("Do you want to save the changes made to “{}”?", doc->name()),
                                       "Your changes will be lost if you don’t save them.") };
    d->addButton("Don’t Save", MDialog::Role::Normal, [this, index, then]{ later([this, index, then]{ confirmClose(index + 1, then); }); return true; });
    d->addButton("Cancel", MDialog::Role::Cancel);
    d->addButton("Save", MDialog::Role::Default, [this, index, then]{
        later([this, index, then]{
            // Untitled: asked where (then closed later, by hand)
            if (!m_docs[index]->canSave())
            {
                saveAs(false);
                return;
            }

            save([this, index, then](bool saved){
                if (saved)
                    confirmClose(index + 1, then);
            });
        });
        return true;
    });
    dialog(std::move(d));
}

void ViewerWindow::restoreWindowState(const App::WindowState &state) noexcept
{
    m_normalSize = SkISize::Make(std::max(state.width, 420), std::max(state.height, 300));
    layout().setWidth(float(m_normalSize.width()));
    layout().setHeight(float(m_normalSize.height()));

    if (state.fullscreen)
        setFullscreen(true);
    else if (state.maximized)
        setMaximized(true);
}

void ViewerWindow::layoutEvent(const CZLayoutEvent &e)
{
    MToplevel::layoutEvent(e);

    // Its normal size, however it changed (Marco resizes it itself when dragged by an edge: no
    // size is suggested then)
    if (e.changes.has(CZLayoutChangeSize) && !maximized() && !fullscreen() && !m_slideshow)
    {
        const int w { int(std::lround(layout().calculatedWidth())) }, h { int(std::lround(layout().calculatedHeight())) };

        if (w > 0 && h > 0)
            m_normalSize = SkISize::Make(w, h);
    }
}

void ViewerWindow::rememberWindowState() noexcept
{
    const Document *doc { document() };

    if (!doc || !doc->pdf() || doc->path().empty())
        return;

    // A slideshow's full screen isn't the window's
    App::SetLastWindow(doc->path(), { m_normalSize.width(), m_normalSize.height(), maximized() && !m_slideshow, fullscreen() && !m_slideshow });
}

void ViewerWindow::close(std::function<void()> then) noexcept
{
    finishTextEdit(true);
    confirmClose(0, [this, then]{
        m_closing = true;
        rememberWindowState();

        if (m_adjustColor)
            m_adjustColor->setMapped(false);

        if (m_inspector)
            m_inspector->setMapped(false);

        setMapped(false);

        if (then)
            then();
    });
}

/* ------------------------------------------- Edit ------------------------------------------- */

void ViewerWindow::copy() noexcept
{
    Document *doc { document() };
    AKClipboard *clipboard { Clipboard() };

    if (!doc || !clipboard)
        return;

    // A PDF's text
    if (doc->pdf())
    {
        if (view.hasTextSelection())
            clipboard->setText(view.selectedText(), LatestInput());
        return;
    }

    // The picture (or the area selected) as PNG, with its marks and colors
    SkBitmap pixels;

    if (!doc->flatten(pixels))
        return;

    SkPixmap pixmap { pixels.pixmap() };
    const SkIRect area { view.selectionPixels() };

    if (!area.isEmpty())
        pixels.pixmap().extractSubset(&pixmap, area);

    sk_sp<SkData> png { Encode(pixmap, Format::PNG, 1.f) };

    if (!png)
        return;

    clipboard->setData({ { "image/png", std::string(static_cast<const char*>(png->data()), png->size()) } }, LatestInput());
}

void ViewerWindow::cut() noexcept
{
    copy();
    deleteSelection();
}

void ViewerWindow::deleteSelection() noexcept
{
    const auto marks { view.selectedAnnotations() };
    view.deleteSelection();
    Document *doc { document() };

    if (marks.empty() || !doc || m_sidebarMode != SidebarMode::Notes || !sidebar.visible())
        return;

    // The one after them (now where the first was), or the last
    const auto &annotations { doc->state().annotations };

    if (annotations.empty())
        return;

    const size_t next { std::min(marks.front(), annotations.size() - 1) };
    m_rowAnchor = next;
    view.selectAnnotation(next);

    if (annotations[next].page != view.currentPage())
        view.goToPage(annotations[next].page);

    update();

    for (size_t i = 0; i < m_rows.size(); i++)
        if (m_rows[i].annotation == next)
        {
            rows.scrollToItem(i);
            break;
        }
}

void ViewerWindow::selectRow(size_t index) noexcept
{
    const Row row { m_rows[index] };

    // Several marks: of this document, in the list
    if (row.annotation && row.doc == m_current && (m_ctrl || m_shift) && view.selectedAnnotation())
    {
        std::vector<size_t> marks { view.selectedAnnotations() };
        size_t primary { *row.annotation };

        if (m_shift)
        {
            const size_t anchor { m_rowAnchor.value_or(*view.selectedAnnotation()) };
            marks.clear();

            for (size_t i = std::min(anchor, primary); i <= std::max(anchor, primary); i++)
                marks.push_back(i);
        }
        else if (const auto it { std::find(marks.begin(), marks.end(), primary) }; it != marks.end())
        {
            // Unselected (the last one stays)
            if (marks.size() == 1)
                return;

            marks.erase(it);
            primary = view.selectedAnnotation() == primary ? marks.back() : *view.selectedAnnotation();
            m_rowAnchor = primary;
        }
        else
        {
            marks.push_back(primary);
            m_rowAnchor = primary;
        }

        view.selectAnnotations(marks, primary);
        rows.reloadItems();
        return;
    }

    if (row.doc != m_current)
        selectDocument(row.doc, row.page);

    view.goToPage(row.page);

    if (row.annotation)
    {
        m_rowAnchor = row.annotation;
        view.selectAnnotation(row.annotation);
    }
}

void ViewerWindow::paste() noexcept
{
    AKClipboard *clipboard { Clipboard() };

    if (!clipboard)
        return;

    // A picture: added to the window as a new document
    clipboard->requestData({ "image/png", "image/jpeg", "image/webp", "image/bmp" }, [this](std::optional<AKClipboard::Format> data){
        if (!data)
            return;

        SkBitmap bitmap;
        std::string kind, error;

        if (!DecodeData(SkData::MakeWithCopy(data->second.data(), data->second.size()), bitmap, kind, error))
            return;

        if (auto doc { Document::FromBitmap(bitmap) })
        {
            addDocument(std::move(doc));
            selectDocument(m_docs.size() - 1);
        }
    });
}

void ViewerWindow::crop() noexcept
{
    Document *doc { document() };
    const SkIRect area { view.selectionPixels() };

    if (!doc || doc->pdf() || area.isEmpty())
        return;

    view.clearSelection();
    doc->crop(area);
    view.zoomToFit();
}

/* ------------------------------------------- View ------------------------------------------- */

void ViewerWindow::setSidebarMode(SidebarMode mode) noexcept
{
    m_sidebarMode = mode;
    update();
}

void ViewerWindow::setMarkupShown(bool shown) noexcept
{
    m_markupShown = shown;
    markupBar.setVisible(shown);

    // Hidden: back to selecting
    if (!shown && document() && Marks(view.tool()) && view.tool() != Tool::Highlight)
        setTool(document()->pdf() ? Tool::TextSelect : Tool::Select);

    scheduleUpdate();
}

void ViewerWindow::setSlideshow(bool on) noexcept
{
    if (m_slideshow == on)
        return;

    m_slideshow = on;
    finishTextEdit(true);
    m_menu.setMapped(false);

    if (m_popover)
        m_popover->setMapped(false);

    if (on)
    {
        m_sidebarBeforeSlideshow = m_sidebarMode;
        m_sidebarMode = SidebarMode::Hidden;
    }
    else
        m_sidebarMode = m_sidebarBeforeSlideshow;

    toolbar.setVisible(!on);
    toolbarLine.setVisible(!on);
    toolbarShadowArea.setVisible(!on);
    markupBar.setVisible(!on && m_markupShown);
    view.setPageLayout(on ? DocumentView::Layout::Single : DocumentView::Layout::Continuous);
    view.setPresentation(on);
    setFullscreen(on);
    update();
}

void ViewerWindow::focusSearch() noexcept
{
    if (!document() || !document()->pdf())
        return;

    searchField.editor.setKeyboardFocus(true);
}

void ViewerWindow::nextPage(bool forward) noexcept
{
    Document *doc { document() };

    if (!doc)
        return;

    const size_t page { view.currentPage() };

    if (forward)
    {
        if (page + 1 < doc->pageCount())
            view.goToPage(page + 1);
        else if (m_current + 1 < m_docs.size())
            selectDocument(m_current + 1, 0); // Read on: from its start
    }
    else
    {
        if (page > 0)
            view.goToPage(page - 1);
        else if (m_current > 0)
            selectDocument(m_current - 1, m_docs[m_current - 1]->pageCount() - 1);
    }
}

void ViewerWindow::goToPageDialog() noexcept
{
    Document *doc { document() };

    if (!doc || !doc->pdf())
        return;

    auto d { std::make_unique<MDialog>("Go to Page", std::format("Enter a page number (1 to {}).", doc->pageCount())) };
    auto &field { d->own(std::make_unique<AKTextInput>("Page", &d->content)) };
    field.setText(std::to_string(view.currentPage() + 1));
    AKTextInput *input { &field };
    field.onSubmit.subscribe(d.get(), [this](const std::string &){ if (m_dialog) m_dialog->accept(); });
    d->addButton("Cancel", MDialog::Role::Cancel);
    d->addButton("Go", MDialog::Role::Default, [this, input]{
        try
        {
            const long page { std::stol(input->text()) };

            if (document() && page >= 1 && size_t(page) <= document()->pageCount())
            {
                view.goToPage(size_t(page - 1));
                return true;
            }
        }
        catch (...) {}

        return false; // Stays open: not a page
    });
    dialog(std::move(d));
    later([input]{ input->focus(); });
}

/* ------------------------------------------- Tools ------------------------------------------- */

void ViewerWindow::setTool(Tool tool) noexcept
{
    finishTextEdit(true);

    if (tool == Tool::Line || tool == Tool::Arrow || tool == Tool::Rectangle || tool == Tool::Oval)
        m_lastShape = tool;

    // Marking: the markup toolbar shows what's used
    if (Marks(tool) && tool != Tool::Highlight && !m_markupShown)
        setMarkupShown(true);

    view.setTool(tool);
    scheduleUpdate();
}

void ViewerWindow::showShapesMenu(const CZInputEvent *grab) noexcept
{
    m_menu.clear();

    for (Tool tool : { Tool::Line, Tool::Arrow, Tool::Rectangle, Tool::Oval })
        m_menu.addAction((view.tool() == tool ? "✓ " : "    ") + ToolName(tool), [this, tool]{ setTool(tool); });

    m_menu.popup(shapesButton, grab);
}

void ViewerWindow::showSidebarMenu(const CZInputEvent *grab) noexcept
{
    m_menu.clear();

    for (const char *id : { "sidebar-hide", "sidebar-thumbnails", "sidebar-contents", "sidebar-notes" })
    {
        const Command &c { m_commands[id] };
        const std::string label { (c.checked() ? "✓ " : "    ") + c.title };
        m_menu.addAction(label, [this, id = std::string(id)]{ command(id); }, !c.enabled || c.enabled());
    }

    m_menu.popup(sidebarButton, grab);
}

void ViewerWindow::showHighlightMenu(const CZInputEvent *grab) noexcept
{
    static const char *names[] { "Yellow", "Green", "Blue", "Pink", "Purple" };
    m_menu.clear();

    for (size_t i = 0; i < std::size(HighlightColors); i++)
    {
        const SkColor color { HighlightColors[i] };
        m_menu.addAction((view.highlightColor() == color ? "✓ " : "    ") + std::string(names[i]), [this, color]{
            view.setHighlightColor(color);

            if (view.hasTextSelection())
                view.highlightSelection(color);
            else
                setTool(Tool::Highlight);
        });
    }

    m_menu.popup(highlightButton, grab);
}

void ViewerWindow::showColorPopover(AKNode &anchor, bool fill, const CZInputEvent *grab) noexcept
{
    static constexpr SkColor colors[] {
        0xFF000000, 0xFF8E8E93, 0xFFFFFFFF, 0xFFFF3B30, 0xFFFF9500, 0xFFFFCC00,
        0xFF34C759, 0xFF00C7BE, 0xFF007AFF, 0xFF5856D6, 0xFFAF52DE, 0xFFFF2D55 };

    m_popoverNodes.clear();
    m_popover = std::make_unique<MPopover>();

    auto &heading { *static_cast<AKText*>(m_popoverNodes.emplace_back(std::make_unique<AKText>(fill ? "Fill Color" : "Border Color", &m_popover->content)).get()) };
    heading.setFontSize(12.f);
    heading.setTextColor(AKTheme::SecondaryLabel);

    std::vector<SkColor> choices;

    if (fill)
        choices.push_back(SK_ColorTRANSPARENT);

    choices.insert(choices.end(), std::begin(colors), std::end(colors));
    AKContainer *grid { nullptr };
    std::vector<Swatch*> swatches;

    for (size_t i = 0; i < choices.size(); i++)
    {
        if (i % 7 == 0)
        {
            grid = static_cast<AKContainer*>(m_popoverNodes.emplace_back(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &m_popover->content)).get());
            grid->layout().setGap(YGGutterColumn, 6.f);
        }

        // Fills are a bit transparent (what they cover shows)
        auto swatch { std::make_unique<Swatch>(choices[i], grid) };
        const SkColor current { fill ? view.style().fill : view.style().stroke };
        swatch->setSelected(SkColorSetA(current, 0xFF) == SkColorSetA(choices[i], 0xFF) && (current == SK_ColorTRANSPARENT) == (choices[i] == SK_ColorTRANSPARENT));
        swatch->onClick = [this, fill](SkColor color){
            Style style { view.style() };

            if (fill)
                style.fill = color == SK_ColorTRANSPARENT ? color : SkColorSetA(color, 0xC0);
            else
                style.stroke = color;

            view.setStyle(style, fill ? "Fill Color" : "Border Color");

            // The choice shown
            for (auto &node : m_popoverNodes)
                if (auto *s { dynamic_cast<Swatch*>(node.get()) })
                    s->setSelected(s->color() == color);

            scheduleUpdate();
        };
        swatches.push_back(swatch.get());
        m_popoverNodes.emplace_back(std::move(swatch));
    }

    m_popover->popup(anchor, grab);
}

void ViewerWindow::showStylePopover(AKNode &anchor, bool text, const CZInputEvent *grab) noexcept
{
    m_popoverNodes.clear();
    m_popover = std::make_unique<MPopover>();
    m_popover->content.layout().setWidth(220.f);

    auto &heading { *static_cast<AKText*>(m_popoverNodes.emplace_back(std::make_unique<AKText>(text ? "Text Size" : "Line Width", &m_popover->content)).get()) };
    heading.setFontSize(12.f);
    heading.setTextColor(AKTheme::SecondaryLabel);

    auto &row { *static_cast<AKContainer*>(m_popoverNodes.emplace_back(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &m_popover->content)).get()) };
    row.layout().setAlignItems(YGAlignCenter);
    row.layout().setGap(YGGutterColumn, 8.f);
    auto &slider { *static_cast<AKSlider*>(m_popoverNodes.emplace_back(std::make_unique<AKSlider>(&row)).get()) };
    slider.setStyle(AKSlider::Style::Linear);
    slider.layout().setFlex(1.f);
    auto &value { *static_cast<AKText*>(m_popoverNodes.emplace_back(std::make_unique<AKText>("", &row)).get()) };
    value.setFontSize(12.f);
    value.layout().setWidth(40.f);

    // Line widths 1…100, text sizes 8…400 (more for big pictures, whose pixels are small on
    // screen): squared, so small values stay easy to pick
    float side { 0.f };

    if (Document *doc { document() })
    {
        const SkSize page { doc->unrotatedPageSize(view.currentPage()) };
        side = std::min(page.width(), page.height());
    }

    const float min { text ? 8.f : 1.f }, max { text ? std::max(400.f, side * 0.25f) : std::max(100.f, side * 0.025f) };
    const float current { text ? view.style().fontSize : view.style().width };
    slider.setValue(std::sqrt(std::clamp((current - min) / (max - min), 0.f, 1.f)));
    value.setText(std::format("{:.0f} pt", current));
    AKText *valuePtr { &value };

    slider.onValueChanged.subscribe(&slider, [this, text, min, max, valuePtr](SkScalar v){
        const float amount { std::round(min + float(v) * float(v) * (max - min)) };
        Style style { view.style() };

        if (text)
            style.fontSize = amount;
        else
            style.width = amount;

        valuePtr->setText(std::format("{:.0f} pt", amount));

        // The selected mark changes live (one undo step once released)
        if (const auto index { view.selectedAnnotation() }; index && document())
        {
            const size_t i { *index };
            document()->setLive([i, style](Document::State &s){ s.annotations[i].style = style; });
        }

        view.setStyle(style, "");
    });
    slider.onReleased.subscribe(&slider, [this, text](SkScalar){
        if (document())
            document()->commit(text ? "Text Size" : "Line Width");
    });

    // Text: its lines' alignment (Preview's Text Style)
    if (text)
    {
        auto &alignHeading { *static_cast<AKText*>(m_popoverNodes.emplace_back(std::make_unique<AKText>("Alignment", &m_popover->content)).get()) };
        alignHeading.setFontSize(12.f);
        alignHeading.setTextColor(AKTheme::SecondaryLabel);

        auto &alignRow { *static_cast<AKContainer*>(m_popoverNodes.emplace_back(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &m_popover->content)).get()) };
        alignRow.layout().setGap(YGGutterColumn, 4.f);
        std::vector<std::pair<AKToolbarButton*, Style::Align>> buttons;

        for (const auto &[icon, align] : { std::pair { "format_align_left", Style::Align::Left },
                                           std::pair { "format_align_center", Style::Align::Center },
                                           std::pair { "format_align_right", Style::Align::Right } })
        {
            auto &button { *static_cast<AKToolbarButton*>(m_popoverNodes.emplace_back(std::make_unique<AKToolbarButton>(icon, &alignRow)).get()) };
            button.setChecked(view.style().align == align);
            buttons.emplace_back(&button, align);
        }

        static const char *names[] { "Align Left", "Align Center", "Align Right" };

        for (size_t i = 0; i < buttons.size(); i++)
        {
            auto [button, align] { buttons[i] };
            MHelpTag::Set(button, names[i]);
            button->onClick.subscribe(button, [this, buttons, align](const auto &){
                for (const auto &[b, a] : buttons)
                    b->setChecked(a == align);

                Style style { view.style() };
                style.align = align;
                view.setStyle(style, "Text Alignment");
            });
        }
    }

    // Text: bold, italic, underline, strikethrough
    if (text)
    {
        auto &fontHeading { *static_cast<AKText*>(m_popoverNodes.emplace_back(std::make_unique<AKText>("Style", &m_popover->content)).get()) };
        fontHeading.setFontSize(12.f);
        fontHeading.setTextColor(AKTheme::SecondaryLabel);

        auto &fontRow { *static_cast<AKContainer*>(m_popoverNodes.emplace_back(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &m_popover->content)).get()) };
        fontRow.layout().setGap(YGGutterColumn, 4.f);

        using Flag = bool Style::*;
        const std::tuple<const char*, const char*, Flag> toggles[] {
            { "format_bold", "Bold", &Style::bold },
            { "format_italic", "Italic", &Style::italic },
            { "format_underlined", "Underline", &Style::underline },
            { "format_strikethrough", "Strikethrough", &Style::strikethrough } };

        for (const auto &[icon, name, flag] : toggles)
        {
            auto &button { *static_cast<AKToolbarButton*>(m_popoverNodes.emplace_back(std::make_unique<AKToolbarButton>(icon, &fontRow)).get()) };
            button.setChecked(view.style().*flag);
            MHelpTag::Set(&button, name);
            AKToolbarButton *b { &button };
            button.onClick.subscribe(b, [this, b, flag, name](const auto &){
                Style style { view.style() };
                style.*flag = !(style.*flag);
                b->setChecked(style.*flag);
                view.setStyle(style, name);
            });
        }
    }

    m_popover->popup(anchor, grab);
}

void ViewerWindow::adjustSize() noexcept
{
    Document *doc { document() };

    if (!doc || doc->pdf() || !doc->state().bitmap)
        return;

    const int w0 { doc->state().bitmap->width() }, h0 { doc->state().bitmap->height() };
    auto d { std::make_unique<MDialog>("Adjust Size", std::format("Now {} × {} pixels.", w0, h0)) };
    d->setIcon("photo_size_select_large", AKTheme::SystemBlue);

    const auto addRow { [&d](const std::string &label) -> AKTextInput& {
        auto &row { d->own(std::make_unique<AKContainer>(YGFlexDirectionRow, false, &d->content)) };
        row.layout().setAlignItems(YGAlignCenter);
        row.layout().setGap(YGGutterColumn, 8.f);
        auto &text { d->own(std::make_unique<AKText>(label, &row)) };
        text.setFontSize(12.f);
        text.layout().setWidth(60.f);
        auto &field { d->own(std::make_unique<AKTextInput>("", &row)) };
        field.layout().setFlex(1.f);
        auto &unit { d->own(std::make_unique<AKText>("pixels", &row)) };
        unit.setFontSize(12.f);
        unit.setTextColor(AKTheme::SecondaryLabel);
        return field;
    } };

    AKTextInput &width { addRow("Width:") };
    AKTextInput &height { addRow("Height:") };
    auto &proportional { d->own(std::make_unique<AKCheckBox>("Scale proportionally", true, &d->content)) };
    width.setText(std::to_string(w0));
    height.setText(std::to_string(h0));

    // One follows the other while proportional (not while it's set from here)
    auto busy { std::make_shared<bool>(false) };
    AKTextInput *wp { &width }, *hp { &height };
    AKCheckBox *pp { &proportional };
    const auto number { [](const std::string &s) -> int { try { return std::stoi(s); } catch (...) { return 0; } } };

    width.onTextChanged.subscribe(d.get(), [=](const std::string &t){
        if (*busy || !pp->checked() || number(t) <= 0)
            return;
        *busy = true;
        hp->setText(std::to_string(std::max(1, int(std::lround(double(number(t)) * h0 / w0)))));
        *busy = false;
    });
    height.onTextChanged.subscribe(d.get(), [=](const std::string &t){
        if (*busy || !pp->checked() || number(t) <= 0)
            return;
        *busy = true;
        wp->setText(std::to_string(std::max(1, int(std::lround(double(number(t)) * w0 / h0)))));
        *busy = false;
    });

    d->addButton("Cancel", MDialog::Role::Cancel);
    d->addButton("OK", MDialog::Role::Default, [this, wp, hp, number, w0, h0]{
        const int w { number(wp->text()) }, h { number(hp->text()) };

        if (w <= 0 || h <= 0 || w > 32768 || h > 32768)
            return false;

        if ((w != w0 || h != h0) && document())
        {
            document()->resize(SkISize::Make(w, h));
            later([this]{ view.zoomToFit(); });
        }

        return true;
    });
    dialog(std::move(d));
}

void ViewerWindow::showAdjustColor() noexcept
{
    if (!m_adjustColor)
    {
        m_adjustColor = std::make_unique<AdjustColorWindow>();
        m_adjustColor->onMappedChanged.subscribe(this, [this]{
            if (!m_adjustColor->mapped())
                view.pickColor(nullptr);
            scheduleUpdate();
        });
        m_adjustColor->onPickColor = [this](std::function<void(SkColor)> done){ view.pickColor(std::move(done)); };
    }

    m_adjustColor->setDocument(document());
    m_adjustColor->setParentToplevel(this);
    m_adjustColor->setMapped(!m_adjustColor->mapped());
    scheduleUpdate();
}

void ViewerWindow::showInspector() noexcept
{
    if (!m_inspector)
    {
        m_inspector = std::make_unique<InspectorWindow>();
        m_inspector->onMappedChanged.subscribe(this, [this]{ scheduleUpdate(); });
    }

    m_inspector->setDocument(document());
    m_inspector->setParentToplevel(this);
    m_inspector->setMapped(!m_inspector->mapped());
    scheduleUpdate();
}

void ViewerWindow::editText(size_t index) noexcept
{
    Document *doc { document() };

    if (!doc || index >= doc->state().annotations.size())
        return;

    m_editing = index;
    const Annotation &a { doc->state().annotations[index] };
    m_editingInPlace = a.kind == Annotation::Kind::Text;

    if (m_editingInPlace)
    {
        // Typed over the mark, which isn't drawn meanwhile (nor selected: its box changes)
        view.selectAnnotation(std::nullopt);
        view.setHiddenAnnotation(index);
        textBoxEditor.setText(a.text);
        textBoxEditor.setVisible(true);
        update();
        textBoxEditor.setKeyboardFocus(true);
        textBoxEditor.selectAll();
        return;
    }

    view.selectAnnotation(index);
    textEditor.setPlaceholder("Note");
    textEditor.setText(a.text);
    textEditor.layout().setWidth(std::max(180.f, view.annotationViewRect(index).width()));
    textEditor.setVisible(true);
    update();
    textEditor.focus();
}

void ViewerWindow::finishTextEdit(bool keep) noexcept
{
    if (!m_editing)
        return;

    const size_t index { *m_editing };
    const bool inPlace { m_editingInPlace };
    m_editing.reset();
    m_editingInPlace = false;
    textEditor.setVisible(false);
    textEditor.editor.setKeyboardFocus(false);
    textBoxEditor.setVisible(false);
    textBoxEditor.setKeyboardFocus(false);
    view.setHiddenAnnotation(std::nullopt);
    setKeyboardFocus(true);
    Document *doc { document() };

    if (!doc || index >= doc->state().annotations.size())
        return;

    const std::string text { inPlace ? textBoxEditor.text() : textEditor.text() };
    const Annotation &a { doc->state().annotations[index] };

    // An empty text box goes away (a note stays: it's its icon)
    if (text.empty() && a.kind == Annotation::Kind::Text)
    {
        doc->apply("Delete", [index](Document::State &s){ s.annotations.erase(s.annotations.begin() + long(index)); });
        return;
    }

    if (inPlace)
        view.selectAnnotation(index);

    if (!keep || text == a.text)
        return;

    // A text box fits its text: the editor's size, in page units
    const float zoom { std::max(view.zoom(), 0.0001f) };
    const SkSize textSize { SkSize::Make(textBoxEditor.layout().calculatedWidth() / zoom, textBoxEditor.layout().calculatedHeight() / zoom) };

    doc->apply("Edit Text", [index, text, inPlace, textSize](Document::State &s){
        Annotation &mark { s.annotations[index] };
        mark.text = text;

        if (mark.kind == Annotation::Kind::Text && inPlace)
        {
            const SkRect r { mark.rect() };
            mark.a = { r.left(), r.top() };
            mark.b = { r.left() + std::ceil(textSize.width()) + 2.f, r.top() + std::ceil(textSize.height()) };
        }
    });
}

/* ------------------------------------------ Dialogs ------------------------------------------ */

void ViewerWindow::alert(const std::string &titleText, const std::string &message, std::function<void()> then) noexcept
{
    auto d { std::make_unique<MDialog>(titleText, message) };
    d->setIcon("warning", AKTheme::SystemOrange);
    d->addButton("OK", MDialog::Role::Default, [this, then]{
        if (then)
            later(then);
        return true;
    });
    dialog(std::move(d));
}

void ViewerWindow::dialog(std::unique_ptr<MDialog> d) noexcept
{
    // One at a time: the one shown is replaced
    if (m_dialog)
        m_dialog->setMapped(false);

    m_dialog = std::move(d);
    m_dialog->open(*this);
}

void ViewerWindow::later(std::function<void()> fn) noexcept
{
    m_later.emplace_back(std::move(fn));

    if (!m_laterTimer.running())
        m_laterTimer.start(0);
}

}
