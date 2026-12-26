#include "notifications_view.hpp"
#include "daemon_client.hpp"
#include "message_format.hpp"
#include "notification_inbox.hpp"
#include "ui_util.hpp"
#include <tether/i18n.hpp>

#include <algorithm>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tether/app_icons.hpp>
#include <tether/bluetooth/ancs/notifications.hpp>

namespace tether::ui {

    namespace {

        // Below this the app list turns into a drop-down.
        constexpr int NARROW_WIDTH = 640;
        // Cards built at first, and added by each "Show more".
        constexpr size_t PAGE_SIZE = 200;

        struct NotificationsState {
            NotificationInbox inbox;
            InboxFilter filter;
            size_t shown = PAGE_SIZE;

            GtkWidget* status_label = nullptr;
            GtkWidget* notice = nullptr;
            GtkWidget* list = nullptr;
            GtkWidget* stack = nullptr;
            GtkWidget* more = nullptr;
            GtkWidget* sidebar = nullptr;
            GtkWidget* app_list = nullptr;
            GtkWidget* app_combo = nullptr;
            GtkWidget* search = nullptr;
            GtkWidget* mark_all = nullptr;
            GtkWidget* clear_all = nullptr;

            std::vector<InboxApp> apps;
            bool narrow = false;
            guint resize_id = 0;
            // Set while the view changes its own controls, so their handlers stay out of it.
            bool syncing = false;

            bool ready = false;
            std::string connection_text = _("Waiting for the iPhone.");
            std::set<std::string> muted;
            std::function<void(size_t)> on_unread;
        };

        NotificationsState g_notifications;

        void refresh();

        // One card, as last drawn.
        struct RowData {
            InboxItem item;
            std::string stamp;
        };

        // One group heading, as last drawn.
        struct HeaderData {
            std::string app_id;
            std::string name;
            // Texts are muted with Messages, not from here.
            bool can_mute = true;
            bool muted = false;
            bool operator==(const HeaderData&) const = default;
        };

        void request_notifications() { daemon_send({{"command", "bt_notification_history"}}); }

        RowData* row_data(gpointer row) { return static_cast<RowData*>(g_object_get_data(G_OBJECT(row), "item")); }

        void set_row_data(GtkWidget* row, RowData data) {
            g_object_set_data_full(G_OBJECT(row), "item", new RowData(std::move(data)), [](gpointer p) {
                delete static_cast<RowData*>(p);
            });
        }

        void mark_read(const std::string& id) {
            const InboxItem* item = g_notifications.inbox.find(id);
            if (!item || item->read)
                return;
            // Under "Unread" it stays in sight until something else is opened.
            g_notifications.filter.keep = id;
            daemon_send({{"command", "bt_notification_mark_read"}, {"ids", {id}}});
        }

        // Same per-app icon the desktop popup uses, narrowed to what this
        // theme has.
        GtkWidget* app_icon(const std::string& app_id, int category) {
            bluetooth::ancs::Notification resolved;
            resolved.app_id = app_id;
            resolved.category = static_cast<bluetooth::ancs::CategoryId>(category);

            // The app's real icon, when the daemon has cached one.
            if (const auto cached = app_icons::cached_icon(resolved.app_id); !cached.empty()) {
                int size = 24;
                gtk_icon_size_lookup(GTK_ICON_SIZE_LARGE_TOOLBAR, &size, nullptr);
                // Loaded at 2x and set as a scale-2 surface for HiDPI.
                if (GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file_at_size(cached.c_str(), size * 2, size * 2, nullptr)) {
                    cairo_surface_t* surface = gdk_cairo_surface_create_from_pixbuf(pixbuf, 2, nullptr);
                    GtkWidget* image = gtk_image_new_from_surface(surface);
                    cairo_surface_destroy(surface);
                    g_object_unref(pixbuf);
                    return image;
                }
            }

            GtkIconTheme* theme = gtk_icon_theme_get_default();
            for (const auto& name : bluetooth::ancs::icon_candidates(resolved)) {
                if (gtk_icon_theme_has_icon(theme, name.c_str()))
                    return gtk_image_new_from_icon_name(name.c_str(), GTK_ICON_SIZE_LARGE_TOOLBAR);
            }
            return gtk_image_new_from_icon_name("preferences-system-notifications-symbolic",
                                                GTK_ICON_SIZE_LARGE_TOOLBAR);
        }

