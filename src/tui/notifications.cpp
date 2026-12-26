#include "app.hpp"

#include <ctime>
#include <message_format.hpp>
#include <notification_inbox.hpp>
#include <set>
#include <tether/i18n.hpp>
#include <ui_text.hpp>

namespace tether::tui {

    namespace {

        class NotificationsPage : public Page {
        public:
            std::string title() const override {
                const size_t unread = inbox_.unread();
                return unread ? std::string(_("Notifications")) + " (" + std::to_string(unread) + ")"
                              : std::string(_("Notifications"));
            }

            void set_visible(bool visible) override {
                if (visible)
                    request();
            }

            std::vector<Row> list() override {
                std::vector<Row> rows;
                const int64_t now = std::time(nullptr);
                for (const auto* n : inbox_.select({.unread_only = unread_only_, .keep = selected_})) {
                    Row row;
                    row.text = (n->read ? "" : "● ") + n->app() + "\n  " + n->primary();
                    row.meta = ui::format_thread_time(n->timestamp, now);
                    row.bold = !n->read;
                    row.id = n->id;
                    row.selectable = true;
                    row.search = ui::fold(n->app() + " " + n->primary() + " " + n->secondary());
                    rows.push_back(row);
                }
                return rows;
            }

            void cursor_moved(const std::string& id) override { selected_ = id; }

            // Moving past a notification does not read it, Enter does.
            void open(const std::string& id) override {
                if (const ui::InboxItem* n = inbox_.find(id); n && !n->read)
                    app::send({{"command", "bt_notification_mark_read"}, {"ids", {id}}});
            }

            std::vector<Row> detail() override {
                std::vector<Row> rows;
                const ui::InboxItem* n = inbox_.find(selected_);
                if (!n) {
                    rows.push_back(text_row(inbox_.items().empty() ? status_ : "", Tone::Muted));
                    return rows;
                }
                Row header = heading(n->app());
                header.meta = ui::format_thread_time(n->timestamp, std::time(nullptr));
                rows.push_back(header);
                rows.push_back(blank_row());
                Row main = text_row(n->primary());
                main.bold = true;
                main.yank = main.text;
                rows.push_back(main);
                if (const std::string more = n->secondary(); !more.empty())
                    rows.push_back(text_row(more));
                if (!n->code.empty()) {
                    Row code = text_row(tr_format(_("Code: {}"), n->code));
                    code.bold = true;
                    code.yank = n->code;
                    rows.push_back(blank_row());
                    rows.push_back(code);
                }
                rows.push_back(blank_row());

                const std::string id = n->id;
                if (!n->open_with.empty())
                    rows.push_back(action_row(tr_format(_("Open {}"), n->open_with),
                                              [id] { app::send({{"command", "bt_notification_open"}, {"id", id}}); }));
                if (n->dismissing)
                    rows.push_back(text_row(_("Waiting for the iPhone…"), Tone::Muted));
                else if (n->can_dismiss)
                    rows.push_back(action_row(_("Dismiss on the iPhone"), [id] { dismiss(id); }));
                else if (n->on_phone == false && !n->sms_code)
                    rows.push_back(text_row(_("No longer on the iPhone"), Tone::Muted));
                rows.push_back(action_row(_("Remove from this computer"),
                                          [id] { app::send({{"command", "bt_notification_remove"}, {"ids", {id}}}); }));
                rows.push_back(action_row(n->read ? _("Mark as unread") : _("Mark as read"), [id, read = n->read] {
                    app::send({{"command", "bt_notification_mark_read"}, {"ids", {id}}, {"read", !read}});
                }));

                // Texts are muted with Messages, not from here.
                if (const std::string app_id = n->app_id; !app_id.empty() && !n->sms_code) {
                    const std::string app_name = n->app();
                    const bool muted = muted_.contains(app_id);
                    const std::string label =
                        muted ? tr_format(_("Unmute {}"), app_name) : tr_format(_("Mute {} popups"), app_name);
                    rows.push_back(action_row(label, [app_id, app_name, muted] {
                        app::send({{"command", "bt_mute_app"},
                                   {"app_id", app_id},
                                   {"app_name", app_name},
                                   {"muted", !muted}});
                        app::status(
                            tr_format(muted ? _("Popups from {} unmuted.") : _("Popups from {} muted."), app_name));
                    }));
                }
                rows.push_back(blank_row());
                rows.push_back(action_row(unread_only_ ? _("Show all notifications") : _("Show only unread"),
                                          [this] { unread_only_ = !unread_only_; }));
                rows.push_back(action_row(
                    _("Mark all read"), [] { app::send({{"command", "bt_notification_mark_read"}, {"all", true}}); }));
                rows.push_back(action_row(_("Clear all"), [] {
                    app::confirm(std::string(_("Clear all notifications?")) + "\n" +
                                     _("They are deleted from this computer. The iPhone keeps its copies."),
                                 [] { app::send({{"command", "bt_notification_clear"}}); });
                }));
                return rows;
            }

            bool action(const std::string& action) override {
                if (action == "delete") {
                    if (const ui::InboxItem* n = inbox_.find(selected_)) {
                        if (n->can_dismiss)
                            dismiss(n->id);
                        else
                            app::status(ui::dismissal_problem(
                                {{"reason", n->on_phone == false ? "not_on_phone" : "unsupported"}}));
                    }
                    return true;
                }
                if (action == "refresh") {
                    request();
                    return true;
                }
                return false;
            }

            bool handle_event(const json& event) override {
                const std::string command = event.value("command", "");
                if (command == "bt_status") {
                    muted_.clear();
                    for (const auto& app : event.value("muted_apps", json::array()))
                        muted_.insert(app.value("app_id", ""));
                    return false;
                }
                const auto update = inbox_.handle(event);
                if (update == ui::NotificationInbox::Update::Reload)
                    request();
                if (update != ui::NotificationInbox::Update::Ignored)
                    return true;
                if (command == "bt_notification_dismissal" || command == "bt_notification_dismiss_result" ||
                    command == "bt_notification_open_result") {
                    const std::string problem = command == "bt_notification_dismissal" ? ui::dismissal_problem(event)
                                                : command == "bt_notification_dismiss_result"
                                                    ? ui::dismiss_result_text(event)
                                                    : ui::open_problem(event);
                    if (!problem.empty())
                        app::status(problem);
                    return true;
                }
                if (command == "bt_notification_action_result") {
                    if (!event.value("success", false))
                        app::status(_("The iPhone would not take the dismissal."));
                    return true;
                }
                // The history reports these itself.
                if (command == "bt_notifications" || command == "bt_notification" ||
                    command == "bt_notification_removed")
                    return true;
                if (command == "bt_connection_changed") {
                    const bool ready = event.value("ancs_ready", false);
                    // The daemon's reason names the next step, so it is shown verbatim.
                    const std::string reason = event.value("ancs_reason", "");
                    status_ = ready ? _("No notifications yet.")
                                    : (reason.empty() ? _("Notification mirroring is unavailable.") : reason);
                    return false;
                }
                return false;
            }

        private:
            static void request() { app::send({{"command", "bt_notification_history"}}); }

            static void dismiss(const std::string& id) {
                app::send({{"command", "bt_notification_dismiss"}, {"ids", {id}}});
            }

            ui::NotificationInbox inbox_;
            std::set<std::string> muted_;
            std::string selected_;
            std::string status_ = _("Waiting for the iPhone.");
            bool unread_only_ = false;
        };

    } // namespace

    std::unique_ptr<Page> make_notifications_page() { return std::make_unique<NotificationsPage>(); }

} // namespace tether::tui
