#include "message_popups.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <mutex>
#include <tether/app_icons.hpp>
#include <tether/bluetooth/ancs/notifications.hpp>
#include <tether/bluetooth/ancs/protocol.hpp>
#include <tether/bluetooth/bmessage.hpp>
#include <tether/bluetooth/catch_up.hpp>
#include <tether/bluetooth/config.hpp>
#include <tether/bluetooth/connection.hpp>
#include <tether/bluetooth/contacts.hpp>
#include <tether/bluetooth/notification_history.hpp>
#include <tether/bluetooth/removed_threads.hpp>
#include <tether/i18n.hpp>
#include <tether/net.hpp>
#include <tether/otp.hpp>
#include <unordered_map>

namespace tether {

    namespace {

        // Conversations named in a summary before the rest are only counted.
        constexpr size_t SUMMARY_NAMES_MAX = 3;

        std::vector<std::string> messages_icons(bool app_icons_enabled) {
            bluetooth::ancs::Notification as_notification;
            as_notification.app_id = bluetooth::ancs::APP_ID_MESSAGES;
            if (app_icons_enabled)
                as_notification.icon_file = app_icons::cached_icon(as_notification.app_id);
            return bluetooth::ancs::icon_candidates(as_notification);
        }

        std::string sender_label(const bluetooth::Message& message) {
            std::string who;
            {
                std::lock_guard<std::mutex> lock(bluetooth::message_store_mutex());
                who = bluetooth::contact_store().name_for(message.thread_key);
            }
            if (who.empty())
                who = message.peer_name.empty() ? message.peer_address : message.peer_name;
            return who.empty() ? "iPhone" : who;
        }

        // "Mom, Alex and Sam", or "Mom, Alex, Sam and 2 others" past the cap.
        std::string summary_body(const std::vector<bluetooth::Message>& threads) {
            std::vector<std::string> names;
            for (size_t i = 0; i < threads.size() && i < SUMMARY_NAMES_MAX; ++i)
                names.push_back(sender_label(threads[i]));

            std::string listed;
            const bool has_others = threads.size() > names.size();
            const size_t joined = has_others ? names.size() : names.size() - 1;
            for (size_t i = 0; i < joined; ++i)
                listed += (i ? ", " : "") + names[i];

            if (has_others) {
                const size_t others = threads.size() - names.size();
                return tr_format(P_("{0} and {1} other", "{0} and {1} others", others), listed, others);
            }
            if (listed.empty())
                return names.front();
            return tr_format(_("{0} and {1}"), listed, names.back());
        }

        // The thread a Messages notification's title names, or empty when it is a name no single contact has.
        std::string thread_for_title(const std::string& title) {
            if (title.find('@') != std::string::npos)
                return bluetooth::thread_key_for({.email = title});
            const bool letters =
                std::any_of(title.begin(), title.end(), [](unsigned char c) { return std::isalpha(c) != 0; });
            if (!letters && !bluetooth::normalize_phone(title).empty())
                return bluetooth::thread_key_for({.tel = title});
            std::lock_guard<std::mutex> lock(bluetooth::message_store_mutex());
            const auto addresses = bluetooth::contact_store().addresses_for_name(title);
            return addresses.size() == 1 ? addresses.front() : std::string{};
        }

        // Whether the user keeps this sender's texts off the desktop, or removed the thread after `message`.
        bool keeps_quiet(const bluetooth::Message& message, bool hide_unknown, bool& unknown) {
            std::lock_guard<std::mutex> lock(bluetooth::message_store_mutex());
            const auto& removed = bluetooth::removed_threads();
            if (hide_unknown) {
                const auto thread = bluetooth::message_store().messages(
                    message.thread_key, 200, [&removed](const auto& m) { return !removed.hides(m); });
                const bool replied =
                    std::any_of(thread.begin(), thread.end(), [](const auto& m) { return m.outgoing; });
                unknown = bluetooth::contact_store().is_unknown_sender(message.thread_key, replied);
            }
            return removed.hides(message) || (unknown && !bluetooth::is_short_code(message.thread_key));
        }

        NotificationSpec mirrored_popup(const bluetooth::ancs::Notification& notification, const std::string& otp) {
            const std::string title = notification.title.empty() ? notification.app_name : notification.title;
            // Some apps put the whole notification in the subtitle and leave the message empty.
            const std::string body = notification.body.empty() ? notification.subtitle : notification.body;
            return NotificationSpec{.app_name = notification.app_name,
                                    .summary = title.empty() ? "iPhone" : title,
                                    .body = popup_previews_enabled() ? body : std::string{},
                                    .icons = bluetooth::ancs::icon_candidates(notification),
                                    .quiet = notification.silent,
                                    .otp_code = otp,
                                    .app_id = notification.app_id,
                                    .ancs_uid = notification.uid,
                                    .clearable = bluetooth::ancs::clears_on_dismiss(notification)};
        }

        std::optional<NotificationSpec> popup_for(const bluetooth::Message& message,
                                                  const std::string& otp,
                                                  bool hide_unknown,
                                                  bool app_icons_enabled) {
            if (message.outgoing || message.read)
                return std::nullopt;

            bool unknown = false;
            // hidden sender still pops up with a code,
            if (keeps_quiet(message, hide_unknown, unknown) && otp.empty())
                return std::nullopt;

            // The reply action is only offered for a thread that has a route back.
            bluetooth::Recipient recipient;
            std::string reply_error;
            const bool repliable =
                !unknown && bluetooth::recipient_from_thread_key(message.thread_key, recipient, reply_error);
            return NotificationSpec{.app_name = _("Messages"),
                                    .summary = sender_label(message),
                                    .body = popup_previews_enabled() ? message.body : std::string{},
                                    .icons = messages_icons(app_icons_enabled),
                                    .reply_thread = repliable ? message.thread_key : std::string{},
                                    .otp_code = otp,
                                    .app_id = bluetooth::ancs::APP_ID_MESSAGES,
                                    .read_handle = message.handle};
        }

    } // namespace

