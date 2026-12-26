#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

// The daemon's notification history as a front end holds it. No toolkit headers.
namespace tether::ui {

    struct InboxItem {
        std::string id;
        std::string app_id;
        std::string app_name;
        std::string title;
        std::string subtitle;
        std::string body;
        int category = 0;
        int64_t timestamp = 0;
        bool read = false;
        // Unset while it is not known.
        std::optional<bool> on_phone;
        bool can_dismiss = false;
        // Sent to the phone, which has not confirmed it yet.
        bool dismissing = false;
        // Name of the Linux app that can be opened, or empty.
        std::string open_with;
        // A text with a one-time code, whose conversation is in Messages. `title` is the sender.
        bool sms_code = false;
        std::string code;

        // With content mirroring off only the app is known, and the first line says so.
        std::string primary() const;
        // What is left after the first line claimed one of them.
        std::string secondary() const;
        // What it is grouped under. Codes sent by text are named apart from the conversations in Messages.
        std::string app() const;

        bool operator==(const InboxItem&) const = default;
    };

    struct InboxApp {
        std::string app_id;
        std::string name;
        int category = 0;
        size_t total = 0;
        size_t unread = 0;

        bool operator==(const InboxApp&) const = default;
    };

    struct InboxFilter {
        // Empty for every app.
        std::string app_id;
        bool unread_only = false;
        std::string search;
        // Stays listed under unread_only although it was just read, so the open one does not vanish.
        std::string keep;
    };

    class NotificationInbox {
    public:
        enum class Update {
            Ignored,
            Changed,
            // Everything may have changed: ask for the list again.
            Reload,
        };

        // Takes bt_notification_history and bt_notification_history_changed.
        Update handle(const nlohmann::json& event);

        // Newest first.
        const std::vector<InboxItem>& items() const { return items_; }
        const InboxItem* find(const std::string& id) const;
        size_t unread() const { return unread_; }
        // Whether a list has arrived yet.
        bool loaded() const { return loaded_; }

        // Every app with a notification, by name.
        std::vector<InboxApp> apps() const;
        // The matching items grouped by app: the app heard from last comes first, and each is newest first.
        std::vector<const InboxItem*> select(const InboxFilter& filter) const;

    private:
        std::vector<InboxItem> items_;
        size_t unread_ = 0;
        bool loaded_ = false;
    };

    // Why the phone did not dismiss a notification, for a bt_notification_dismissal event or one entry of a
    // bt_notification_dismiss_result's "refused". Empty when nothing went wrong.
    std::string dismissal_problem(const nlohmann::json& outcome);

    // One sentence for a whole bt_notification_dismiss_result, or empty when nothing was refused.
    std::string dismiss_result_text(const nlohmann::json& result);

    // Why a bt_notification_open_result failed, or empty.
    std::string open_problem(const nlohmann::json& result);

} // namespace tether::ui
