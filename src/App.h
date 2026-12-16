#ifndef RT_APP_H
#define RT_APP_H

#include <CZ/Marco/MCommands.h>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace CZ { class MToplevel; struct MAppRequest; }

namespace RT
{

class ViewerWindow;
class Document;

/// The app: its windows, recent files and what opens them.
namespace App
{
    /// What it's launched for, by this process or another: opens its files, or just comes forward
    /// (asks for files if there's no window).
    void Handle(const CZ::MAppRequest &request) noexcept;

    /// Opens @p files in a new window (several: in the same one, like Preview),
    /// activated with @p activationToken.
    void Open(const std::vector<std::filesystem::path> &files, const std::string &activationToken = {}) noexcept;

    /// Shows a window with @p doc.
    void OpenDocument(std::unique_ptr<Document> doc) noexcept;

    /// Asks for files to open (@p parent: the dialog's window). Nothing chosen and no window: quits.
    void ShowOpenDialog(CZ::MToplevel *parent) noexcept;

    /// A new window with the picture in the clipboard (File > New from Clipboard).
    void NewFromClipboard() noexcept;

    /// The files opened lately (most recent first).
    const std::vector<std::filesystem::path> &Recents() noexcept;
    void AddRecent(const std::filesystem::path &path) noexcept;
    void ClearRecents() noexcept;

    /// The page a PDF was last left at (none: never, or its first page).
    std::optional<size_t> LastPage(const std::filesystem::path &path) noexcept;
    /// Remembers where @p path was left (saved shortly after, and when the app quits).
    void SetLastPage(const std::filesystem::path &path, size_t page) noexcept;
    /// How a PDF's window was left: its size (not maximized or full screen) and state.
    struct WindowState { int width, height; bool maximized, fullscreen; };
    std::optional<WindowState> LastWindow(const std::filesystem::path &path) noexcept;
    void SetLastWindow(const std::filesystem::path &path, const WindowState &state) noexcept;

    /// Writes the pages and windows pending to be saved now.
    void SaveLastPages() noexcept;

    /// The window closed: destroyed (soon), and the app quits if it was the last one.
    void WindowClosed(ViewerWindow *window) noexcept;

    /// The first window open (nullptr: none).
    ViewerWindow *FirstWindow() noexcept;

    /// The windows shown, oldest first (Window menu).
    std::vector<ViewerWindow*> Windows() noexcept;

    /// Every window, to quit (each asks about unsaved changes).
    void QuitAll() noexcept;

    /// Destroys what's left before the app is.
    void Unload() noexcept;

    /// The bar's app menu: its name, About (see MApp::setAbout()) and Quit.
    void InitMenuBar() noexcept;

    /// The recent files and "Clear Menu", for the menus.
    std::vector<CZ::MCommands::Item> RecentItems() noexcept;
}

}

#endif
