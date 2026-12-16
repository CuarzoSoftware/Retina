#ifndef RT_APP_H
#define RT_APP_H

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace CZ { class MToplevel; }
namespace CZ::HNClientAPI { class HNClient; }

namespace RT
{

class ViewerWindow;
class Document;

/// The app: its windows, recent files and what opens them.
namespace App
{
    /// Opens @p files in a new window (several: in the same one, like Preview).
    void Open(const std::vector<std::filesystem::path> &files) noexcept;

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

    /// A window was shown, hidden or renamed: the Window menus list them again.
    void WindowsChanged() noexcept;

    /// Every window, to quit (each asks about unsaved changes).
    void QuitAll() noexcept;

    /// Shows the "About Retina" window (the bar's "About" item).
    void About(const std::string &activationToken) noexcept;

    /// Destroys what's left before the app is.
    void Unload() noexcept;

    /// The menu bar's connection (Heaven), shared by every window (nullptr: no menu bar).
    std::shared_ptr<CZ::HNClientAPI::HNClient> Heaven() noexcept;
}

}

#endif
