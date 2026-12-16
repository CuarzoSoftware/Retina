# Retina

An image and PDF viewer and editor for the [Cuarzo](https://github.com/CuarzoSoftware/Cuarzo)
desktop, modeled after macOS Preview. Made with Kay and Marco.

## What it does

- **Opens** pictures (PNG, JPEG, WebP, BMP, ICO, WBMP, SVG) and PDF documents (also locked ones).
  Several files open in the same window, one after the other in the sidebar.
- **Sidebar**: thumbnails of every page and picture, a PDF's table of contents, or its highlights
  and notes.
- **View**: zoom (toolbar, Ctrl + wheel, pinch), Actual Size, Zoom to Fit, Zoom to Selection,
  Continuous Scroll or Single Page, Slideshow, Full Screen.
- **PDFs**: text selection and copying, search, highlights (five colors), notes, Go to Page.
- **Markup** (Show Markup Toolbar): rectangular selection, sketch, lines, arrows, rectangles, ovals,
  text boxes, notes; line width, border and fill colors, text size. Marks can be selected, moved,
  resized, restyled and deleted.
- **Pictures**: crop, rotate, flip, Adjust Color (exposure, contrast, highlights, shadows,
  saturation, temperature, tint, sepia, sharpness), Adjust Size, copy (all or the selected area),
  paste, New from Clipboard.
- **Saving**: everything can be undone. Save writes the file back (a PDF keeps its marks as PDF
  annotations); Save As, Duplicate, Export (PNG, JPEG, WebP, PDF, with quality) and Export as PDF.
- The Inspector shows the file's details (a PDF's title, author, producer...).

Its menus (File, Edit, View, Go, Tools, Window, Help) are in the global menu bar (Heaven), with Preview's
shortcuts (⌘ is Ctrl, ⌃⌘ is Ctrl + Alt).

## Building

Retina is built with the Cuarzo tree (`subprojects/cz-retina`, option `with_retina`). PDF support
needs `poppler-glib` and `cairo` (option `pdf`: `auto` by default).

```bash
$ cz-retina picture.png document.pdf
```

Without files it asks for them (the FileChooser portal). If Retina is already running, that instance
opens them in a new window, or just comes forward.

For tests, `RETINA_COMMANDS="zoom-in,markup"` runs commands (by id, see `ViewerWindow::addCommands()`)
on the first window, a second apart.
