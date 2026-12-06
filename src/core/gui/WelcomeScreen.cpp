#include "WelcomeScreen.h"

#include <string>  // for string

#include <glib.h>  // for g_markup_printf_escaped

#include "control/Control.h"               // for Control
#include "control/RecentManager.h"         // for getRecentFiles
#include "control/actions/ActionDatabase.h"  // for ActionDatabase
#include "control/settings/Settings.h"     // for Settings
#include "enums/Action.enum.h"             // for Action
#include "gui/theme/FreshTheme.h"          // for fresh::active, paintBackdrop
#include "util/Color.h"                    // for cairo_set_source_rgbi
#include "util/PathUtil.h"                 // for fromUri
#include "util/StringUtils.h"              // for char_cast
#include "util/i18n.h"                     // for _
#include "util/raii/CStringWrapper.h"      // for OwnedCString

namespace WelcomeScreen {
namespace {

constexpr int MAX_RECENT_SHOWN = 6;

struct State {
    Control* control;
    GtkWidget* root;
    GtkWidget* window;
    gulong keyHandler = 0;
};

void dismiss(State* st) {
    if (st->root) {
        GtkWidget* root = st->root;
        st->root = nullptr;
        gtk_widget_destroy(root);  // frees `st` through the "destroy" handler
    }
}

void onDestroy(GtkWidget*, State* st) {
    if (st->keyHandler) {
        g_signal_handler_disconnect(st->window, st->keyHandler);
    }
    delete st;
}

auto drawBackdrop(GtkWidget* w, cairo_t* cr, State* st) -> gboolean {
    const auto* fresh = xoj::fresh::active();
    Settings* settings = st->control->getSettings();
    if (fresh) {
        Util::cairo_set_source_rgbi(cr, fresh->canvas);
        cairo_paint(cr);
        xoj::fresh::paintBackdrop(cr, settings->getCanvasBackdropImage(), 1.0);
        // Tint the backdrop so the hero card stands out, while keeping its colours visible
        Util::cairo_set_source_rgbi(cr, fresh->dark ? fresh->canvas : Color{0xff0b4a4aU}, fresh->dark ? 0.72 : 0.55);
        cairo_paint(cr);
    } else {
        cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
        cairo_paint(cr);
    }
    return false;
}

auto makeLabel(const char* text, const char* cssClass, float xalign = 0.0f) -> GtkWidget* {
    GtkWidget* l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), xalign);
    gtk_label_set_line_wrap(GTK_LABEL(l), true);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 60);
    if (cssClass) {
        gtk_style_context_add_class(gtk_widget_get_style_context(l), cssClass);
    }
    return l;
}

auto makePill(const char* text, bool primary) -> GtkWidget* {
    GtkWidget* b = gtk_button_new_with_label(text);
    GtkStyleContext* ctx = gtk_widget_get_style_context(b);
    gtk_style_context_add_class(ctx, "pill");
    if (primary) {
        gtk_style_context_add_class(ctx, "primary");
    }
    return b;
}

struct ActionClick {
    State* st;
    Action action;
};

void connectAction(GtkWidget* button, State* st, Action action) {
    g_signal_connect_data(
            button, "clicked", G_CALLBACK(+[](GtkButton*, ActionClick* data) {
                Control* control = data->st->control;
                Action a = data->action;
                dismiss(data->st);
                control->getActionDatabase()->fireActivateAction(a);
            }),
            new ActionClick{st, action}, +[](gpointer d, GClosure*) { delete static_cast<ActionClick*>(d); },
            GConnectFlags(0));
}

struct RecentClick {
    State* st;
    fs::path path;
};

auto makeRecentButton(State* st, const std::string& name, const fs::path& path) -> GtkWidget* {
    GtkWidget* b = gtk_button_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "recent");
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget* title = makeLabel(name.c_str(), nullptr);
    gtk_label_set_line_wrap(GTK_LABEL(title), false);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(title), 28);
    GtkWidget* sub = makeLabel(char_cast(path.parent_path().u8string().c_str()), "recent-path");
    gtk_label_set_line_wrap(GTK_LABEL(sub), false);
    gtk_label_set_ellipsize(GTK_LABEL(sub), PANGO_ELLIPSIZE_START);
    gtk_label_set_max_width_chars(GTK_LABEL(sub), 28);
    gtk_container_add(GTK_CONTAINER(box), title);
    gtk_container_add(GTK_CONTAINER(box), sub);
    gtk_container_add(GTK_CONTAINER(b), box);
    gtk_widget_set_tooltip_text(b, char_cast(path.u8string().c_str()));

    g_signal_connect_data(
            b, "clicked", G_CALLBACK(+[](GtkButton*, RecentClick* data) {
                Control* control = data->st->control;
                fs::path p = data->path;
                dismiss(data->st);
                control->openFile(p);
            }),
            new RecentClick{st, path}, +[](gpointer d, GClosure*) { delete static_cast<RecentClick*>(d); },
            GConnectFlags(0));
    return b;
}

