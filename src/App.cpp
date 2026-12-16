#include <App.h>
#include <Core/Codec.h>
#include <Core/Document.h>
#include <UI/ViewerWindow.h>
#include <CZ/AK/AKApp.h>
#include <CZ/AK/AKClipboard.h>
#include <CZ/Marco/MApp.h>
#include <CZ/Marco/MFileChooser.h>
#include <CZ/Marco/Roles/MAboutWindow.h>
#include <CZ/Heaven/Client/HNClient.h>
#include <CZ/Heaven/Client/HNTopbar.h>
#include <CZ/Heaven/Client/HNMenu.h>
#include <CZ/Heaven/Client/HNAction.h>
#include <CZ/Heaven/Client/HNDivider.h>
#include <CZ/Core/Utils/CZProcess.h>
#include <CZ/Core/CZTimer.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>

using namespace CZ;
namespace fs = std::filesystem;

namespace RT::App
{

static constexpr size_t MaxRecents { 10 };
static std::vector<std::unique_ptr<ViewerWindow>> s_windows;
static std::vector<fs::path> s_recents;
static bool s_recentsLoaded { false };
static std::unique_ptr<MFileChooser> s_chooser;
static std::unique_ptr<MAboutWindow> s_about;

// The menu bar while there's no window (e.g. started without files: only the Open dialog shows),
// like Preview's with only its Open panel
static struct
{
    std::shared_ptr<HNClientAPI::HNTopbar> topbar;
    std::shared_ptr<HNClientAPI::HNMenu> recent;
    std::vector<std::shared_ptr<HNClientAPI::HNObject>> objects, recentItems;
} s_appMenus;

static void FillAppRecentMenu() noexcept
{
    using namespace HNClientAPI;

    if (!s_appMenus.recent)
        return;

    s_appMenus.recentItems.clear();

    for (const fs::path &path : Recents())
        if (auto item { HNAction::Make(path.filename().string(), "", "", true, s_appMenus.recent.get()) })
        {
            item->onClicked.subscribe(item.get(), [path](HNObject*){ Open({ path }); });
            s_appMenus.recentItems.emplace_back(item);
        }
}

static void ShowAppMenuBar() noexcept
{
    using namespace HNClientAPI;
    auto heaven { Heaven() };

    if (!heaven)
        return;

    if (!s_appMenus.topbar && (s_appMenus.topbar = HNTopbar::Make()))
    {
        auto &objects { s_appMenus.objects };
        const auto action { [&objects](const std::string &title, const std::string &shortcut, HNMenu *menu, std::function<void()> run) {
            if (auto item { HNAction::Make(title, "", shortcut, true, menu) })
            {
                item->onClicked.subscribe(item.get(), [run](HNObject*){ run(); });
                objects.emplace_back(item);
            }
        } };

        if (auto file { HNMenu::Make("File", "", true, s_appMenus.topbar.get()) })
        {
            objects.emplace_back(file);
            action("New from Clipboard", "⌃N", file.get(), []{ NewFromClipboard(); });
            action("Open…", "⌃O", file.get(), []{ ShowOpenDialog(nullptr); });

            if ((s_appMenus.recent = HNMenu::Make("Open Recent", "", true, file.get())))
            {
                s_appMenus.recent->onAboutToShow.subscribe(s_appMenus.recent.get(), [](HNMenu*){
                    FillAppRecentMenu();

                    if (auto heaven { Heaven() })
                        heaven->commit();
                });
                FillAppRecentMenu();
            }
        }

        if (auto help { HNMenu::Make("Help", "", true, s_appMenus.topbar.get()) })
        {
            objects.emplace_back(help);
            action("Retina Help", "", help.get(), []{ CZProcess::SpawnDetached({ "xdg-open", "https://github.com/CuarzoSoftware/Retina#readme" }); });
        }

        heaven->onQuit.subscribe(MApp::Get().get(), []{
            if (s_windows.empty())
                MApp::Get()->exit();
        });
    }

    if (s_appMenus.topbar)
    {
        heaven->setActiveTopbar(s_appMenus.topbar.get());
        heaven->commit();
    }
}

/// @p restore: a file whose window's size and state it gets (from the first configure), if known.
static ViewerWindow *NewWindow(const fs::path &restore = {}) noexcept
{
    auto &window { s_windows.emplace_back(std::make_unique<ViewerWindow>()) };
    ViewerWindow *w { window.get() };
    w->onMappedChanged.subscribe(w, [w]{
        if (!w->mapped())
            WindowClosed(w);
    });

    if (const auto state { LastWindow(restore) })
        w->restoreWindowState(*state);

    w->setMapped(true);
    return w;
}

void Open(const std::vector<fs::path> &files) noexcept
{
    if (files.empty())
        return;

    NewWindow(files.front())->openFiles(files);
}

void OpenDocument(std::unique_ptr<Document> doc) noexcept
{
    if (doc)
        NewWindow()->addDocument(std::move(doc));
}

void ShowOpenDialog(MToplevel *parent) noexcept
{
    if (!s_chooser)
        s_chooser = std::make_unique<MFileChooser>();

    if (s_chooser->busy())
        return;

    MFileChooser::Options options;
    options.title = "Open";
    options.acceptLabel = "Open";
    options.multiple = true;
    options.filters = {
        { "Images and PDF Documents", { "*.png", "*.jpg", "*.jpeg", "*.jpe", "*.jfif", "*.webp", "*.bmp", "*.ico", "*.wbmp", "*.svg", "*.pdf",
                                        "*.PNG", "*.JPG", "*.JPEG", "*.WEBP", "*.BMP", "*.SVG", "*.PDF" }, {} },
        { "Images", {}, { "image/png", "image/jpeg", "image/webp", "image/bmp", "image/x-icon", "image/vnd.microsoft.icon", "image/svg+xml" } },
        { "PDF Documents", {}, { "application/pdf" } } };
    options.currentFilter = 0;

    // No window yet: the app's menus show over the dialog
    if (Windows().empty())
        ShowAppMenuBar();

    const bool started { s_chooser->open(parent, options, [](const std::vector<fs::path> &files, size_t){
        if (!files.empty())
            Open(files);
        else if (s_windows.empty())
            MApp::Get()->exit(); // Started without files: nothing chosen
    }) };

    if (!started && s_windows.empty())
    {
        fprintf(stderr, "cz-retina: no file chooser (xdg-desktop-portal) available; pass the files to open as arguments.\n");
        MApp::Get()->exit(1);
    }
}

void NewFromClipboard() noexcept
{
    AKClipboard *clipboard { AKApp::Get() ? AKApp::Get()->clipboard() : nullptr };

    if (!clipboard)
        return;

    clipboard->requestData({ "image/png", "image/jpeg", "image/webp", "image/bmp" }, [](std::optional<AKClipboard::Format> data){
        if (!data)
            return;

        SkBitmap bitmap;
        std::string kind, error;

        if (DecodeData(SkData::MakeWithCopy(data->second.data(), data->second.size()), bitmap, kind, error))
            OpenDocument(Document::FromBitmap(bitmap));
    });
}

static fs::path StateDir() noexcept
{
    const char *state { getenv("XDG_STATE_HOME") };
    const char *home { getenv("HOME") };
    fs::path dir { state && *state ? fs::path(state) : fs::path(home ? home : "/tmp") / ".local" / "state" };
    return dir / "cz-retina";
}

static fs::path RecentsFile() noexcept
{
    return StateDir() / "recent";
}

/* Where each PDF was left: "page<TAB>width<TAB>height<TAB>flags<TAB>path" lines, the most
 * recently used first (flags: m maximized, f full screen, - none; no window: 0 0 -). Older files
 * have "page<TAB>path" lines. */

struct FileState
{
    fs::path path;
    size_t page { 0 };
    std::optional<WindowState> window;
};

static constexpr size_t MaxLastPages { 500 };
static std::vector<FileState> s_lastPages;
static bool s_lastPagesLoaded { false }, s_lastPagesDirty { false };
static std::unique_ptr<CZTimer> s_lastPagesTimer;

static void LoadLastPages() noexcept
{
    if (s_lastPagesLoaded)
        return;

    s_lastPagesLoaded = true;
    std::ifstream in { StateDir() / "pages" };
    std::string line;

    while (std::getline(in, line) && s_lastPages.size() < MaxLastPages)
    {
        std::vector<std::string> fields;

        // The path last: it may have tabs
        for (size_t start { 0 }; fields.size() < 4; )
        {
            const size_t tab { line.find('\t', start) };

            if (tab == std::string::npos)
                break;

            fields.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }

        try
        {
            FileState f;

            if (fields.size() == 4) // page, width, height, flags
            {
                f.page = std::stoul(fields[0]);
                const int w { std::stoi(fields[1]) }, h { std::stoi(fields[2]) };

                if (w > 0 && h > 0)
                    f.window = WindowState { w, h, fields[3].find('m') != std::string::npos, fields[3].find('f') != std::string::npos };

                size_t at { 0 };
                for (const auto &field : fields)
                    at += field.size() + 1;
                f.path = line.substr(at);
            }
            else if (!fields.empty()) // Older: page, path
            {
                f.page = std::stoul(fields[0]);
                f.path = line.substr(fields[0].size() + 1);
            }
            else
                continue;

            if (!f.path.empty())
                s_lastPages.emplace_back(std::move(f));
        }
        catch (...) {}
    }
}

static fs::path Absolute(const fs::path &path) noexcept
{
    std::error_code ec;
    return fs::absolute(path, ec);
}

static FileState *Find(const fs::path &absolute) noexcept
{
    LoadLastPages();

    for (FileState &f : s_lastPages)
        if (f.path == absolute)
            return &f;

    return nullptr;
}

// Moved first (the most recent), or added; nullptr: nothing to keep (and removed)
static void Update(const fs::path &path, const std::function<void(FileState&)> &change) noexcept
{
    if (path.empty())
        return;

    const fs::path absolute { Absolute(path) };
    FileState f;

    if (const FileState *found { Find(absolute) })
        f = *found;
    else
        f.path = absolute;

    const FileState before { f };
    change(f);

    if (!s_lastPages.empty() && s_lastPages.front().path == absolute && before.page == f.page &&
        before.window.has_value() == f.window.has_value() &&
        (!f.window || (f.window->width == before.window->width && f.window->height == before.window->height &&
                       f.window->maximized == before.window->maximized && f.window->fullscreen == before.window->fullscreen)))
        return; // Nothing new

    std::erase_if(s_lastPages, [&](const FileState &e){ return e.path == absolute; });

    if (f.page > 0 || f.window) // The first page and no window: nothing to remember
        s_lastPages.insert(s_lastPages.begin(), std::move(f));

    if (s_lastPages.size() > MaxLastPages)
        s_lastPages.resize(MaxLastPages);

    // Written a moment later: not on every page turned
    s_lastPagesDirty = true;

    if (!s_lastPagesTimer)
        s_lastPagesTimer = std::make_unique<CZTimer>([](CZTimer*){ SaveLastPages(); });

    s_lastPagesTimer->start(1000);
}

std::optional<size_t> LastPage(const fs::path &path) noexcept
{
    if (path.empty())
        return std::nullopt;

    if (const FileState *f { Find(Absolute(path)) }; f && f->page > 0)
        return f->page;

    return std::nullopt;
}

void SetLastPage(const fs::path &path, size_t page) noexcept
{
    Update(path, [page](FileState &f){ f.page = page; });
}

std::optional<WindowState> LastWindow(const fs::path &path) noexcept
{
    if (path.empty())
        return std::nullopt;

    if (const FileState *f { Find(Absolute(path)) })
        return f->window;

    return std::nullopt;
}

void SetLastWindow(const fs::path &path, const WindowState &state) noexcept
{
    Update(path, [&state](FileState &f){ f.window = state; });
}

void SaveLastPages() noexcept
{
    if (!s_lastPagesDirty)
        return;

    s_lastPagesDirty = false;

    if (s_lastPagesTimer)
        s_lastPagesTimer->stop();

    std::error_code ec;
    fs::create_directories(StateDir(), ec);
    const fs::path file { StateDir() / "pages" }, tmp { StateDir() / "pages.tmp" };

    {
        std::ofstream out { tmp, std::ios::trunc };

        for (const FileState &f : s_lastPages)
        {
            if (f.window)
                out << f.page << '\t' << f.window->width << '\t' << f.window->height << '\t'
                    << (f.window->maximized ? "m" : "") << (f.window->fullscreen ? "f" : "")
                    << (f.window->maximized || f.window->fullscreen ? "" : "-") << '\t';
            else
                out << f.page << "\t0\t0\t-\t";

            out << f.path.string() << '\n';
        }

        if (!out)
            return;
    }

    fs::rename(tmp, file, ec); // Whole: never half written
}

static void SaveRecents() noexcept
{
    std::error_code ec;
    const fs::path file { RecentsFile() };
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out { file, std::ios::trunc };

    for (const auto &path : s_recents)
        out << path.string() << '\n';
}

const std::vector<fs::path> &Recents() noexcept
{
    if (!s_recentsLoaded)
    {
        s_recentsLoaded = true;
        std::ifstream in { RecentsFile() };
        std::string line;
        std::error_code ec;

        while (std::getline(in, line) && s_recents.size() < MaxRecents)
            if (!line.empty() && fs::exists(line, ec))
                s_recents.emplace_back(line);
    }

    return s_recents;
}

void AddRecent(const fs::path &path) noexcept
{
    if (path.empty())
        return;

    Recents();
    std::error_code ec;
    fs::path absolute { fs::absolute(path, ec) };
    std::erase(s_recents, absolute);
    s_recents.insert(s_recents.begin(), absolute);

    if (s_recents.size() > MaxRecents)
        s_recents.resize(MaxRecents);

    SaveRecents();
}

void ClearRecents() noexcept
{
    s_recents.clear();
    s_recentsLoaded = true;
    SaveRecents();
}

void WindowClosed(ViewerWindow *window) noexcept
{
    // Not from its own signal: later
    CZTimer::OneShot(0, [window](CZTimer*){
        const auto it { std::find_if(s_windows.begin(), s_windows.end(), [window](const auto &w){ return w.get() == window; }) };

        if (it == s_windows.end() || (*it)->mapped())
            return;

        s_windows.erase(it);

        if (s_windows.empty() && !(s_chooser && s_chooser->busy()))
            MApp::Get()->exit();
    });
}

ViewerWindow *FirstWindow() noexcept
{
    return s_windows.empty() ? nullptr : s_windows.front().get();
}

std::vector<ViewerWindow*> Windows() noexcept
{
    std::vector<ViewerWindow*> windows;

    for (const auto &window : s_windows)
        if (window->mapped())
            windows.emplace_back(window.get());

    return windows;
}

void WindowsChanged() noexcept
{
    for (const auto &window : s_windows)
        window->fillWindowMenu();
}

void QuitAll() noexcept
{
    // One after the other (each may ask about its changes); cancelled: stops
    for (const auto &window : s_windows)
        if (window->mapped())
        {
            window->close([]{ QuitAll(); });
            return;
        }

    MApp::Get()->exit();
}

void About(const std::string &activationToken) noexcept
{
    if (!s_about)
    {
        s_about = std::make_unique<MAboutWindow>(MAboutWindow::Info {
            .name = "Retina",
            .version = APP_VERSION,
            .description = "View, mark up and edit your pictures and PDF documents.",
            .details = {
                { "Developer", "Eduardo Hopperdietzel" },
                { "Contact", "ehopperdietzel@gmail.com", "mailto:ehopperdietzel@gmail.com" },
                { "Source Code", "github.com/CuarzoSoftware/Retina", "https://github.com/CuarzoSoftware/Retina" },
                { "Report a Bug", "Issues on GitHub", "https://github.com/CuarzoSoftware/Retina/issues" },
                { "License", "GNU LGPL 2.1", "https://github.com/CuarzoSoftware/Retina/blob/main/LICENSE" },
                { "Part of", "Cuarzo Desktop", "https://github.com/CuarzoSoftware/Cuarzo" } },
            .copyright = "Copyright © 2026 Eduardo Hopperdietzel",
            .icon = "accessories-image-viewer" });
    }

    s_about->open(activationToken);
}

void Unload() noexcept
{
    s_about.reset();
}

std::shared_ptr<HNClientAPI::HNClient> Heaven() noexcept
{
    static std::shared_ptr<HNClientAPI::HNClient> client;
    static bool tried { false };

    if (!tried)
    {
        tried = true;
        client = HNClientAPI::HNClient::GetOrMake();

        if (client)
        {
            client->setName("Retina");

            // How the bar knows which windows are Retina's (without it, it shows none of its menus)
            auto app { MApp::Get() };
            client->setPrivateHandle(app->privateHandle());
            app->onPrivateHandleChanged.subscribe(app.get(), []{
                if (auto heaven { Heaven() })
                {
                    heaven->setPrivateHandle(MApp::Get()->privateHandle());
                    heaven->commit();
                }
            });

            // The bar's own "About" item, in the menu with the app's name
            client->onAbout.subscribe(app.get(), []{ About(Heaven()->activationToken()); });
            client->commit();
        }
    }

    return client;
}

}
