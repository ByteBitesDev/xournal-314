# Xournal++ Architecture

A map of the codebase for anyone modifying this fork (base: upstream Xournal++ 1.3.8+dev, C++20, GTK3).
User-facing behaviour is described in the official guide: https://xournalpp.github.io/guide/overview/

---

## 1. Big picture

Xournal++ is a single-process GTK3 desktop app written in C++20. Its layers are:

```
 ┌──────────────────────────────────────────────────────────────────────┐
 │ src/exe/Xournalpp.cpp  main() → installCrashHandlers → XournalMain::run│
 └───────────────┬──────────────────────────────────────────────────────┘
                 ▼
 ┌──────────────────────────────────────────────────────────────────────┐
 │ CONTROL (src/core/control)  — the "controller" / application logic     │
 │   Control  (god object: owns everything below)                        │
 │   ├─ ActionDatabase ─ GAction per enum Action (menus/toolbar/shortcuts) │
 │   ├─ ToolHandler     ─ current tool, colour, size, drawing type         │
 │   ├─ UndoRedoHandler ─ stack of UndoAction                             │
 │   ├─ XournalScheduler─ background jobs (render, save, export, preview)  │
 │   ├─ Settings        ─ settings.xml                                     │
 │   ├─ ZoomControl, ScrollHandler, LayerController, SearchControl, …      │
 │   ├─ AudioController, LatexController, GeometryToolController           │
 │   └─ PluginController ─ Lua plugins                                     │
 └───────┬──────────────────────────────────────────┬───────────────────┘
         │ mutates (under Document lock)            │ creates / drives
         ▼                                          ▼
 ┌──────────────────────────────┐       ┌───────────────────────────────┐
 │ MODEL (src/core/model)        │ fires │ GUI (src/core/gui)             │
 │ Document                      │──────▶│ MainWindow (main.glade)        │
 │  └ PageRef = shared_ptr<XojPage>│events│  └ XournalView  (whole doc)   │
 │     └ Layer*                  │       │     └ XojPageView (one page)   │
 │        └ ElementPtr           │       │        └ InputHandler (tool)   │
 │          Stroke/Text/Image/   │       │ Sidebar, toolbars, dialogs     │
 │          TexImage/Link        │       │ inputdevices/ (GDK → tool)     │
 └──────────────────────────────┘       └──────────────┬────────────────┘
                                                        │ draws via
                                                        ▼
                                        ┌───────────────────────────────┐
                                        │ VIEW (src/core/view)  — Cairo  │
                                        │ DocumentView, LayerView,       │
                                        │ StrokeView, TextView, …        │
                                        │ background/*  overlays/*       │
                                        └───────────────────────────────┘
 Support: src/core/pdf (Poppler import, Cairo/QPDF export), src/core/undo,
          src/core/audio (PortAudio + libsndfile), src/util (shared helpers).
```

It is loosely MVC: **model** = plain data plus listener events, **view** = stateless Cairo renderers, **control** = everything else.
`gui/` holds GTK widgets that connect user input to control and to views.

### CMake targets

| Target | Source | Notes |
|---|---|---|
| `xoj::util` (static lib) | `src/util` | No GTK widgets beyond helpers. Strings, paths, colours, streams, RAII wrappers for GLib/GTK. |
| `xournalpp-core` / `xoj::core` (static lib) | `src/core/**` | **`GLOB_RECURSE *.cpp *.h`**: new files are picked up automatically once you re-run CMake configure. |
| `xournalpp` (exe) | `src/exe/Xournalpp.cpp` | Thin `main()`. |
| `xournalpp-wrapper` (exe) | `src/exe/Xournalpp-wrapper.cpp` | Launches the app and shows a crash dialog if it dies. |
| `xournalpp-thumbnailer` | `src/xoj-preview-extractor` | Extracts preview images for file managers. |
| `test-units` | `test/unit_tests/**` | GoogleTest. `EXCLUDE_FROM_ALL`; needs `-DENABLE_GTEST=ON`. |

Optional features are CMake options in the root `CMakeLists.txt`: `ENABLE_AUDIO`, `ENABLE_PLUGINS` (Lua), `ENABLE_QPDF`, `ENABLE_GTK_SOURCEVIEW`, `ENABLE_CPPTRACE`, plus `DEBUG_*` flags such as `DEBUG_INPUT`, `DEBUG_RECOGNIZER`, `DEBUG_SHOW_REPAINT_BOUNDS` and `DEBUG_UNDO_TRACE`. The flags become macros in the generated `config-*.h` headers (templates are in `src/*.h.in`).

