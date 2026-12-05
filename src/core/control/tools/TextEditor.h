/*
 * Xournal++
 *
 * Text editor gui (for Text Tool)
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <optional>     // for optional
#include <string>       // for string
#include <string_view>  // for string_view
#include <functional>   // for function
#include <utility>      // for pair

#include <gdk/gdk.h>      // for GdkEventKey
#include <glib.h>         // for gint, gboolean, gchar
#include <gtk/gtk.h>      // for GtkIMContext, GtkTextIter, GtkWidget
#include <pango/pango.h>  // for PangoAttrList, PangoLayout

#include "model/Font.h"  // for XojFont
#include "model/OverlayBase.h"
#include "model/PageRef.h"  // for PageRef
#include "model/Text.h"
#include "util/Color.h"     // for Color
#include "util/Range.h"
#include "util/raii/CStringWrapper.h"
#include "util/raii/GObjectSPtr.h"
#include "util/raii/GSourceURef.h"
#include "util/raii/PangoSPtr.h"

class XojFont;
class Control;
class TextEditorCallbacks;
struct KeyEvent;
class FlyingClickableIcon;
class TextFormatBar;
class TextAlignment;

namespace xoj::util {
template <class T>
class DispatchPool;
template <class T>
struct Point;
};

namespace xoj::view {
class TextEditionView;
};

class TextEditor: public OverlayBase {
public:
    TextEditor(Control* control, const PageRef& page, GtkWidget* xournalWidget, double x, double y);
    virtual ~TextEditor();

    /** Represents the different kinds of text selection */
    enum class SelectType { WORD, PARAGRAPH, ALL };

    bool onKeyPressEvent(const KeyEvent& event);
    bool onKeyReleaseEvent(const KeyEvent& event);
    void mousePressed(double x, double y);  ///< Coordinates are in Page coordinates
    void mouseMoved(double x, double y);    ///< Coordinates are in Page coordinates
    void mouseReleased();

    bool isEventInEditor(double x, double y) const;  ///< Coordinates are in Page coordinates

    /**
     * Affinity-style sizing by dragging (Ctrl+drag with the text tool).
     * NEW_TEXT: the vertical extent of the drag sets the height of the (new) text box, i.e. its font size.
     * RESCALE: the bottom edge of the existing text box follows the pointer; the top-left corner stays fixed.
     * Coordinates are in Page coordinates. Motions smaller than minMove (in page units) are ignored.
     */
    enum class ScaleDragMode { NEW_TEXT, RESCALE };
    void beginScaleDrag(double x, double y, ScaleDragMode mode, double minMove);
    void updateScaleDrag(double x, double y);
    /// Ends the drag. Returns the new font if the size was changed by the drag.
    std::optional<XojFont> endScaleDrag();
    bool isScaleDragging() const;

    /**
     * @brief Returns a pointer to the edited Text element.
     * Warning: The content of the Text element does not need to be up to date with the buffer's content
     * Use `updateTextElementContent` to sync them
     */
    Text* getTextElement() const;

    bool bufferEmpty() const;

    void setFont(XojFont font);
    /// Re-renders the Markdown of the edited text (e.g. after the Markdown settings changed or formulas were compiled)
    void relayoutMarkdown();
    void setColor(Color color);
    void setAlignment(TextAlignment al);
    void setJustify(bool justify);

    PangoLayout* getUpToDateLayout() const;

    const std::shared_ptr<xoj::util::DispatchPool<xoj::view::TextEditionView>>& getViewPool() const;

    Color getSelectionColor() const;

    const Range& getCursorBox() const;
    inline const Range& getContentBoundingBox() const { return previousBoundingBox; }
    inline const Text::Boxes& getBoxes() const { return boxes; }
    inline double getCurrentWrapWidth() const { return currentWrapWidth; }

    bool isCursorVisible() const;

    void deleteFromCursor(GtkDeleteType type, int count);
    void copyToClipboard() const;
    void cutToClipboard();
    void pasteFromClipboard();
    void selectAtCursor(TextEditor::SelectType ty);

    void onViewCreation() const;  ///< Call upon creation of a view

    /// Markdown rendering information of the current layout (for drawing the decorations)
    inline const xoj::markdown::Rendered& getMarkdown() const { return markdown; }

