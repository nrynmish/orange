#include "notification_inbox.hpp"
#include "ui_text.hpp"

#include <algorithm>
#include <map>
#include <tether/i18n.hpp>

namespace tether::ui {

    namespace {

        bool flag(const nlohmann::json& j, const char* key) {
            const auto it = j.find(key);
            return it != j.end() && it->is_boolean() && it->get<bool>();
        }

        int64_t number(const nlohmann::json& j, const char* key) {
            const auto it = j.find(key);
            return it != j.end() && it->is_number_integer() ? it->get<int64_t>() : 0;
        }

        std::optional<InboxItem> parse(const nlohmann::json& j) {
            if (!j.is_object())
                return std::nullopt;
            InboxItem item;
            item.id = json_string(j, "id");
            if (item.id.empty())
                return std::nullopt;
            item.app_id = json_string(j, "app_id");
            item.app_name = json_string(j, "app_name");
            item.title = json_string(j, "title");
            item.subtitle = json_string(j, "subtitle");
            item.body = json_string(j, "body");
            item.category = static_cast<int>(number(j, "category"));
            item.timestamp = number(j, "timestamp");
            item.read = flag(j, "read");
            if (const auto it = j.find("on_phone"); it != j.end() && it->is_boolean())
                item.on_phone = it->get<bool>();
            item.can_dismiss = flag(j, "can_dismiss");
            item.dismissing = flag(j, "dismissing");
            item.open_with = json_string(j, "open_with");
            item.sms_code = json_string(j, "kind") == "sms_code";
            item.code = json_string(j, "code");
            return item;
        }

        const nlohmann::json& array_of(const nlohmann::json& j, const char* key) {
            static const nlohmann::json none = nlohmann::json::array();
            const auto it = j.find(key);
            return it != j.end() && it->is_array() ? *it : none;
        }

    } // namespace

    std::string InboxItem::app() const {
        if (sms_code)
            // TRANSLATORS: Heading for one-time passwords that arrived as text messages.
            return _("SMS codes (OTP)");
        return app_name.empty() ? app_id : app_name;
    }

    std::string InboxItem::primary() const {
        return !title.empty() ? title : (!body.empty() ? body : _("New notification"));
    }

    std::string InboxItem::secondary() const {
        std::string out = subtitle;
        if (!body.empty() && !title.empty())
            out += (out.empty() ? "" : "\n") + body;
        return out;
    }

    NotificationInbox::Update NotificationInbox::handle(const nlohmann::json& event) {
        const std::string command = json_string(event, "command");
        if (command == "bt_notification_history") {
            items_.clear();
            for (const auto& j : array_of(event, "notifications"))
                if (auto item = parse(j))
                    items_.push_back(std::move(*item));
            loaded_ = true;
        } else if (command == "bt_notification_history_changed") {
            unread_ = static_cast<size_t>(std::max<int64_t>(0, number(event, "unread")));
            if (flag(event, "reset"))
                return Update::Reload;
            // The list on its way includes this change.
            if (!loaded_)
                return Update::Changed;
            std::unordered_set<std::string> gone;
            for (const auto& id : array_of(event, "removed"))
                if (id.is_string())
                    gone.insert(id.get<std::string>());
            std::vector<InboxItem> changed;
            for (const auto& j : array_of(event, "changed")) {
                if (auto item = parse(j)) {
                    gone.insert(item->id);
                    changed.push_back(std::move(*item));
                }
            }
            std::erase_if(items_, [&](const InboxItem& item) { return gone.contains(item.id); });
            // In front, so of two from the same second the later arrival comes first.
            items_.insert(
                items_.begin(), std::make_move_iterator(changed.rbegin()), std::make_move_iterator(changed.rend()));
        } else {
            return Update::Ignored;
        }
        std::stable_sort(items_.begin(), items_.end(), [](const InboxItem& a, const InboxItem& b) {
            return a.timestamp > b.timestamp;
        });
        unread_ = static_cast<size_t>(std::max<int64_t>(0, number(event, "unread")));
        return Update::Changed;
    }

    const InboxItem* NotificationInbox::find(const std::string& id) const {
        const auto it =
            std::find_if(items_.begin(), items_.end(), [&](const InboxItem& item) { return item.id == id; });
        return it == items_.end() ? nullptr : &*it;
    }

    std::vector<InboxApp> NotificationInbox::apps() const {
        std::map<std::string, InboxApp> by_id;
        for (const auto& item : items_) {
            const auto [at, first] = by_id.try_emplace(item.app_id);
            InboxApp& app = at->second;
            if (first) {
                app.app_id = item.app_id;
                app.name = item.app();
                app.category = item.category;
            }
            ++app.total;
            app.unread += item.read ? 0 : 1;
        }
        std::vector<InboxApp> out;
        for (auto& [id, app] : by_id)
            out.push_back(std::move(app));
        std::stable_sort(
            out.begin(), out.end(), [](const InboxApp& a, const InboxApp& b) { return fold(a.name) < fold(b.name); });
        return out;
    }

    std::vector<const InboxItem*> NotificationInbox::select(const InboxFilter& filter) const {
        const std::string wanted = fold(filter.search);
        std::map<std::string, size_t> group;
        std::vector<const InboxItem*> out;
        for (const auto& item : items_) {
            if (!filter.app_id.empty() && item.app_id != filter.app_id)
                continue;
            if (filter.unread_only && item.read && item.id != filter.keep)
                continue;
            if (!wanted.empty() &&
                fold(item.app() + "\n" + item.title + "\n" + item.subtitle + "\n" + item.body + "\n" + item.code)
                        .find(wanted) == std::string::npos)
                continue;
            group.try_emplace(item.app_id, group.size());
            out.push_back(&item);
        }
        std::stable_sort(out.begin(), out.end(), [&](const InboxItem* a, const InboxItem* b) {
            return group[a->app_id] < group[b->app_id];
        });
        return out;
    }

    std::string dismissal_problem(const nlohmann::json& outcome) {
        const std::string reason = json_string(outcome, "reason");
        if (json_string(outcome, "state") == "unconfirmed")
            return _("The iPhone did not confirm the dismissal. The notification may still be there.");
        if (reason == "unsupported")
            return _("The iPhone does not allow this notification to be dismissed from here.");
        if (reason == "not_connected")
            return _("The iPhone is not connected for notifications.");
        if (reason == "stale")
            return _("The iPhone has not listed this notification since it reconnected.");
        if (reason == "not_on_phone")
            return _("This notification is no longer on the iPhone.");
        if (reason == "busy")
            return _("Too many requests are waiting for the iPhone. Try again.");
        return reason.empty() ? std::string{} : std::string(_("The iPhone would not take the dismissal."));
    }

    std::string dismiss_result_text(const nlohmann::json& result) {
        const auto& refused = array_of(result, "refused");
        if (refused.empty())
            return {};
        const std::string why = dismissal_problem(refused.front());
        if (refused.size() == 1)
            return why;
        const int count = static_cast<int>(refused.size());
        return tr_format(P_("{} notification was not dismissed.", "{} notifications were not dismissed.", count),
                         count) +
               " " + why;
    }

    std::string open_problem(const nlohmann::json& result) {
        if (flag(result, "success"))
            return {};
        if (json_string(result, "reason") == "no_app")
            return _("No matching app is installed on this computer.");
        return _("The app could not be opened.");
    }

} // namespace tether::ui
