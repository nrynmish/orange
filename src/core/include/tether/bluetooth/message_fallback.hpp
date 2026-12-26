#pragma once

#include "tether/bluetooth/ancs/notifications.hpp"
#include "tether/bluetooth/messages.hpp"

#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace tether::bluetooth {

    // How far apart the phone may date a message and its notification.
    inline constexpr int64_t FALLBACK_MATCH_SECONDS = 120;

    // Decides which of the two copies of a text the desktop shows.
    //
    // The phone reports every text twice: over MAP, which has read state and a reply route, and as a Messages
    // notification over ANCS. MAP's copy is preferred, but MAP can stop answering while still looking connected.
    // So a notification that arrives while MAP is serving is held until a listing begun after it succeeds, and
    // handed back if MAP goes away first. While MAP is not serving, notifications are shown as they come, and
    // the same text is recognized when MAP returns with it.
    class MessageFallback {
    public:
        // A Messages notification arrived. True when its popup should be shown now.
        bool notified(const ancs::Notification& notification, int64_t now);

        // What notified() or unavailable() handed out was not shown after all, so MAP's copy still decides.
        void declined(const ancs::Notification& notification);

        // MAP delivered an incoming message. `senders` are the names and addresses its sender may appear under.
        // True when its notification has already been shown.
        bool delivered(const Message& message, const std::vector<std::string>& senders, int64_t now);

        // Whether delivered() found this message already shown, until the listing it came from is done.
        bool already_shown(const std::string& handle) const;

        // MAP answered a listing begun at `began` and every message in it has been through delivered().
        void listed(int64_t began);

        // No MAP session is serving. Returns the notifications that were held for it, oldest first.
        std::vector<ancs::Notification> unavailable();

        // The notification was cleared on the phone. A held one is no longer worth showing.
        void withdrawn(uint32_t uid);

    private:
        enum class State { Held, Shown, Settled };
        struct Notice {
            ancs::Notification notification;
            int64_t arrived = 0;
            State state = State::Held;
        };
        struct Delivered {
            std::vector<std::string> senders;
            std::string body;
            int64_t timestamp = 0;
            int64_t arrived = 0;
        };

        void expire(int64_t now);

        mutable std::mutex mutex_;
        // Whether a listing has succeeded on the current session. An open session alone proves nothing.
        bool serving_ = false;
        std::deque<Notice> notices_;
        // Messages MAP delivered before their notification arrived.
        std::deque<Delivered> delivered_;
        std::set<std::string> shown_handles_;
    };

} // namespace tether::bluetooth