private:
    void toggleOverwrite();
    void toggleBoldFace();
    /// Runs the Markdown action bound to the key in the Markdown settings, if any
    bool processMarkdownShortcut(const KeyEvent& event);
    void runMarkdownAction(const std::string& id);
    void markdownLink();       ///< Turns the selection into [selection](https://)
    void markdownCodeBlock();  ///< Wraps the selection in a fenced code block of the default language
    /// Applies `fn` to the lines of the cursor / selection (the indentation is kept and not passed to fn)
    void editLines(const std::function<std::string(std::string_view)>& fn);
    void chooseCodeLanguage();  ///< Language picker for the code block of the cursor
    /**
     * Inserts prefix before and suffix after the selection (or at the cursor) and selects the wrapped text.
     * @return The character offsets of the wrapped text after the insertion
     */
    std::pair<int, int> wrapSelection(std::string_view prefix, std::string_view suffix);
    void increaseFontSize();
    void decreaseFontSize();
    void moveCursor(GtkMovementStep step, int count, bool extendSelection);
    void backspace();
    void linebreak();
    void tabulation();

    void afterFontChange();
    void replaceBufferContent(const std::string& text);

    void finalizeEdition();
    void initializeEditionAt(double x, double y);

private:
    /**
     * @brief Add the text to the provided Pango layout.
     * The added text contains both this->text, and the preedit string of the Input Method (this->preeditstring)
     * This function also sets up the attributes of the preedit string (typically underlined)
     */
    void setTextToPangoLayout(PangoLayout* pl) const;

    void setSelectionAttributesToPangoLayout(PangoLayout* pl) const;

    void updateBoxes();
    void repaintEditor(bool sizeChanged = true);

    /**
     * @brief Compute the cursor's location
     * @return The bounding box of the cursor, in TextBox coordinates (i.e before applying this->transformationMatrix)
     *          The bounding box is returned even if the cursor is currently not visible (blinking...)
     * WARNING: The returned box may have width == 0 (if in insertion mode or at the end of a line). In this case, the
     *          width of the displayed cursor should be decided by the view class (depending on zoom for instance)
     */
    Range computeCursorBox() const;

    void repaintCursorAfterChange();
    void resetImContext();

    static void bufferPasteDoneCallback(GtkTextBuffer* buffer, GtkClipboard* clipboard, TextEditor* te);

    static void iMCommitCallback(GtkIMContext* context, const gchar* str, TextEditor* te);
    static void iMPreeditChangedCallback(GtkIMContext* context, TextEditor* te);
    static bool iMRetrieveSurroundingCallback(GtkIMContext* context, TextEditor* te);
    static bool imDeleteSurroundingCallback(GtkIMContext* context, gint offset, gint n_chars, TextEditor* te);

    void moveCursorIterator(const GtkTextIter* newLocation, gboolean extendSelection);

    void computeVirtualCursorPosition();
    void jumpALine(GtkTextIter* textIter, int count);

    void findPos(GtkTextIter* iter, double x, double y) const;
    void markPos(double x, double y, bool extendSelection);  ///< Coordinates are in Text coordinates

    void contentsChanged(bool forceCreateUndoAction = false);
    void updateCursorBox();
    void updateDraggableIcons() const;  ///< Update the position of the handles

    void updateTextElementContent();

    static void blinkCallback(TextEditor* te);