    std::optional<NotificationSpec> message_popup(const bluetooth::Message& message, const std::string& otp) {
        const auto config = bluetooth::load_config();
        return popup_for(message, otp, config.hide_unknown_senders, config.app_icons_enabled);
    }

    std::optional<NotificationSpec> notification_popup(const bluetooth::ancs::Notification& notification,
                                                       const std::string& otp) {
        // Messages already arrive over MAP with read state that stays
        // in sync, so a popup here would be the second copy.
        if (!bluetooth::ancs::should_show_desktop_popup(notification) ||
            bluetooth::load_config().muted_apps.contains(notification.app_id))
            return std::nullopt;

        return mirrored_popup(notification, otp);
    }

    std::optional<NotificationSpec> message_fallback_popup(const bluetooth::ancs::Notification& notification,
                                                           const std::string& otp) {
        const auto config = bluetooth::load_config();
        if (notification.pre_existing || config.muted_apps.contains(notification.app_id))
            return std::nullopt;

        bluetooth::Message message;
        message.thread_key = thread_for_title(notification.title);
        message.timestamp = notification.received;
        bool unknown = false;
        if (!message.thread_key.empty() && otp.empty() && keeps_quiet(message, config.hide_unknown_senders, unknown))
            return std::nullopt;
        return mirrored_popup(notification, otp);
    }

    static void show_fallback(DesktopNotifier& notifier,
                              bluetooth::MessageFallback& fallback,
                              const bluetooth::ancs::Notification& notification,
                              const std::string& otp) {
        if (auto popup = message_fallback_popup(notification, otp))
            notifier.notify(*popup);
        else
            fallback.declined(notification);
    }

    void announce_notification(DesktopNotifier& notifier,
                               bluetooth::MessageFallback& fallback,
                               const bluetooth::ancs::Notification& notification,
                               const std::string& otp) {
        if (notification.app_id != bluetooth::ancs::APP_ID_MESSAGES) {
            if (auto popup = notification_popup(notification, otp))
                notifier.notify(*popup);
        } else if (!notification.pre_existing &&
                   fallback.notified(notification, static_cast<int64_t>(std::time(nullptr)))) {
            show_fallback(notifier, fallback, notification, otp);
        }
    }

    void announce_message(DesktopNotifier& notifier,
                          bluetooth::MessageFallback& fallback,
                          const bluetooth::Message& message,
                          const std::string& otp,
                          bool backfill) {
        if (!message.outgoing && fallback.delivered(message,
                                                    {sender_label(message), message.peer_name, message.peer_address},
                                                    static_cast<int64_t>(std::time(nullptr))))
            return;
        if (backfill)
            return;
        if (auto popup = message_popup(message, otp))
            notifier.notify(*popup);
    }

    void keep_text_code(const bluetooth::Message& message) {
        if (!bluetooth::g_notification_history || message.outgoing)
            return;
        {
            // Older than the removal of its conversation, so only a message the phone listed again.
            std::lock_guard<std::mutex> lock(bluetooth::message_store_mutex());
            if (bluetooth::removed_threads().hides(message))
                return;
        }
        bluetooth::g_notification_history->add_text(message, sender_label(message));
    }

    void follow_map(DesktopNotifier& notifier, bluetooth::MessageFallback& fallback, std::optional<int64_t> listed_at) {
        if (listed_at) {
            fallback.listed(*listed_at);
            return;
        }
        for (const auto& held : fallback.unavailable())
            show_fallback(notifier, fallback, held, otp_extract(held.title + "\n" + held.subtitle + "\n" + held.body));
    }

    void announce_missed_messages(DesktopNotifier& notifier,
                                  const bluetooth::MessageFallback& fallback,
                                  const std::vector<bluetooth::Message>& messages,
                                  std::optional<int64_t> newest_known) {
        const auto config = bluetooth::load_config();
        if (!config.desktop_popups_enabled)
            return;

        // A code that arrived while the phone was away has most likely expired,
        // so it neither lets a hidden thread through nor offers a copy action.
        const std::string no_code;
        // The popup each eligible message earns, kept by its handle so the
        // per-message branch below does not look the sender up a second time.
        std::vector<bluetooth::Message> missed;
        std::unordered_map<std::string, NotificationSpec> popups;
        for (const auto& message : messages) {
            if (fallback.already_shown(message.handle))
                continue;
            if (auto popup = popup_for(message, no_code, config.hide_unknown_senders, config.app_icons_enabled)) {
                popups.emplace(message.handle, std::move(*popup));
                missed.push_back(message);
            }
        }

        const auto plan = bluetooth::plan_catch_up(std::move(missed), newest_known);
        if (const auto* each = std::get_if<bluetooth::CatchUpEach>(&plan)) {
            for (const auto& message : each->messages)
                if (const auto found = popups.find(message.handle); found != popups.end())
                    notifier.notify(found->second);
            return;
        }

        const auto& summary = std::get<bluetooth::CatchUpSummary>(plan);
        notifier.notify({.app_name = _("Messages"),
                         .summary = tr_format(P_("{} new message", "{} new messages", summary.count), summary.count),
                         .body = summary_body(summary.threads),
                         .icons = messages_icons(config.app_icons_enabled)});
    }

} // namespace tether
