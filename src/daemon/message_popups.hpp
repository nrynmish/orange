#pragma once

#include "notification.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <tether/bluetooth/ancs/notifications.hpp>
#include <tether/bluetooth/message_fallback.hpp>
#include <tether/bluetooth/messages.hpp>
#include <vector>

namespace tether {

    // The desktop popup an incoming MAP message earns, or nothing when it is
    // outgoing, already read, or from a thread the user has hidden. `otp` is the
    // code found in it, which lets a popup through that would otherwise be held back.
    std::optional<NotificationSpec> message_popup(const bluetooth::Message& message, const std::string& otp);

    // The desktop popup a mirrored app notification earns, or nothing when the app
    // is muted or its messages are announced over MAP instead.
    std::optional<NotificationSpec> notification_popup(const bluetooth::ancs::Notification& notification,
                                                       const std::string& otp);

    // The popup a Messages notification earns when MAP is not there to announce the text, or nothing when it is
    // from a thread the user has hidden. It offers no reply, which needs MAP.
    std::optional<NotificationSpec> message_fallback_popup(const bluetooth::ancs::Notification& notification,
                                                           const std::string& otp);

    // Shows a mirrored notification, or leaves it to MAP when it is a text MAP is there to announce.
    void announce_notification(DesktopNotifier& notifier,
                               bluetooth::MessageFallback& fallback,
                               const bluetooth::ancs::Notification& notification,
                               const std::string& otp);

    // Shows a MAP message, unless its notification has been shown already. A backfilled one is only noted
    // here: announce_missed_messages() shows those.
    void announce_message(DesktopNotifier& notifier,
                          bluetooth::MessageFallback& fallback,
                          const bluetooth::Message& message,
                          const std::string& otp,
                          bool backfill);

    // Files a MAP message in the notification history if it delivers a one-time code. Messages keeps it as well.
    void keep_text_code(const bluetooth::Message& message);

    // Follows ConnectionManager::MapFn, showing the texts MAP went away without delivering.
    void follow_map(DesktopNotifier& notifier, bluetooth::MessageFallback& fallback, std::optional<int64_t> listed_at);

    // Announces what a reconnect found on the phone that is still unread there:
    // a popup each for a few, one summary for more. Leaves out what `fallback` has shown.
    void announce_missed_messages(DesktopNotifier& notifier,
                                  const bluetooth::MessageFallback& fallback,
                                  const std::vector<bluetooth::Message>& messages,
                                  std::optional<int64_t> newest_known);

} // namespace tether
