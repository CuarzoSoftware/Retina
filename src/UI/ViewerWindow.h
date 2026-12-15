#ifndef RT_VIEWERWINDOW_H
#define RT_VIEWERWINDOW_H

#include <App.h>
#include <UI/Widgets.h>
#include <Core/Document.h>
#include <UI/DocumentView.h>
#include <CZ/Marco/Roles/MToplevel.h>
#include <CZ/Marco/Roles/MDialog.h>
#include <CZ/Marco/Roles/MMenu.h>
#include <CZ/Marco/Roles/MPopover.h>
#include <CZ/Marco/Nodes/MSidebar.h>
#include <CZ/Marco/MFileChooser.h>
#include <CZ/AK/Nodes/AKContainer.h>
#include <CZ/AK/Nodes/AKListView.h>
#include <CZ/AK/Nodes/AKSearchField.h>
#include <CZ/AK/Nodes/AKSolidColor.h>
#include <CZ/AK/Nodes/AKText.h>
#include <CZ/AK/Nodes/AKTextInput.h>
#include <CZ/AK/Nodes/AKToolbarButton.h>
#include <CZ/AK/Nodes/AKWindowButtonGroup.h>
#include <CZ/AK/Effects/AKEdgeShadow.h>
#include <CZ/Heaven/Heaven.h>
#include <CZ/Core/CZTimer.h>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace RT
{

class AdjustColorWindow;
class InspectorWindow;

/**
 * @brief A window of documents (pictures or PDFs), like Preview's.
 *
 * At the left, a sidebar (View > Sidebar): the pages of every document as thumbnails, a PDF's
 * table of contents, or its highlights and notes. At the right the toolbar (the sidebar's menu,
 * the title, Info, Zoom, Highlight, Rotate, Markup, Search), the markup toolbar (Show Markup
 * Toolbar) and the document (DocumentView).
 *
 * Its commands are in the menu bar (Heaven) while it's the active window, with Preview's menus
 * (File, Edit, View, Go, Tools) and shortcuts (⌘ as ⌃, ⌃⌘ as ⌃⌥).
 */
class ViewerWindow final : public CZ::MToplevel
{
public:
    ViewerWindow() noexcept;
    ~ViewerWindow() noexcept;

    /// Opens @p files in it (asking for passwords, telling what couldn't be opened).
    void openFiles(const std::vector<std::filesystem::path> &files) noexcept;
    void addDocument(std::unique_ptr<Document> doc) noexcept;

    size_t documentCount() const noexcept { return m_docs.size(); }
    Document *document() const noexcept { return m_current < m_docs.size() ? m_docs[m_current].get() : nullptr; }

    /// Asks to save changes, then closes (@p then: after it closed).
    void close(std::function<void()> then = {}) noexcept;

    /// Runs a command by its id (for tests: RETINA_COMMANDS).
    void command(const std::string &id) noexcept;

    /// What the Window menu lists it as (its document's name).
    const std::string &windowName() const noexcept { return title.text(); }

    /// Lists the windows at the end of its Window menu (see App::WindowsChanged()).
    void fillWindowMenu() noexcept;

    /// Before it's mapped: the size and state a PDF's window was left with (App::LastWindow()).
    void restoreWindowState(const App::WindowState &state) noexcept;

protected:
    void keyboardKeyEvent(const CZ::CZKeyboardKeyEvent &e) override;
    void pointerButtonEvent(const CZ::CZPointerButtonEvent &e) override;
    void layoutEvent(const CZ::CZLayoutEvent &e) override;

private:
    /// Remembers its size and state for the PDF shown (App::SetLastWindow()).
    void rememberWindowState() noexcept;
    SkISize m_normalSize { 900, 680 }; // Its size when last neither maximized nor full screen
    SkISize m_enlargedSize {};          // Its size maximized or full screen
    bool m_wasEnlarged { false };       // Maximized or full screen, at the last states change
    bool m_restoringNormalSize { false }; // Back from enlarged: its normal size, until resized

    struct Command
    {
        std::string title, shortcut;  ///< As the menu bar shows them ("⌃⇧S")
        uint32_t key { 0 };           ///< From the shortcut
        bool ctrl {}, shift {}, alt {};
        std::function<void()> run;
        std::function<bool()> enabled; ///< Empty: always
        std::function<bool()> checked; ///< Set: a toggle in the menu bar
    };

    /* Building */

    void buildToolbar() noexcept;
    void setHelpTags() noexcept; // The controls' tooltips
    void buildMarkupBar() noexcept;
    void buildSidebar() noexcept;
    void addCommands() noexcept;
    void add(const std::string &id, const std::string &title, const std::string &shortcut, std::function<void()> run,
             std::function<bool()> enabled = {}, std::function<bool()> checked = {}) noexcept;
    void buildMenuBar() noexcept;
    void fillRecentMenu() noexcept;

    /* State shown */

    void scheduleUpdate() noexcept;
    void update() noexcept;
    void updateTitle() noexcept;
    void updateToolbars() noexcept;
    void updateMenuBar() noexcept;
    void updateSidebar() noexcept;

    /* Documents */

    /// @p page: none, where it was last left (a PDF's, see App::LastPage()).
    void selectDocument(size_t index, std::optional<size_t> page = std::nullopt) noexcept;
    /// Scrolls the sidebar to the current page's thumbnail, when it changed.
    void revealThumbnail() noexcept;
    std::optional<std::pair<size_t, size_t>> m_revealedThumb; // Document and page last revealed
    void openNext() noexcept;               // Of m_pending
    void askPassword(const std::filesystem::path &path, bool wrong) noexcept;
    void removeDocument(size_t index) noexcept;
    bool modifiedAny() const noexcept;
    void save(std::function<void(bool saved)> then = {}) noexcept;
    void saveAs(bool duplicate) noexcept;
    void exportDialog(bool pdf) noexcept;
    void exportTo(Format format, float quality) noexcept;
    void confirmClose(size_t index, std::function<void()> then) noexcept;

    /* Edit */

    void copy() noexcept;
    void paste() noexcept;
    void cut() noexcept;

    /// Deletes the selected marks (or pixels); with the marks' list shown, the mark next to them
    /// is selected then (to go on deleting, or reviewing).
    void deleteSelection() noexcept;

    /// Selects the mark of row @p index: alone, toggled (Ctrl) or the rows from the last one
    /// clicked (Shift).
    void selectRow(size_t index) noexcept;
    void crop() noexcept;

    /* View */

    enum class SidebarMode { Hidden, Thumbnails, Contents, Notes };
    void setSidebarMode(SidebarMode mode) noexcept;
    void setMarkupShown(bool shown) noexcept;
    void setSlideshow(bool on) noexcept;
    void focusSearch() noexcept;
    void goToPageDialog() noexcept;
    void nextPage(bool forward) noexcept;

    /* Tools */

    void setTool(Tool tool) noexcept;
    void showShapesMenu(const CZ::CZInputEvent *grab) noexcept;
    void showSidebarMenu(const CZ::CZInputEvent *grab) noexcept;
    void showHighlightMenu(const CZ::CZInputEvent *grab) noexcept;
    void showColorPopover(CZ::AKNode &anchor, bool fill, const CZ::CZInputEvent *grab) noexcept;
    void showStylePopover(CZ::AKNode &anchor, bool text, const CZ::CZInputEvent *grab) noexcept;
    void adjustSize() noexcept;
    void showAdjustColor() noexcept;
    void showInspector() noexcept;
    void editText(size_t annotation) noexcept;
    void finishTextEdit(bool keep) noexcept;

    /* Dialogs */

    void alert(const std::string &title, const std::string &message, std::function<void()> then = {}) noexcept;
    void dialog(std::unique_ptr<CZ::MDialog> dialog) noexcept;
    void later(std::function<void()> fn) noexcept;

    std::vector<std::unique_ptr<Document>> m_docs;
    size_t m_current { 0 };

    // Files to open: one at a time (one may ask for a password)
    std::vector<std::filesystem::path> m_pending;
    std::vector<std::string> m_failed;

    /* Layout */

    CZ::MSidebar sidebar { this };
    CZ::AKListView thumbs { &sidebar.content };   // ThumbCell
    CZ::AKListView rows { &sidebar.content };     // TextRow (Contents, Notes)
    CZ::AKText sidebarEmpty { "", &sidebar.content };

    struct Item { size_t doc, page; };
    std::vector<Item> m_thumbItems;
    struct Row { std::string text, detail; int level; size_t doc, page; std::optional<size_t> annotation; std::string icon {}; };
    std::vector<Row> m_rows;
    std::optional<size_t> m_rowAnchor; // The mark Shift selects rows from

    CZ::AKSolidColor main { CZ::AKTheme::WindowBackground, this };
    CZ::AKContainer toolbar { YGFlexDirectionRow, false, &main };
    CZ::AKContainer windowButtonsBox { YGFlexDirectionRow, false, &toolbar }; // Shown with the sidebar hidden (Marco shows every group)
    CZ::AKWindowButtonGroup windowButtons { &windowButtonsBox };
    CZ::AKToolbarButton sidebarButton { "view_sidebar", &toolbar };
    CZ::AKContainer titleBox { YGFlexDirectionColumn, false, &toolbar };
    CZ::AKText title { "", &titleBox };
    CZ::AKText subtitle { "", &titleBox };
    CZ::AKContainer toolbarSpacer { YGFlexDirectionRow, false, &toolbar };
    CZ::AKToolbarButton infoButton { "info", &toolbar };
    CZ::AKToolbarButton zoomOutButton { "zoom_out", &toolbar };
    CZ::AKToolbarButton zoomInButton { "zoom_in", &toolbar };
    CZ::AKToolbarButton highlightButton { "border_color", &toolbar };
    CZ::AKToolbarButton rotateButton { "rotate_left", &toolbar };
    CZ::AKToolbarButton markupButton { "draw", &toolbar };
    CZ::AKSearchField searchField { "Search", &toolbar };

    CZ::AKContainer markupBar { YGFlexDirectionRow, false, &main };
    CZ::AKToolbarButton textSelectButton { "text_fields", &markupBar };
    CZ::AKToolbarButton selectButton { "highlight_alt", &markupBar };
    CZ::AKToolbarButton sketchButton { "gesture", &markupBar };
    CZ::AKToolbarButton shapesButton { "interests", &markupBar };
    CZ::AKToolbarButton textButton { "title", &markupBar };
    CZ::AKToolbarButton noteButton { "sticky_note_2", &markupBar };
    CZ::AKSolidColor markupSeparator1 { CZ::AKTheme::Separator, &markupBar };
    CZ::AKToolbarButton adjustColorButton { "tune", &markupBar };
    CZ::AKToolbarButton adjustSizeButton { "photo_size_select_large", &markupBar };
    CZ::AKSolidColor markupSeparator2 { CZ::AKTheme::Separator, &markupBar };
    CZ::AKToolbarButton shapeStyleButton { "line_weight", &markupBar };
    CZ::AKToolbarButton borderColorButton { "crop_square", &markupBar };
    CZ::AKToolbarButton fillColorButton { "format_color_fill", &markupBar };
    CZ::AKToolbarButton textStyleButton { "format_size", &markupBar };
    CZ::AKSolidColor markupSeparator3 { CZ::AKTheme::Separator, &markupBar };
    CZ::AKToolbarButton rotateRightButton { "rotate_right", &markupBar };
    CZ::AKToolbarButton cropButton { "crop", &markupBar };
    CZ::AKSolidColor toolbarLine { CZ::AKTheme::Separator, &main };

    CZ::AKContainer viewArea { YGFlexDirectionColumn, true, &main };
    DocumentView view { &viewArea };
    CZ::AKTextInput textEditor { "Text", &viewArea }; // Under a note being edited
    TextBoxEditor textBoxEditor { &viewArea };            // Over a text box being edited, in place
    CZ::AKContainer toolbarShadowArea { YGFlexDirectionColumn, false, &viewArea }; // Its top edge, over the document (added last)
    CZ::AKEdgeShadow toolbarShadow { CZ::CZEdgeBottom, &toolbarShadowArea }; // Under the toolbars (like cz-desk's windows)
    CZ::AKEdgeShadow sidebarShadow { CZ::CZEdgeLeft, &main }; // Over the sidebar's trailing edge (like cz-desk's windows)
    std::optional<size_t> m_editing;
    bool m_editingInPlace { false }; // A text box (textBoxEditor), not a note (textEditor)
    CZ::AKNode &activeTextEditor() noexcept { return m_editingInPlace ? static_cast<CZ::AKNode&>(textBoxEditor) : textEditor; }

    SidebarMode m_sidebarMode { SidebarMode::Thumbnails };
    SidebarMode m_sidebarBeforeSlideshow { SidebarMode::Thumbnails };
    bool m_ctrl { false }, m_shift { false }, m_alt { false }; // Held (see keyboardKeyEvent())
    bool m_markupShown { false }, m_slideshow { false }, m_closing { false }, m_userSidebar { false };
    Tool m_lastShape { Tool::Rectangle };

    /* Commands and menus */

    std::map<std::string, Command> m_commands;
    std::vector<std::string> m_commandOrder;
    std::shared_ptr<CZ::HNClientAPI::HNTopbar> m_topbar;
    std::vector<std::shared_ptr<CZ::HNClientAPI::HNObject>> m_menuObjects;
    std::vector<std::pair<std::string, std::shared_ptr<CZ::HNClientAPI::HNAction>>> m_menuActions;
    std::vector<std::pair<std::string, std::shared_ptr<CZ::HNClientAPI::HNToggle>>> m_menuToggles;
    std::shared_ptr<CZ::HNClientAPI::HNMenu> m_recentMenu;
    std::vector<std::shared_ptr<CZ::HNClientAPI::HNObject>> m_recentItems;
    std::shared_ptr<CZ::HNClientAPI::HNMenu> m_windowMenu;
    std::vector<std::shared_ptr<CZ::HNClientAPI::HNObject>> m_windowItems;

    /* Surfaces */

    CZ::MMenu m_menu;
    std::unique_ptr<CZ::MPopover> m_popover;
    std::vector<std::unique_ptr<CZ::AKNode>> m_popoverNodes;
    std::unique_ptr<CZ::MDialog> m_dialog;
    std::vector<std::unique_ptr<CZ::AKNode>> m_dialogNodes;
    std::unique_ptr<AdjustColorWindow> m_adjustColor;
    std::unique_ptr<InspectorWindow> m_inspector;
    CZ::MFileChooser m_chooser;

    CZ::CZTimer m_updateTimer, m_laterTimer;
    std::vector<std::function<void()>> m_later;
    std::vector<CZ::CZListener*> m_docListeners;
};

}

#endif