        GtkWidget* text_label(const std::string& text) {
            GtkWidget* label = gtk_label_new(text.c_str());
            gtk_label_set_xalign(GTK_LABEL(label), 0.0);
            gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
            gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
            return label;
        }

        // A button of a card. The card's id travels with it, as the card can be redrawn while it is held.
        GtkWidget* card_button(const char* label, const std::string& id, void (*run)(const std::string&)) {
            GtkWidget* button = gtk_button_new_with_label(label);
            gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
            style(button, "tether-card-action");
            g_object_set_data_full(G_OBJECT(button), "id", g_strdup(id.c_str()), g_free);
            g_signal_connect(button,
                             "clicked",
                             G_CALLBACK(+[](GtkButton* button, gpointer run) {
                                 const std::string id =
                                     static_cast<const char*>(g_object_get_data(G_OBJECT(button), "id"));
                                 reinterpret_cast<void (*)(const std::string&)>(run)(id);
                             }),
                             reinterpret_cast<gpointer>(run));
            return button;
        }

        void copy_text(const std::string& id) {
            const InboxItem* item = g_notifications.inbox.find(id);
            if (!item)
                return;
            std::string text = item->title;
            for (const std::string* part : {&item->subtitle, &item->body})
                if (!part->empty())
                    text += (text.empty() ? "" : "\n") + *part;
            gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text.c_str(), -1);
            mark_read(id);
        }

