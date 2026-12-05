#include "ColorSelectorToolItem.h"

#include <optional>  // for optional

#include <gtk/gtk.h>

#include "control/actions/ActionDatabase.h"
#include "gui/toolbarMenubar/ColorRack.h"       // for ColorRack
#include "gui/toolbarMenubar/icon/ColorIcon.h"  // for ColorIcon
#include "gui/widgets/ColorWheel.h"             // for ColorWheel
#include "util/GVariantTemplate.h"              // for makeGVariant
#include "util/GtkUtil.h"                       // for fixActionableInitialSensitivity
#include "util/Util.h"                          // for execInUiThread
#include "util/gtk4_helper.h"                   // for gtk_button_set_child
#include "util/i18n.h"                          // for _

constexpr int ICON_SIZE = 22;
constexpr guint APPLY_DELAY_MS = 150;  ///< Colour changes from dragging on the wheel are applied at most this often

namespace {
/// State of an open colour wheel popover. Owned by the popover.
struct WheelPopoverState {
    ActionRef colorAction;
    ColorWheel* wheel = nullptr;
    Color initial;
    std::optional<Color> pending;
    guint timeout = 0;

    /// Applies the pending colour to the current tool (or selection).
    /// This is debounced, so that dragging on the wheel does not create one undo step per mouse motion.
    void flush() {
        if (timeout) {
            g_source_remove(timeout);
            timeout = 0;
        }
        if (pending) {
            g_action_change_state(G_ACTION(colorAction.get()), makeGVariant(*pending));
            pending.reset();
        }
    }

    ~WheelPopoverState() {
        if (timeout) {
            g_source_remove(timeout);
        }
    }
};
}  // namespace

ColorSelectorToolItem::ColorSelectorToolItem(ActionDatabase& db, ColorRack& rack):
        AbstractToolItem("COLOR_SELECT", Category::COLORS),
        gAction(db.getAction(Action::TOOL_COLOR)),
        selectAction(db.getAction(Action::SELECT_COLOR)),
        rack(rack) {}

auto ColorSelectorToolItem::createItem(bool) -> xoj::util::WidgetSPtr {
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_can_focus(btn, false);  // todo(gtk4) not necessary anymore
    xoj::util::GVariantSPtr v(g_action_get_state(G_ACTION(gAction.get())), xoj::util::adopt);
    Color initialColor = getGVariantValue<Color>(v.get());
    gtk_button_set_child(GTK_BUTTON(btn), ColorWheel::newIcon(initialColor, ICON_SIZE));

    gtk_widget_set_tooltip_text(btn, this->getToolDisplayName().c_str());
    // Clickable whenever the "Select color" action is (i.e. when the current tool has a colour)
    g_object_bind_property(selectAction.get(), "enabled", btn, "sensitive", G_BINDING_SYNC_CREATE);
    g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer self) {
                         static_cast<ColorSelectorToolItem*>(self)->showWheelPopover(GTK_WIDGET(b));
                     }),
                     this);

    // The color follows the value of the GAction state
    // NB: we use the notify::state signal because "change-state" is not raised by g_simple_action_set_state()
    g_signal_connect_object(gAction.get(), "notify::state", G_CALLBACK(+[](GObject* a, GParamSpec*, gpointer btn) {
                                xoj::util::GVariantSPtr state(g_action_get_state(G_ACTION(a)), xoj::util::adopt);
                                auto c = getGVariantValue<Color>(state.get());
                                gtk_button_set_child(GTK_BUTTON(btn), ColorWheel::newIcon(c, ICON_SIZE));
                            }),
                            btn, GConnectFlags(0));

    // Make a proxy for GtkToolbar
    GtkToolItem* it = gtk_tool_item_new();
    gtk_container_add(GTK_CONTAINER(it), btn);
    /// Makes a proxy item for the toolbar's overflow menu (uses the standard colour chooser dialog)
    auto createProxy = [&]() {
        constexpr int PROXY_ICON_SIZE = 16;
        GtkWidget* proxy = gtk_menu_item_new();
        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_container_add(GTK_CONTAINER(proxy), box);
        gtk_box_append(GTK_BOX(box), ColorIcon::newGtkImage(Colors::gray, PROXY_ICON_SIZE, false));
        gtk_box_append(GTK_BOX(box), gtk_label_new(getToolDisplayName().c_str()));
        gtk_actionable_set_action_name(GTK_ACTIONABLE(proxy),
                                       (std::string("win.") + Action_toString(Action::SELECT_COLOR)).c_str());
        xoj::util::gtk::fixActionableInitialSensitivity(GTK_ACTIONABLE(proxy));
        return proxy;
    };
    gtk_tool_item_set_proxy_menu_item(it, "", createProxy());
    return xoj::util::WidgetSPtr(GTK_WIDGET(it), xoj::util::adopt);
}