---

## 2. Directory guide (`src/core`)

| Dir | Responsibility | Key files |
|---|---|---|
| `control/` | Application logic | `Control.{h,cpp}` (the central object; ~470-line header), `XournalMain.cpp` (GtkApplication startup, CLI args, resource paths), `ToolHandler`, `Tool`, `ToolEnums.h` (`ToolType`, `DrawingType`, `ToolSize`, `EraserType`, capabilities) |
| `control/actions/` | Action system | `ActionDatabase`, `ActionProperties.h` (one template specialization per action: callback, state, accelerators) |
| `control/tools/` | Per-gesture tool logic (`InputHandler` subclasses and selection) | `StrokeHandler`, `BaseShapeHandler` → `RulerHandler`/`RectangleHandler`/`EllipseHandler`/`ArrowHandler`/`CoordinateSystemHandler`, `SplineHandler`, `EraseHandler`, `Selector`, `EditSelection` (move/scale/rotate selection), `TextEditor`, `ImageHandler`, `VerticalToolHandler`, `LaserPointerHandler`, `StrokeStabilizer`, `SnapToGridInputHandler`, `PdfElemSelection` |
| `control/shaperecognizer/` | Converts a hand-drawn stroke into line/rect/circle | `ShapeRecognizer`, `CircleRecognizer`, `Inertia` |
| `control/xojfile/` | **.xopp/.xoj load & save** | `LoadHandler` (+ `XmlParser`, `DocumentBuilderInterface`), `SaveHandler`, `XmlTags.h`, `XmlAttrs.h`, `XojExportHandler` |
| `control/xml/` | Small XML DOM used when writing | `XmlNode`, `XmlPointNode`, `XmlImageNode`, … |
| `control/jobs/` | Background work | `Scheduler`/`XournalScheduler` (priority queue + worker thread), `RenderJob`, `PreviewJob`, `SaveJob`, `AutosaveJob`, `PdfExportJob`, `CustomExportJob`, `ImageExport` |
| `control/settings/` | Persistent prefs | `Settings` (settings.xml), `ButtonConfig` (stylus/mouse buttons), `PageTemplateSettings`, `MetadataManager` (last page/zoom per file), `LatexSettings`, `ViewModes` |
| `control/latex/`, `LatexController` | LaTeX → PDF → `TexImage` | uses `resources/default_template.tex` |
| `control/layer/` | Layer ops | `LayerController` |
| `control/pagetype/` | Background types list | `PageTypeHandler` (reads `pagetemplates.ini`) |
| `control/zoom/` | Zoom state | `ZoomControl` + `ZoomListener` |
| `enums/` | `Action.enum.h` (all ~300 actions) + generated name map | **Regenerate after editing** (see §6) |
| `model/` | Document data | `Document`, `XojPage`, `Layer`, `Element` → `Stroke`, `Text`, `Image`, `TexImage`, `Link`; `PageType`, `BackgroundConfig`, `Point`, `LineStyle`, `Font`, `Snapping`, `Setsquare`/`Compass` (geometry tools), `eraser/` (partial stroke erasing) |
| `undo/` | Undo/redo | `UndoAction` (abstract), ~30 concrete actions, `UndoRedoHandler`, `EmergencySaveRestore` |
| `view/` | Cairo rendering of model objects | `DocumentView` (renders a page), `LayerView`, `ElementView` → `StrokeView`/`TextView`/`ImageView`/`TexImageView`/`LinkView`; `background/*BackgroundView` (ruled, graph, dotted, iso, staves, PDF, image); `overlays/*` (live previews of the active tool, selection, search hits) |
| `gui/` | GTK widgets | `MainWindow`, `XournalView` (scrolling document), `PageView.{h,cpp}` = `XojPageView` (one page: buffer, tool dispatch), `Layout`/`LayoutMapper` (page grid arrangement), `RepaintHandler`, `XournalppCursor`, `FloatingToolbox`, `SearchBar` |
| `gui/inputdevices/` | GDK events → tool events | `InputContext` (entry point), `StylusInputHandler`, `MouseInputHandler`, `TouchInputHandler`, `TouchDrawingInputHandler`, `KeyboardInputHandler`, `PenInputHandler` (shared base), `HandRecognition` (palm rejection), `PositionInputData`, `InputEvents` |
| `gui/toolbarMenubar/` | Toolbars | `ToolMenuHandler` (registry of toolbar item IDs → widgets), `model/ToolbarData` (parses `toolbar.ini`), `ColorPalette` (.gpl palettes) |
| `gui/menus/` | Menu bar & popovers | `menubar/Menubar` (+ dynamic submenus: recent files, plugins, page types) |
| `gui/sidebar/` | Left panel | `indextree/` (PDF outline), `previews/page`, `previews/layer` |
| `gui/dialog/` | All dialogs | `SettingsDialog` (the Preferences window), `ExportDialog`, `FormatDialog`, `PageTemplateDialog`, `LatexSettingsPanel`, `toolbarCustomize/`, `backgroundSelect/` |
| `pdf/` | PDF abstraction | `base/XojPdfDocument`/`XojPdfPage` (interface), `popplerapi/` (Poppler-glib impl), `base/XojCairoPdfExport`, `QPdfExport`, `HybridPdfExport` |
| `plugin/` | Lua plugin host | `PluginController`, `Plugin`, **`luapi_application.h`** (the entire `app.*` Lua API, ~4300 lines), `ActionBackwardCompatibilityLayer` (old `ACTION_*` names → `Action`) |
| `control/video/` (fork) | Videos on pages | `VideoEngine` (GStreamer: `extractFrame` for posters, `Player` = playbin + appsink → cairo frames), `VideoPlaybackHandler` (in-place playback + control bar; view in `view/overlays/VideoPlaybackView`) |
| `model/MediaRenderer` (fork) | Markdown videos | Posters of `![](clip.mp4)` embeds and rendered ` ```manim ` scenes (worker threads + caches, like `MathRenderer`) |
| `audio/` | Record/playback | `AudioRecorder`, `AudioPlayer`, PortAudio producer/consumer, Vorbis via libsndfile |

Non-source directories:

| Dir | What |
|---|---|
| `ui/` | GtkBuilder `.glade` files (`main.glade`, `settings.glade`, …), `mainmenubar.xml` (menu model, references `win.<action-name>`), `xournalpp.css`, icon themes (`iconsColor-*`, `iconsLucide-*`) |
| `resources-templates/` | `toolbar.ini.in` (default toolbar layouts), `pagetemplates.ini.in` (background types), desktop metadata. CMake configures them into the build/install dir. |
| `resources/` | LaTeX templates |
| `plugins/` | Bundled Lua plugins plus `luapi_application.def.lua` (API stubs for the Lua language server) |
| `palettes/` | Default `.gpl` colour palette |
| `po/` | Translations (gettext). Wrap user-visible strings in `_("...")` |
| `test/` | `unit_tests/{control,model,util}`, `gtk_tests`, `benchmarks`, `files/` (sample docs) |
| `readme/` | Build guides: `Compile.md`, `WindowsBuild.md`, `LinuxBuild.md`, `MacBuild.md` |
| `development/documentation/` | Deep dives on the eraser (padded box) and setsquare maths |

---

## 3. The document model

```
Document  (owns std::vector<PageRef>, XojPdfDocument pdfDocument, filepath, std::shared_mutex documentLock)
 └─ XojPage : PageHandler  (width, height, PageType bgType, BackgroundImage, pdfBackgroundPage, selected layer)
     └─ Layer*  (name, visibility)               ← layer 0 is the background; real layers start at 1
         └─ std::vector<ElementPtr>  (unique_ptr<Element>; z-order = vector order)
              Element : Serializable  — origin, bounding box (snapped/unsnapped), colour,
                                        move/scale/rotate/clone/distanceTo/isInSelection
              ├─ Stroke     (points with optional pressure, ToolType pen/highlighter/eraser, width,
              │              LineStyle, fill, cap style, optional audio timestamp)
              ├─ Text       (string, XojFont, alignment, optional audio)
              ├─ Image      (raw bytes, original format preserved)
              ├─ TexImage   (rendered LaTeX PDF/PNG + source text)
              └─ Link       (text + URL)