auto buildCard(State* st) -> GtkWidget* {
    GtkWidget* card = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(card), "welcome-hero");
    gtk_widget_set_size_request(card, 620, -1);
    // Clicks on the card must not reach the backdrop (which dismisses)
    g_signal_connect(card, "button-press-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer) -> gboolean { return TRUE; }),
                     nullptr);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    // GtkEventBox ignores CSS padding: pad with margins instead
    gtk_widget_set_margin_top(vbox, 28);
    gtk_widget_set_margin_bottom(vbox, 30);
    gtk_widget_set_margin_start(vbox, 40);
    gtk_widget_set_margin_end(vbox, 28);
    gtk_container_add(GTK_CONTAINER(card), vbox);

    // Header: app name + close button
    GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget* appName = makeLabel("XOURNAL++", "welcome-section");
    gtk_widget_set_hexpand(appName, true);
    gtk_container_add(GTK_CONTAINER(header), appName);
    GtkWidget* close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_style_context_add_class(gtk_widget_get_style_context(close), "close");
    gtk_widget_set_tooltip_text(close, _("Close (Esc)"));
    g_signal_connect(close, "clicked", G_CALLBACK(+[](GtkButton*, State* s) { dismiss(s); }), st);
    gtk_container_add(GTK_CONTAINER(header), close);
    gtk_container_add(GTK_CONTAINER(vbox), header);

    // Headline, second part in the accent colour
    const auto* fresh = xoj::fresh::active();
    const Color accent = fresh ? fresh->accent : Color{0xffdcf08eU};
    char accentHex[8];
    g_snprintf(accentHex, sizeof(accentHex), "#%02x%02x%02x", accent.red, accent.green, accent.blue);
    auto markup = xoj::util::OwnedCString::assumeOwnership(g_markup_printf_escaped(
            "%s <span foreground=\"%s\">%s</span>", _("Think on"), accentHex, _("paper.")));
    GtkWidget* title = makeLabel(nullptr, "welcome-title");
    gtk_label_set_markup(GTK_LABEL(title), markup.get());
    gtk_container_add(GTK_CONTAINER(vbox), title);

    gtk_container_add(GTK_CONTAINER(vbox),
                      makeLabel(_("Handwritten notes, sketches and PDF annotations. Pick up where you left off, or "
                                  "start something new."),
                                "welcome-subtitle"));

    // Main actions
    GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_top(actions, 8);
    GtkWidget* newNote = makePill(_("New note"), true);
    connectAction(newNote, st, Action::NEW_FILE);
    GtkWidget* open = makePill(_("Open…"), false);
    connectAction(open, st, Action::OPEN);
    GtkWidget* annotate = makePill(_("Annotate PDF"), false);
    connectAction(annotate, st, Action::ANNOTATE_PDF);
    gtk_container_add(GTK_CONTAINER(actions), newNote);
    gtk_container_add(GTK_CONTAINER(actions), open);
    gtk_container_add(GTK_CONTAINER(actions), annotate);
    gtk_container_add(GTK_CONTAINER(vbox), actions);

    // Recent files (documents first, then PDFs)
    auto recent = RecentManager::getRecentFiles();
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), true);
    int count = 0;
    auto addRecent = [&](GtkRecentInfo* info) {
        if (count >= MAX_RECENT_SHOWN) {
            return;
        }
        auto path = Util::fromUri(gtk_recent_info_get_uri(info));
        if (!path) {
            return;
        }
        GtkWidget* b = makeRecentButton(st, gtk_recent_info_get_display_name(info), *path);
        gtk_grid_attach(GTK_GRID(grid), b, count % 2, count / 2, 1, 1);
        count++;
    };
    for (auto& info: recent.recentXoppFiles) {
        addRecent(info.get());
    }
    for (auto& info: recent.recentPdfFiles) {
        addRecent(info.get());
    }
    if (count > 0) {
        GtkWidget* section = makeLabel(_("RECENT"), "welcome-section");
        gtk_widget_set_margin_top(section, 14);
        gtk_container_add(GTK_CONTAINER(vbox), section);
        gtk_container_add(GTK_CONTAINER(vbox), grid);
    } else {
        gtk_widget_destroy(grid);
    }

    GtkWidget* hint = makeLabel(_("Esc to close · Turn this screen off in Preferences › View"), "welcome-subtitle");
    gtk_widget_set_margin_top(hint, 10);
    gtk_container_add(GTK_CONTAINER(vbox), hint);
    return card;
}

}  // namespace

void show(Control* control, GtkOverlay* overlay) {
    auto* st = new State{control, nullptr, GTK_WIDGET(control->getGtkWindow())};

    GtkWidget* root = gtk_event_box_new();
    st->root = root;
    gtk_style_context_add_class(gtk_widget_get_style_context(root), "welcome-backdrop");
    gtk_widget_set_app_paintable(root, true);
    gtk_widget_set_hexpand(root, true);
    gtk_widget_set_vexpand(root, true);
    g_signal_connect(root, "draw", G_CALLBACK(drawBackdrop), st);
    g_signal_connect(root, "destroy", G_CALLBACK(onDestroy), st);
    g_signal_connect(root, "button-press-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, State* s) -> gboolean {
                         dismiss(s);
                         return TRUE;
                     }),
                     st);

    GtkWidget* card = buildCard(st);
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(card, 24);
    gtk_widget_set_margin_end(card, 24);
    gtk_container_add(GTK_CONTAINER(root), card);

    st->keyHandler = g_signal_connect(st->window, "key-press-event",
                                      G_CALLBACK(+[](GtkWidget*, GdkEventKey* ev, State* s) -> gboolean {
                                          if (ev->keyval == GDK_KEY_Escape) {
                                              dismiss(s);
                                              return TRUE;
                                          }
                                          return FALSE;
                                      }),
                                      st);

    gtk_overlay_add_overlay(overlay, root);
    gtk_widget_show_all(root);
}

}  // namespace WelcomeScreen