        void copy_code(const std::string& id) {
            const InboxItem* item = g_notifications.inbox.find(id);
            if (!item)
                return;
            gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), item->code.c_str(), -1);
            mark_read(id);
        }

        GtkWidget* build_card(const InboxItem& item, const std::string& stamp) {
            GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_container_set_border_width(GTK_CONTAINER(card), 6);

            GtkWidget* head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            if (!item.read) {
                GtkWidget* dot = gtk_label_new("\u25CF");
                style(dot, "tether-unread-dot");
                gtk_widget_set_valign(dot, GTK_ALIGN_START);
                gtk_widget_set_margin_top(dot, 6);
                gtk_widget_set_tooltip_text(dot, _("Unread"));
                set_accessible_name(dot, _("Unread"));
                gtk_box_pack_start(GTK_BOX(head), dot, FALSE, FALSE, 0);
            }
            GtkWidget* title = text_label(item.primary());
            if (!item.read)
                style(title, "tether-thread-unread");
            // In line with the button at the end of a one-line title.
            gtk_widget_set_valign(title, GTK_ALIGN_START);
            gtk_widget_set_margin_top(title, 6);
            gtk_box_pack_start(GTK_BOX(head), title, TRUE, TRUE, 0);
            if (!stamp.empty()) {
                GtkWidget* time = gtk_label_new(stamp.c_str());
                style(time, "muted");
                gtk_widget_set_valign(time, GTK_ALIGN_START);
                gtk_widget_set_margin_top(time, 7);
                gtk_widget_set_tooltip_text(time, format_call_time(item.timestamp).c_str());
                gtk_box_pack_start(GTK_BOX(head), time, FALSE, FALSE, 0);
            }
            // TRANSLATORS: Deletes a notification from this computer's list. The iPhone keeps its copy.
            GtkWidget* remove = card_button("", item.id, [](const std::string& id) {
                daemon_send({{"command", "bt_notification_remove"}, {"ids", {id}}});
            });
            gtk_button_set_label(GTK_BUTTON(remove), nullptr);
            gtk_button_set_image(GTK_BUTTON(remove),
                                 gtk_image_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_BUTTON));
            gtk_widget_set_valign(remove, GTK_ALIGN_START);
            gtk_widget_set_tooltip_text(remove, _("Remove from this computer"));
            // TRANSLATORS: Spoken name of the button that removes the named app's notification from this computer.
            set_accessible_name(remove, tr_format(_("Remove {} notification from this computer"), item.app()));
            gtk_box_pack_start(GTK_BOX(head), remove, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(card), head, FALSE, FALSE, 0);

            if (const std::string more = item.secondary(); !more.empty()) {
                GtkWidget* body = text_label(more);
                style(body, "muted");
                gtk_box_pack_start(GTK_BOX(card), body, FALSE, FALSE, 0);
            }

            GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            const auto add = [&](GtkWidget* child) {
                // Gives way in a narrow window instead of widening it.
                GtkWidget* label = GTK_IS_LABEL(child) ? child : gtk_bin_get_child(GTK_BIN(child));
                gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
                gtk_box_pack_start(GTK_BOX(actions), child, FALSE, TRUE, 0);
            };
            if (!item.open_with.empty())
                // TRANSLATORS: Opens a Linux application, {} is its name.
                add(card_button(tr_format(_("Open {}"), item.open_with).c_str(), item.id, [](const std::string& id) {
                    daemon_send({{"command", "bt_notification_open"}, {"id", id}});
                }));
            if (!item.code.empty())
                // TRANSLATORS: Copies a one-time password, {} is the code itself.
                add(card_button(tr_format(_("Copy code {}"), item.code).c_str(), item.id, copy_code));
            if (!item.title.empty() || !item.body.empty())
                add(card_button(_("Copy text"), item.id, copy_text));
            if (item.can_dismiss) {
                GtkWidget* dismiss =
                    card_button(item.dismissing ? _("Waiting for the iPhone…") : _("Dismiss on the iPhone"),
                                item.id,
                                [](const std::string& id) {
                                    daemon_send({{"command", "bt_notification_dismiss"}, {"ids", {id}}});
                                });
                gtk_widget_set_sensitive(dismiss, !item.dismissing);
                add(dismiss);
            } else if (item.on_phone == false && !item.sms_code) {
                GtkWidget* gone = gtk_label_new(_("No longer on the iPhone"));
                style(gone, "muted");
                add(gone);
            }
            gtk_box_pack_start(GTK_BOX(card), actions, FALSE, FALSE, 0);
            return card;
        }

        void draw_row(GtkWidget* row, const InboxItem& item, const std::string& stamp) {
            if (GtkWidget* old = gtk_bin_get_child(GTK_BIN(row)))
                gtk_widget_destroy(old);
            GtkWidget* card = build_card(item, stamp);
            gtk_container_add(GTK_CONTAINER(row), card);
            set_accessible_name(row, item.app() + ": " + item.primary());
            set_row_data(row, {item, stamp});
            gtk_widget_show_all(card);
        }

        void on_mute_toggled(GtkToggleButton* button, gpointer) {
            const auto* data = static_cast<HeaderData*>(g_object_get_data(G_OBJECT(button), "header"));
            daemon_send({{"command", "bt_mute_app"},
                         {"app_id", data->app_id},
                         {"app_name", data->name},
                         {"muted", static_cast<bool>(gtk_toggle_button_get_active(button))}});
        }

        GtkWidget* build_header(const InboxItem& item, const HeaderData& data) {
            GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            style(header, "tether-group-header");
            gtk_box_pack_start(GTK_BOX(header), app_icon(item.app_id, item.category), FALSE, FALSE, 0);
            GtkWidget* name = gtk_label_new(nullptr);
            gtk_label_set_markup(GTK_LABEL(name), ("<b>" + escape_markup(data.name) + "</b>").c_str());
            gtk_label_set_xalign(GTK_LABEL(name), 0.0);
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            gtk_box_pack_start(GTK_BOX(header), name, TRUE, TRUE, 0);

            if (data.can_mute && !data.app_id.empty()) {
                GtkWidget* mute = gtk_toggle_button_new();
                gtk_button_set_image(
                    GTK_BUTTON(mute),
                    gtk_image_new_from_icon_name("notifications-disabled-symbolic", GTK_ICON_SIZE_BUTTON));
                gtk_button_set_relief(GTK_BUTTON(mute), GTK_RELIEF_NONE);
                // Set before the handler connects so it does not echo back to the daemon.
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mute), data.muted);
                const std::string label =
                    data.muted ? tr_format(_("Unmute {}"), data.name)
                               // TRANSLATORS: Spoken name of the button that stops desktop popups from the named app.
                               : tr_format(_("Mute {} popups"), data.name);
                gtk_widget_set_tooltip_text(mute, label.c_str());
                set_accessible_name(mute, label);
                g_object_set_data_full(G_OBJECT(mute), "header", new HeaderData(data), [](gpointer p) {
                    delete static_cast<HeaderData*>(p);
                });
                g_signal_connect(mute, "toggled", G_CALLBACK(on_mute_toggled), nullptr);
                gtk_box_pack_start(GTK_BOX(header), mute, FALSE, FALSE, 0);
            }
            g_object_set_data_full(G_OBJECT(header), "header", new HeaderData(data), [](gpointer p) {
                delete static_cast<HeaderData*>(p);
            });
            gtk_widget_show_all(header);
            return header;
        }

        void update_header(GtkListBoxRow* row, GtkListBoxRow* before, gpointer) {
            const RowData* data = row_data(row);
            const RowData* previous = before ? row_data(before) : nullptr;
            if (!data || (previous && previous->item.app_id == data->item.app_id)) {
                gtk_list_box_row_set_header(row, nullptr);
                return;
            }
            const HeaderData wanted{data->item.app_id,
                                    data->item.app(),
                                    !data->item.sms_code,
                                    g_notifications.muted.contains(data->item.app_id)};
            if (GtkWidget* current = gtk_list_box_row_get_header(row))
                if (*static_cast<HeaderData*>(g_object_get_data(G_OBJECT(current), "header")) == wanted)
                    return;
            gtk_list_box_row_set_header(row, build_header(data->item, wanted));
        }

        // Rows that stay are kept as they are, so neither the scroll position nor the focus jumps on every change.
        void sync_rows(const std::vector<const InboxItem*>& items) {
            GtkWidget* list = g_notifications.list;
            std::map<std::string, GtkWidget*> existing;
            std::set<std::string> wanted;
            for (const auto* item : items)
                wanted.insert(item->id);
            GList* children = gtk_container_get_children(GTK_CONTAINER(list));
            for (GList* child = children; child; child = child->next) {
                auto* row = GTK_WIDGET(child->data);
                const std::string id = row_data(row)->item.id;
                if (wanted.contains(id))
                    existing[id] = row;
                else
                    gtk_widget_destroy(row);
            }
            g_list_free(children);

            const int64_t now = std::time(nullptr);
            for (size_t i = 0; i < items.size(); ++i) {
                const InboxItem& item = *items[i];
                const std::string stamp = format_thread_time(item.timestamp, now);
                const int at = static_cast<int>(i);
                const auto found = existing.find(item.id);
                if (found == existing.end()) {
                    GtkWidget* row = gtk_list_box_row_new();
                    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
                    draw_row(row, item, stamp);
                    gtk_widget_show(row);
                    gtk_list_box_insert(GTK_LIST_BOX(list), row, at);
                    continue;
                }
                GtkWidget* row = found->second;
                const RowData* drawn = row_data(row);
                if (!(drawn->item == item) || drawn->stamp != stamp)
                    draw_row(row, item, stamp);
                if (gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row)) != at) {
                    g_object_ref(row);
                    gtk_container_remove(GTK_CONTAINER(list), row);
                    gtk_list_box_insert(GTK_LIST_BOX(list), row, at);
                    g_object_unref(row);
                }
            }
            gtk_list_box_invalidate_headers(GTK_LIST_BOX(list));
        }

        GtkWidget* build_app_row(const InboxApp* app) {
            GtkWidget* row = gtk_list_box_row_new();
            GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
            gtk_container_set_border_width(GTK_CONTAINER(box), 8);
            const std::string name = app ? app->name : _("All apps");
            const size_t unread = app ? app->unread : g_notifications.inbox.unread();
            gtk_box_pack_start(GTK_BOX(box),
                               app ? app_icon(app->app_id, app->category)
                                   : gtk_image_new_from_icon_name("preferences-system-notifications-symbolic",
                                                                  GTK_ICON_SIZE_LARGE_TOOLBAR),
                               FALSE,
                               FALSE,
                               0);
            GtkWidget* label = gtk_label_new(name.c_str());
            gtk_label_set_xalign(GTK_LABEL(label), 0.0);
            gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
            gtk_box_pack_start(GTK_BOX(box), label, TRUE, TRUE, 0);
            if (unread > 0) {
                GtkWidget* badge = gtk_label_new(std::to_string(unread).c_str());
                style(badge, "tether-badge");
                gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
                gtk_box_pack_start(GTK_BOX(box), badge, FALSE, FALSE, 0);
            }
            gtk_container_add(GTK_CONTAINER(row), box);
            g_object_set_data_full(G_OBJECT(row), "app_id", g_strdup(app ? app->app_id.c_str() : ""), g_free);
            set_accessible_name(row, name);
            return row;
        }

        void sync_apps() {
            auto apps = g_notifications.inbox.apps();
            if (g_notifications.app_list && apps == g_notifications.apps &&
                gtk_list_box_get_selected_row(GTK_LIST_BOX(g_notifications.app_list)))
                return;
            g_notifications.apps = std::move(apps);
            // The chosen app's last notification is gone.
            if (std::none_of(g_notifications.apps.begin(), g_notifications.apps.end(), [](const InboxApp& app) {
                    return app.app_id == g_notifications.filter.app_id;
                }))
                g_notifications.filter.app_id.clear();

            g_notifications.syncing = true;
            auto* list = GTK_LIST_BOX(g_notifications.app_list);
            auto* combo = GTK_COMBO_BOX_TEXT(g_notifications.app_combo);
            clear_list_box(g_notifications.app_list);
            gtk_combo_box_text_remove_all(combo);
            const auto add = [&](const InboxApp* app) {
                GtkWidget* row = build_app_row(app);
                gtk_list_box_insert(list, row, -1);
                gtk_widget_show_all(row);
                const std::string id = app ? app->app_id : "";
                gtk_combo_box_text_append(combo, nullptr, app ? app->name.c_str() : _("All apps"));
                if (id == g_notifications.filter.app_id) {
                    gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(row));
                    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row)));
                }
            };
            add(nullptr);
            for (const auto& app : g_notifications.apps)
                add(&app);
            g_notifications.syncing = false;
        }

        void refresh() {
            const auto& inbox = g_notifications.inbox;
            if (!g_notifications.stack)
                return;
            sync_apps();
            auto items = inbox.select(g_notifications.filter);
            const size_t matching = items.size();
            if (items.size() > g_notifications.shown)
                items.resize(g_notifications.shown);
            sync_rows(items);
            gtk_widget_set_visible(g_notifications.more, matching > items.size());

            const bool any = !inbox.items().empty();
            gtk_widget_set_sensitive(g_notifications.clear_all, any);
            gtk_widget_set_sensitive(g_notifications.mark_all, inbox.unread() > 0);
            gtk_widget_set_visible(g_notifications.sidebar, any && !g_notifications.narrow);
            gtk_widget_set_visible(g_notifications.app_combo, any && g_notifications.narrow);

            // The history stays readable without the phone, so why nothing new arrives is said above it.
            gtk_label_set_text(GTK_LABEL(g_notifications.notice), g_notifications.connection_text.c_str());
            gtk_widget_set_visible(g_notifications.notice, any && !g_notifications.ready);
            set_text(g_notifications.status_label,
                     any ? (g_notifications.filter.unread_only && g_notifications.filter.search.empty()
                                ? _("No unread notifications.")
                                : _("No matching notifications."))
                         : g_notifications.connection_text);
            gtk_stack_set_visible_child_name(GTK_STACK(g_notifications.stack), items.empty() ? "status" : "list");
        }

        // Whatever narrows the list starts it from the top.
        void refilter() {
            g_notifications.filter.keep.clear();
            g_notifications.shown = PAGE_SIZE;
            refresh();
        }

        void choose_app(const std::string& app_id) {
            if (g_notifications.syncing || app_id == g_notifications.filter.app_id)
                return;
            g_notifications.filter.app_id = app_id;
            const size_t count = g_notifications.apps.size();
            g_notifications.syncing = true;
            for (size_t i = 0; i <= count; ++i) {
                if ((i == 0 ? std::string() : g_notifications.apps[i - 1].app_id) != app_id)
                    continue;
                auto* list = GTK_LIST_BOX(g_notifications.app_list);
                gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, static_cast<int>(i)));
                gtk_combo_box_set_active(GTK_COMBO_BOX(g_notifications.app_combo), static_cast<int>(i));
            }
            g_notifications.syncing = false;
            refilter();
        }

        nlohmann::json for_chosen_app(const char* command) {
            nlohmann::json j{{"command", command}};
            if (g_notifications.filter.app_id.empty())
                j["all"] = true;
            else
                j["app_id"] = g_notifications.filter.app_id;
            return j;
        }

        void on_clear_all(GtkButton*, gpointer) {
            // Taken before the dialog runs: the list can refresh underneath it.
            const auto request = for_chosen_app("bt_notification_clear");
            std::string name;
            for (const auto& app : g_notifications.apps)
                if (!g_notifications.filter.app_id.empty() && app.app_id == g_notifications.filter.app_id)
                    name = app.name;
            const std::string question = name.empty() ? std::string(_("Clear all notifications?"))
                                                      : tr_format(_("Clear all notifications from {}?"), name);
            GtkWidget* dialog = gtk_message_dialog_new(GTK_WINDOW(main_window()),
                                                       GTK_DIALOG_MODAL,
                                                       GTK_MESSAGE_WARNING,
                                                       GTK_BUTTONS_NONE,
                                                       "%s",
                                                       question.c_str());
            gtk_message_dialog_format_secondary_text(
                GTK_MESSAGE_DIALOG(dialog),
                "%s",
                _("They are deleted from this computer, whatever is searched for or filtered. The iPhone keeps its "
                  "copies."));
            gtk_dialog_add_button(GTK_DIALOG(dialog), _("Cancel"), GTK_RESPONSE_CANCEL);
            GtkWidget* clear = gtk_dialog_add_button(GTK_DIALOG(dialog), _("Clear"), GTK_RESPONSE_OK);
            style(clear, "destructive-action");
            gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
            const bool confirmed = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
            gtk_widget_destroy(dialog);
            if (confirmed)
                daemon_send(request);
        }

        // Children cannot be shown or hidden while sizes are being given out.
        void on_size_allocate(GtkWidget*, GdkRectangle* allocation, gpointer) {
            const bool narrow = allocation->width < NARROW_WIDTH;
            if (narrow == g_notifications.narrow || g_notifications.resize_id)
                return;
            g_notifications.resize_id = g_idle_add(
                [](gpointer) -> gboolean {
                    g_notifications.resize_id = 0;
                    g_notifications.narrow = !g_notifications.narrow;
                    refresh();
                    return G_SOURCE_REMOVE;
                },
                nullptr);
        }

        GtkWidget* build_toolbar() {
            GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            style(bar, "tether-inbox-bar");

            GtkWidget* find = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            g_notifications.app_combo = gtk_combo_box_text_new();
            set_accessible_name(g_notifications.app_combo, _("App"));
            // Lets a long app name shrink rather than widen the window.
            GList* cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(g_notifications.app_combo));
            for (GList* cell = cells; cell; cell = cell->next)
                g_object_set(cell->data, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 12, nullptr);
            g_list_free(cells);
            gtk_widget_set_no_show_all(g_notifications.app_combo, TRUE);
            g_signal_connect(g_notifications.app_combo,
                             "changed",
                             G_CALLBACK(+[](GtkComboBox* combo, gpointer) {
                                 const int at = gtk_combo_box_get_active(combo);
                                 if (at >= 0 && static_cast<size_t>(at) <= g_notifications.apps.size())
                                     choose_app(at == 0 ? "" : g_notifications.apps[at - 1].app_id);
                             }),
                             nullptr);
            gtk_box_pack_start(GTK_BOX(find), g_notifications.app_combo, FALSE, FALSE, 0);

            g_notifications.search = gtk_search_entry_new();
            gtk_entry_set_width_chars(GTK_ENTRY(g_notifications.search), 10);
            gtk_entry_set_placeholder_text(GTK_ENTRY(g_notifications.search), _("Search notifications"));
            set_accessible_name(g_notifications.search, _("Search notifications"));
            g_signal_connect(g_notifications.search,
                             "search-changed",
                             G_CALLBACK(+[](GtkSearchEntry* entry, gpointer) {
                                 g_notifications.filter.search = gtk_entry_get_text(GTK_ENTRY(entry));
                                 refilter();
                             }),
                             nullptr);
            g_signal_connect(
                g_notifications.search,
                "stop-search",
                G_CALLBACK(+[](GtkSearchEntry* entry, gpointer) { gtk_entry_set_text(GTK_ENTRY(entry), ""); }),
                nullptr);
            gtk_box_pack_start(GTK_BOX(find), g_notifications.search, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(bar), find, FALSE, FALSE, 0);

            GtkWidget* controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            GtkWidget* which = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
            style(which, "linked");
            // TRANSLATORS: Filter showing every notification, beside "Unread".
            GtkWidget* all = gtk_radio_button_new_with_label(nullptr, _("All"));
            GtkWidget* unread = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(all), _("Unread"));
            for (GtkWidget* button : {all, unread}) {
                gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(button), FALSE);
                gtk_box_pack_start(GTK_BOX(which), button, FALSE, FALSE, 0);
            }
            g_signal_connect(unread,
                             "toggled",
                             G_CALLBACK(+[](GtkToggleButton* button, gpointer) {
                                 g_notifications.filter.unread_only = gtk_toggle_button_get_active(button);
                                 refilter();
                             }),
                             nullptr);
            gtk_box_pack_start(GTK_BOX(controls), which, FALSE, FALSE, 0);

            g_notifications.clear_all = gtk_button_new_with_label(_("Clear all"));
            g_signal_connect(g_notifications.clear_all, "clicked", G_CALLBACK(on_clear_all), nullptr);
            gtk_box_pack_end(GTK_BOX(controls), g_notifications.clear_all, FALSE, FALSE, 0);
            g_notifications.mark_all = gtk_button_new_with_label(_("Mark all read"));
            g_signal_connect(
                g_notifications.mark_all,
                "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer) { daemon_send(for_chosen_app("bt_notification_mark_read")); }),
                nullptr);
            gtk_box_pack_end(GTK_BOX(controls), g_notifications.mark_all, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(bar), controls, FALSE, FALSE, 0);

            g_notifications.notice = text_label("");
            style(g_notifications.notice, "muted");
            gtk_widget_set_no_show_all(g_notifications.notice, TRUE);
            gtk_box_pack_start(GTK_BOX(bar), g_notifications.notice, FALSE, FALSE, 0);
            return bar;
        }

        GtkWidget* build_sidebar() {
            GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
            gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
            gtk_widget_set_size_request(scroll, 210, -1);
            style(scroll, "tether-thread-pane");
            g_notifications.app_list = gtk_list_box_new();
            style(g_notifications.app_list, "tether-list");
            set_accessible_name(g_notifications.app_list, _("Apps"));
            g_signal_connect(g_notifications.app_list,
                             "row-selected",
                             G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer) {
                                 if (row)
                                     choose_app(static_cast<const char*>(g_object_get_data(G_OBJECT(row), "app_id")));
                             }),
                             nullptr);
            gtk_container_add(GTK_CONTAINER(scroll), g_notifications.app_list);
            gtk_widget_show(g_notifications.app_list);
            gtk_widget_set_no_show_all(scroll, TRUE);
            return scroll;
        }

    } // namespace

    void notifications_view_set_visible(bool visible) {
        // Opening the page reads nothing. It is asked for again as apps may have been installed since.
        if (visible)
            request_notifications();
    }

    void notifications_view_set_muted(const nlohmann::json& muted_apps) {
        std::set<std::string> muted;
        for (const auto& app : muted_apps)
            muted.insert(app.value("app_id", ""));
        if (muted == g_notifications.muted)
            return;
        g_notifications.muted = std::move(muted);
        if (g_notifications.list)
            gtk_list_box_invalidate_headers(GTK_LIST_BOX(g_notifications.list));
    }

    void notifications_view_on_unread(std::function<void(size_t)> on_unread) {
        g_notifications.on_unread = std::move(on_unread);
    }

    void notifications_view_focus_search() { gtk_widget_grab_focus(g_notifications.search); }

    bool notifications_view_handle_event(const nlohmann::json& event) {
        const std::string command = event.value("command", "");

        const auto update = g_notifications.inbox.handle(event);
        if (update != NotificationInbox::Update::Ignored) {
            if (update == NotificationInbox::Update::Reload)
                request_notifications();
            else
                refresh();
            if (g_notifications.on_unread)
                g_notifications.on_unread(g_notifications.inbox.unread());
            return true;
        }
        if (command == "bt_notification_dismissal" || command == "bt_notification_dismiss_result" ||
            command == "bt_notification_open_result") {
            const std::string problem = command == "bt_notification_dismissal"        ? dismissal_problem(event)
                                        : command == "bt_notification_dismiss_result" ? dismiss_result_text(event)
                                                                                      : open_problem(event);
            if (!problem.empty())
                set_status_main(problem);
            return true;
        }
        if (command == "bt_notification_action_result") {
            if (!event.value("success", false))
                set_status_main(_("The iPhone would not take the dismissal."));
            return true;
        }
        // The history reports these itself.
        if (command == "bt_notifications" || command == "bt_notification" || command == "bt_notification_removed")
            return true;
        if (command == "bt_connection_changed") {
            const bool ready = event.value("ancs_ready", false);
            // The daemon's reason names the actual next step, including the
            // toggle to enable on the phone, so it is shown verbatim.
            const std::string reason = event.value("ancs_reason", "");
            const std::string text = ready ? _("No notifications yet.")
                                           : (reason.empty() ? _("Notification mirroring is unavailable.") : reason);
            if (ready != g_notifications.ready || text != g_notifications.connection_text) {
                g_notifications.ready = ready;
                g_notifications.connection_text = text;
                refresh();
            }
            return false;
        }
        return false;
    }

    GtkWidget* notifications_view_new() {
        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        g_notifications.sidebar = build_sidebar();
        gtk_box_pack_start(GTK_BOX(root), g_notifications.sidebar, FALSE, FALSE, 0);
        GtkWidget* main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_pack_start(GTK_BOX(root), main, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(main), build_toolbar(), FALSE, FALSE, 0);

        g_notifications.stack = gtk_stack_new();
        gtk_box_pack_start(GTK_BOX(main), g_notifications.stack, TRUE, TRUE, 0);

        GtkWidget* status_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_valign(status_box, GTK_ALIGN_CENTER);
        style(status_box, "tether-empty");
        gtk_widget_set_halign(status_box, GTK_ALIGN_CENTER);
        GtkWidget* icon =
            gtk_image_new_from_icon_name("preferences-system-notifications-symbolic", GTK_ICON_SIZE_DIALOG);
        gtk_box_pack_start(GTK_BOX(status_box), icon, FALSE, FALSE, 0);
        g_notifications.status_label = gtk_label_new(g_notifications.connection_text.c_str());
        gtk_label_set_line_wrap(GTK_LABEL(g_notifications.status_label), TRUE);
        gtk_label_set_line_wrap_mode(GTK_LABEL(g_notifications.status_label), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_justify(GTK_LABEL(g_notifications.status_label), GTK_JUSTIFY_CENTER);
        gtk_style_context_add_class(gtk_widget_get_style_context(g_notifications.status_label), "muted");
        gtk_box_pack_start(GTK_BOX(status_box), g_notifications.status_label, FALSE, FALSE, 0);
        gtk_stack_add_named(GTK_STACK(g_notifications.stack), status_box, "status");

        GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        GtkWidget* feed = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        g_notifications.list = gtk_list_box_new();
        gtk_style_context_add_class(gtk_widget_get_style_context(g_notifications.list), "tether-feed");
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(g_notifications.list), GTK_SELECTION_NONE);
        gtk_list_box_set_header_func(GTK_LIST_BOX(g_notifications.list), update_header, nullptr, nullptr);
        // A click, or Enter on the focused card.
        g_signal_connect(
            g_notifications.list,
            "row-activated",
            G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer) { mark_read(row_data(row)->item.id); }),
            nullptr);
        gtk_box_pack_start(GTK_BOX(feed), g_notifications.list, FALSE, FALSE, 0);
        g_notifications.more = gtk_button_new_with_label(_("Show more"));
        gtk_widget_set_halign(g_notifications.more, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_bottom(g_notifications.more, 24);
        gtk_widget_set_no_show_all(g_notifications.more, TRUE);
        g_signal_connect(g_notifications.more,
                         "clicked",
                         G_CALLBACK(+[](GtkButton*, gpointer) {
                             g_notifications.shown += PAGE_SIZE;
                             refresh();
                         }),
                         nullptr);
        gtk_box_pack_start(GTK_BOX(feed), g_notifications.more, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(scroll), feed);
        gtk_stack_add_named(GTK_STACK(g_notifications.stack), scroll, "list");

        gtk_widget_show_all(g_notifications.stack);
        gtk_stack_set_visible_child_name(GTK_STACK(g_notifications.stack), "status");
        g_signal_connect(root, "size-allocate", G_CALLBACK(on_size_allocate), nullptr);
        return root;
    }

} // namespace tether::ui