```

* **Threading.** Background jobs (rendering, saving) read the document from other threads. Take `doc->lock()` for writes and `doc->lock_shared()` for reads. `Control` and tool handlers do this already, so follow the existing pattern.
* **Change notification.** `XojPage` inherits `PageHandler`. After you mutate a page, call `page->fireElementChanged(e)`, `fireRectChanged`, `fireRangeChanged`, or `firePageChanged()`. `XojPageView` is a `PageListener`: it rerenders the affected area. Document-level events (`pageInserted`, `pageDeleted`, `pageSelected`, …) go through `DocumentHandler` → `DocumentListener`, which `XournalView`, the sidebar and `Control` implement.
* **Coordinates** are in PDF points (1/72 inch) in page space. Zoom is applied only in the GUI or view layer: `XojPageView` divides event positions by `zoom`.

---

## 4. Key runtime flows

### 4.1 Startup
`main()` → `XournalMain::run()` creates a `GtkApplication` (`com.github.xournalpp.xournalpp`), parses CLI options (headless export with `--create-pdf`, `--export-*`), locates resources through `GladeSearchpath` (`ui/`, `toolbar.ini`, CSS), builds `Control` and `MainWindow` (`ui/main.glade`), creates the `ActionDatabase`, loads `Settings`, toolbars and plugins, then opens files from argv.

### 4.2 Pen stroke: input → model → screen
```
GDK event on XournalWidget
  → InputContext::handle(GdkEvent*)               gui/inputdevices/InputContext.cpp
      picks handler by device class (Settings: pen / eraser / mouse / touch…)
  → StylusInputHandler / MouseInputHandler / …   (PenInputHandler base: button→tool mapping,
      pressure mode, HandRecognition palm-rejection)
  → XojPageView::onButtonPressEvent(PositionInputData)   gui/PageView.cpp:227
      switch on ToolHandler::getToolType()/getDrawingType():
        pen/highlighter → StrokeHandler | RulerHandler | RectangleHandler | EllipseHandler
                          | ArrowHandler | CoordinateSystemHandler | SplineHandler
        eraser          → EraseHandler
        select tools    → Selector → EditSelection
        text            → TextEditor;  image → ImageHandler;  vertical space → VerticalToolHandler …
      inputHandler->createView() → an OverlayView that draws the in-progress stroke
  → motion events → StrokeHandler::onMotionNotifyEvent (StrokeStabilizer, snapping)
  → release → StrokeHandler::onButtonReleaseEvent:
        optional ShapeRecognizer (RecognizerUndoAction)
        undo->addUndoAction(make_unique<InsertUndoAction>(page, layer, stroke))
        doc->lock(); layer->addElement(std::move(stroke)); doc->unlock();
        page->fireElementChanged(ptr)
  → XojPageView rerenders the region into its buffer → RepaintHandler → GTK redraw