private:
    Control* control;
    PageRef page;

    /**
     * @brief Pointer to the main window's widget. Used for fetching settings and clipboards, and ringing the bell.
     */
    GtkWidget* xournalWidget;

    /**
     * @brief Text element under edition, clone of the original Text element (if any)
     */
    std::unique_ptr<Text> textElement;
    Text* originalTextElement;

    xoj::util::GObjectSPtr<GtkIMContext> imContext;
    xoj::util::GObjectSPtr<GtkTextBuffer> buffer;
    xoj::util::GObjectSPtr<PangoLayout> layout;

    enum class LayoutStatus { UP_TO_DATE, NEEDS_ATTRIBUTES_UPDATE, NEEDS_PARAMETERS_UPDATE, NEEDS_COMPLETE_UPDATE };
    mutable LayoutStatus layoutStatus;

    // InputMethod preedit data
    int preeditCursor;
    xoj::util::PangoAttrListSPtr preeditAttrList;
    xoj::util::OwnedCString preeditString;

    /**
     * @brief Tracks the bounding box of the editor from the last render.
     *
     * Because adding or deleting lines may cause the size of the bounding box to change,
     * we need to repaint the union of the current and previous bboxes.
     */
    Range previousBoundingBox;

    /// @brief Tracks the Pango boxes of the editor from the last render.
    Text::Boxes boxes;

    Range cursorBox;  ///< in Text coordinates

    std::shared_ptr<xoj::util::DispatchPool<xoj::view::TextEditionView>> viewPool;

    std::unique_ptr<FlyingClickableIcon> moveIcon;
    std::unique_ptr<FlyingClickableIcon> extendIcon;
    std::unique_ptr<TextFormatBar> formatBar;  ///< Alignment and font size, above the box right of the move handle

    double currentWrapWidth;  ///< Wrap width. May differ from textElement->getWrap() while resizing the text area

    struct ScaleDrag {
        ScaleDragMode mode;
        double x0;
        double y0;
        double minMove;      ///< In page units
        double startSize;    ///< Font size when the drag started
        double startHeight;  ///< Text box height (in Text coordinates) when the drag started
        double startWrap;    ///< Wrap width when the drag started
        bool changed = false;
    };
    std::optional<ScaleDrag> scaleDrag;

    /// Lines of the buffer on which the Markdown markup is shown (Live Preview): the lines of the cursor and selection
    std::vector<bool> computeRevealedLines() const;
    mutable xoj::markdown::Rendered markdown;
    mutable std::vector<bool> lastRevealed;  ///< The revealed lines of the current layout
    /// Set to false on destruction (for callbacks of popups that may outlive the editor)
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    /// True while a NEW_TEXT scale drag shows a ghost letter in the (empty) text box
    bool showsSizePreview() const;
    /// Re-sets the layout's text (e.g. to add/remove the size preview glyph)
    void refreshLayoutText();

    /**
     * (The virtual cursor is used when moving the cursor vertically (e.g. pressing up arrow), to get a good "vertical
     * move" feeling, even if we pass by (say) an empty line)
     */
    struct VirtualCursorPosition {
        int pangoLineNumber = 0;  ///< Line number in displayed text
        int abscissa = 0;         ///< In Pango coordinates
    } virtualCursorPosition;

    // cursor blinking timings. In millisecond.
    unsigned int cursorBlinkingTimeOn = 0;
    unsigned int cursorBlinkingTimeOff = 0;
    xoj::util::GSourceURef blinkTimer;
    bool cursorBlink = true;

    bool needImReset = false;
    bool mouseDown = false;
    bool cursorOverwrite = false;
    bool cursorVisible = false;

    // In a blinking period, how much time is the cursor visible vs not visible
    static constexpr unsigned int CURSOR_ON_MULTIPLIER = 2;
    static constexpr unsigned int CURSOR_OFF_MULTIPLIER = 1;
    static constexpr unsigned int CURSOR_DIVIDER = CURSOR_ON_MULTIPLIER + CURSOR_OFF_MULTIPLIER;

    struct KeyBindings;
    static const KeyBindings keyBindings;
};