void ColorSelectorToolItem::showWheelPopover(GtkWidget* btn) {
    xoj::util::GVariantSPtr v(g_action_get_state(G_ACTION(gAction.get())), xoj::util::adopt);
    const Color current = getGVariantValue<Color>(v.get());

    GtkWidget* popover = gtk_popover_new(btn);
    auto* state = new WheelPopoverState{gAction, ColorWheel::create(current), current};
    g_object_set_data_full(G_OBJECT(popover), "xoj-wheel-state", state,
                           +[](gpointer p) { delete static_cast<WheelPopoverState*>(p); });

    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(box), state->wheel->getWidget());

    GtkWidget* addBtn = gtk_button_new_with_mnemonic(_("_Add to rack"));
    gtk_widget_set_tooltip_text(addBtn, _("Add this colour at the end of the colour rack"));
    gtk_widget_set_margin_start(addBtn, 6);
    gtk_widget_set_margin_end(addBtn, 6);
    gtk_widget_set_margin_bottom(addBtn, 6);
    gtk_box_append(GTK_BOX(box), addBtn);
    gtk_popover_set_child(GTK_POPOVER(popover), box);

    state->wheel->setOnChanged([state](Color c) {
        state->pending = c;
        if (!state->timeout) {
            state->timeout = g_timeout_add(APPLY_DELAY_MS, +[](gpointer d) -> gboolean {
                auto* s = static_cast<WheelPopoverState*>(d);
                s->timeout = 0;
                s->flush();
                return G_SOURCE_REMOVE;
            }, state);
        }
    });

    struct AddData {
        ColorRack* rack;
        GtkWidget* popover;
        WheelPopoverState* state;
    };
    g_signal_connect_data(addBtn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) {
                              auto* data = static_cast<AddData*>(d);
                              data->state->flush();
                              const Color c = data->state->wheel->getColor();
                              ColorRack* rack = data->rack;
                              gtk_widget_hide(data->popover);  // Schedules its destruction (see "closed")
                              rack->append(c);                 // Rebuilds the toolbars, on idle
                          }),
                          new AddData{&rack, popover, state},
                          +[](gpointer d, GClosure*) { delete static_cast<AddData*>(d); }, GConnectFlags(0));

    g_signal_connect(popover, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
                         auto* s = static_cast<WheelPopoverState*>(g_object_get_data(G_OBJECT(p), "xoj-wheel-state"));
                         s->flush();
                         if (const Color c = s->wheel->getColor(); c != s->initial) {
                             ColorWheel::addToHistory(c);
                         }
                         Util::execInUiThread([p = xoj::util::WidgetSPtr(GTK_WIDGET(p), xoj::util::ref)]() {
                             gtk_widget_destroy(p.get());
                         });
                     }),
                     nullptr);

    gtk_widget_show_all(box);
    gtk_popover_popup(GTK_POPOVER(popover));
}

auto ColorSelectorToolItem::getToolDisplayName() const -> std::string { return _("Select color"); }

auto ColorSelectorToolItem::getNewToolIcon() const -> GtkWidget* {
    return ColorWheel::newIcon(Colors::gray, ICON_SIZE);
}