```

### 4.3 Rendering
`XojPageView` keeps an off-screen Cairo **buffer** of the page at the current zoom. Full rerenders run as a `RenderJob` on the `XournalScheduler` (priority `JOB_PRIORITY_URGENT` for visible pages). `RenderJob` uses `xoj::view::DocumentView` / `BackgroundView` to paint the background (including the PDF via `PdfCache`) and then every `LayerView` → `ElementView`. Live tool feedback (`overlays/`) is drawn above the buffer by `XojPageView::paintPage`. Sidebar thumbnails use `PreviewJob`.

### 4.4 Actions (menu, toolbar, shortcut, plugin)
1. `enums/Action.enum.h` lists every `Action`. `generated/Action.NameMap.generated.h` maps each to a kebab-case name (`NEW_FILE` → `"new-file"`).
2. `control/actions/ActionProperties.h` has a specialization `ActionProperties<Action::X>` with a static `callback`. It may also have `state_type` (for stateful toggles and radios), `parameter_type`, `initialState`, `initiallyEnabled`, `accelerators[]`, and `app_namespace`.
3. `ActionDatabase` creates a `GSimpleAction` per action in the `win.` (or `app.`) namespace and wires the callback and accelerators.
4. Consumers reference the action by name: `ui/mainmenubar.xml` uses `win.new-file`, toolbar items in `ToolMenuHandler::initToolItems()` use `Action::SAVE`, and Lua uses `app.activateAction("new-file")` (or the legacy `uiAction{action="ACTION_NEW"}` via `ActionBackwardCompatibilityLayer`).
5. Code that changes state calls `actionDB->setActionState(...)` (no callback) or `fireChangeActionState(...)` (triggers the callback).

### 4.5 Undo/redo
Each mutation creates an `UndoAction` subclass with `undo(Control*)`, `redo(Control*)`, `getText()` and `getPages()`, and pushes it with `control->getUndoRedoHandler()->addUndoAction(...)`. Grouped operations use `GroupUndoAction`. Elements removed from a layer are owned by the undo action until it is destroyed. The CMake option `DEBUG_UNDO_TRACE` dumps the stack.

### 4.6 Load / save
* **.xopp** is gzip-compressed XML (`FILE_FORMAT_VERSION` = 5, set in the root `CMakeLists.txt`). A zip-container variant with attachments is also readable. **.xoj** is the legacy Xournal format (read-only compatible). **.xopt** is a page template.
* `<xournal> → <title>, <preview>, <page width height> → <background type=solid|pixmap|pdf …/>, <layer name> → <stroke tool color width[ pressures] …>x y x y…</stroke>, <text>, <image>, <teximage>, <link>`; audio is attached through `<audio>` and timestamps. Tags are in `control/xojfile/XmlTags.h`, attributes in `XmlAttrs.h`.
* Load: `LoadHandler` + `XmlParser` stream the file and build the `Document` through `DocumentBuilderInterface`. A missing PDF background triggers `Control::promptMissingPdf`.
* Save: `SaveJob` (background) → `SaveHandler` builds an `XmlNode` tree → `GzOutputStream`. `AutosaveJob` writes `.name.autosave.xopp`.
* Export: `ExportHelper` / `PdfExportJob` / `CustomExportJob` → `pdf/base/XojPdfExportFactory` (Cairo, or QPDF hybrid that preserves the original PDF pages) or `ImageExport` (PNG/SVG).

### 4.7 Settings
`Settings` is a flat class: member, default in `loadDefault()`, parse branch in `parseItem()`, write in `save()` (`SAVE_BOOL_PROP` etc.), getter/setter. Stored in `settings.xml` in the config dir (`%LOCALAPPDATA%\xournalpp` on Windows, `~/.config/xournalpp` on Linux). The Preferences UI is `ui/settings.glade` + `gui/dialog/SettingsDialog.cpp` (`load()` fills widgets, `save()` reads them back).

### 4.8 Plugins (Lua 5.3+)
`PluginController` scans the bundled `plugins/` folder and `<config>/plugins/`. Each plugin folder holds `plugin.ini` (`[about]`, `[default] enabled=`, `[plugin] mainfile=`) and a Lua file whose `initUi()` calls `app.registerUi{menu=, callback=, accelerator=, toolbarId=, iconName=}`. The C++ side of `app.*` is the `luaL_Reg applib[]` table at the bottom of `src/core/plugin/luapi_application.h`. Functions include `activateAction`, `changeActionState`, `getDocumentStructure`, `addStrokes`, `getStrokes`, `addImages`, `addTexts`, `export`, `setPageSize`, `changeCurrentPageBackground`, `openDialog`, `getToolInfo`, `refreshPage`, and more. Lua stubs and docs are in `plugins/luapi_application.def.lua`. Activation changes need a restart. **Writing a plugin is the cheapest way to add behaviour without recompiling.**

---

## 5. Where to change things (recipes)

| Goal | Touch |
|---|---|
| New menu/toolbar/shortcut command | `enums/Action.enum.h` (+ regenerate name map) → `ActionProperties<Action::X>` in `control/actions/ActionProperties.h` → implement the method on `Control` (or the relevant controller) → menu entry in `ui/mainmenubar.xml` (`win.x`) and/or toolbar item in `ToolMenuHandler::initToolItems()` (+ add the ID to `resources-templates/toolbar.ini.in` to show it by default). Add a mapping in `ActionBackwardCompatibilityLayer` only if legacy Lua names matter. |
| Change a default keyboard shortcut | `accelerators[]` in `ActionProperties.h` and/or `accel` in `ui/mainmenubar.xml`. A Lua plugin `accelerator=` also works without a rebuild. |
| New preference | `control/settings/Settings.{h,cpp}` (member, default, parse, save, get/set) → widget in `ui/settings.glade` → `SettingsDialog::load()/save()` |
| New drawing tool / shape | `ToolEnums.h` (`ToolType` or `DrawingType`, plus string conversion in `ToolEnums.cpp`) → tool defaults in `ToolHandler` → `InputHandler` subclass in `control/tools/` (shapes: derive `BaseShapeHandler`, implement `createShape`) → dispatch in `XojPageView::onButtonPressEvent` (`gui/PageView.cpp`) → overlay view in `view/overlays/` if needed → action and toolbar entry |
| Stroke smoothing / pressure feel | `control/tools/StrokeStabilizer.*`, `StrokeHandler.cpp`, `gui/inputdevices/PenInputHandler.cpp` (pressure inference), `Settings` stabilizer fields |
| Palm rejection / touch behaviour | `gui/inputdevices/HandRecognition.*`, `TouchInputHandler`, `TouchDrawingInputHandler`, `InputContext` |
| Stroke appearance | `view/StrokeView.cpp`, `view/StrokeViewHelper.*`, `model/LineStyle`, `model/StrokeStyle` |
| New page background pattern | `model/PageType`, `view/background/` (new `*BackgroundView`, register in `BackgroundView.cpp`), `resources-templates/pagetemplates.ini.in`, `control/pagetype/PageTypeHandler` |
| New element type | `model/Element.h` (`ElementType`) + model class → `view/` ElementView → save in `SaveHandler`, load in `LoadHandler`/`XmlTags` → selection, clipboard and serialization (`Serializable`), undo |
| File format changes | `control/xojfile/*`. Bump `DEV_FILE_FORMAT_VERSION` only if older versions can't read the result. |
| Export behaviour | `control/ExportHelper`, `control/jobs/*Export*`, `pdf/base/*Export*` |
| UI layout / look | `ui/*.glade` (edit with Glade or by hand), `ui/xournalpp.css`, icons in `ui/icons*` |
| Shape recognition thresholds | `control/shaperecognizer/ShapeRecognizerConfig.h` |
| Expose new data to plugins | Add `static int applib_foo(lua_State*)` + `{"foo", applib_foo}` entry in `plugin/luapi_application.h`, document in `plugins/luapi_application.def.lua` |
| New tool for Claude (MCP) | Handler `handlers.<method>` in `plugins/ClaudeBridge/main.lua` (no rebuild, re-run `install`) + tool schema in `mcp/xournalpp/server.mjs` (`tools` array). If `app.*` lacks the capability, expose it first (row above). |

---

## 6. Gotchas

* **The Action name map is generated.** After editing `enums/Action.enum.h`, run `php generateConvert.php` inside `src/core/enums/`. The header comment says `generateConvertNEW.php`, but that file doesn't exist. Otherwise the action name table and the enum fall out of sync.
* **New `.cpp`/`.h` files** are globbed. Re-run CMake configure so the build sees them.
* **Glade/UI files are loaded at runtime**, not compiled in (except the crash dialog). `findResourcePath()` in `XournalMain.cpp` searches up to 3 parents of the executable for `ui/…` or `share/xournalpp/ui/…`. Edits to `ui/`, `resources/`, `plugins/` or `*.ini.in` therefore only take effect after `cmake --build . --target install`; running the bare build-tree exe usually fails to find resources. Run `build/install/bin/xournalpp`.
* **GTK3 now, GTK4 migration in progress.** You'll see `gtk4_helper.h`, `gdk4_helper.h` and `Todo(gtk4)` comments. Use those helpers instead of raw GTK3-only calls where one exists.
* **GLib memory.** Use the RAII wrappers in `src/util/include/util/raii/` (`GObjectSPtr`, `CStringWrapper`, …) and `util/glib_casts.h` instead of manual `g_object_unref` / `g_free`.
* **UI-thread only.** GTK calls must run on the main thread. From jobs, use `Util::execInUiThread(...)`.
* **Layer index 0** in `Layer::Index` APIs means "background". Visible layers start at 1.
* **`PageView.cpp` is the class `XojPageView`.** The file name and class name differ.
* **Translations.** User-visible strings use `_("…")` (`util/i18n.h`). `FS(_F("…{1}") % x)` is the formatting idiom.
* **clang-format is enforced by CI** (`.clang-format`; 120 columns, 4-space indent). Run it on changed files.
