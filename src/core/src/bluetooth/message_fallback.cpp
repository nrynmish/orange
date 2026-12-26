#include "tether/bluetooth/message_fallback.hpp"
#include "../strings.hpp"
#include "tether/bluetooth/bmessage.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace tether::bluetooth {

    namespace {

        // Long enough for MAP to be gone overnight.
        constexpr int64_t NOTICE_KEEP_SECONDS = 24 * 60 * 60;
        constexpr int64_t DELIVERED_KEEP_SECONDS = 10 * 60;
        constexpr size_t KEEP_MAX = 500;
        // Either copy can be cut short: the notification at MAX_BODY_LENGTH, a listing at the phone's own limit.
        // Below this length a shared beginning says nothing.
        constexpr size_t CUT_BODY_MIN = 40;

        enum class Match { None, Text, TextAndSender };

        bool same_text(const std::string& a, const std::string& b) {
            const auto& shorter = a.size() < b.size() ? a : b;
            const auto& longer = a.size() < b.size() ? b : a;
            return a == b || (shorter.size() >= CUT_BODY_MIN && longer.starts_with(shorter));
        }

        bool same_sender(const std::string& title, const std::vector<std::string>& senders) {
            const std::string wanted = lower(trim(title));
            if (wanted.empty())
                return false;
            const std::string suffix = tel_suffix(title);
            return std::any_of(senders.begin(), senders.end(), [&](const std::string& sender) {
                return lower(trim(sender)) == wanted || (!suffix.empty() && tel_suffix(sender) == suffix);
            });
        }

        Match match(const ancs::Notification& notification,
                    const std::vector<std::string>& senders,
                    const std::string& body,
                    int64_t timestamp) {
            // Both dates are the phone's own clock. A message without one is matched on its text.
            if (timestamp && std::abs(timestamp - notification.received) > FALLBACK_MATCH_SECONDS)
                return Match::None;
            // A listing flattens line breaks to spaces.
            const std::string shown = flatten(notification.body);
            const std::string text = flatten(body);
            const bool sender = same_sender(notification.title, senders);
            // With content mirroring off a notification says nothing, and a photo has no text over MAP. The
            // sender decides then, unless the notification does not name one either.
            if (shown.empty() || text.empty())
                return sender || (notification.title.empty() && shown.empty()) ? Match::Text : Match::None;
            if (!same_text(shown, text))
                return Match::None;
            return sender ? Match::TextAndSender : Match::Text;
        }

        // The best match in `items`, nearest in time among equals, or end().
        template <typename Items, typename Score, typename Distance>
        auto best(Items& items, Score score, Distance distance) {
            auto found = items.end();
            Match found_match = Match::None;
            for (auto it = items.begin(); it != items.end(); ++it) {
                const Match candidate = score(*it);
                if (candidate == Match::None || candidate < found_match)
                    continue;
                if (candidate == found_match && distance(*it) >= distance(*found))
                    continue;
                found = it;
                found_match = candidate;
            }
            return found;
        }

    } // namespace

    void MessageFallback::expire(int64_t now) {
        std::erase_if(notices_, [&](const Notice& n) { return now - n.arrived > NOTICE_KEEP_SECONDS; });
        std::erase_if(delivered_, [&](const Delivered& d) { return now - d.arrived > DELIVERED_KEEP_SECONDS; });
        while (notices_.size() > KEEP_MAX)
            notices_.pop_front();
        while (delivered_.size() > KEEP_MAX)
            delivered_.pop_front();
    }

    bool MessageFallback::notified(const ancs::Notification& notification, int64_t now) {
        std::lock_guard<std::mutex> lock(mutex_);
        expire(now);

        // The phone sends a notification again when it changes. UIDs start over with each ANCS session, so the
        // date is part of its identity.
        const auto known = std::find_if(notices_.begin(), notices_.end(), [&](const Notice& n) {
            return n.notification.uid == notification.uid && n.notification.received == notification.received;
        });
        if (known != notices_.end()) {
            known->notification = notification;
            return known->state == State::Shown;
        }

        Notice notice{.notification = notification, .arrived = now};
        const auto seen = best(
            delivered_,
            [&](const Delivered& d) { return match(notification, d.senders, d.body, d.timestamp); },
            [&](const Delivered& d) { return std::abs(d.timestamp - notification.received); });
        if (seen != delivered_.end()) {
            delivered_.erase(seen);
            notice.state = State::Settled;
        } else if (!serving_) {
            notice.state = State::Shown;
        }
        notices_.push_back(notice);
        return notice.state == State::Shown;
    }

    void MessageFallback::declined(const ancs::Notification& notification) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(notices_, [&](const Notice& n) {
            return n.notification.uid == notification.uid && n.notification.received == notification.received;
        });
    }

    bool MessageFallback::delivered(const Message& message, const std::vector<std::string>& senders, int64_t now) {
        std::lock_guard<std::mutex> lock(mutex_);
        expire(now);

        const auto notice = best(
            notices_,
            [&](const Notice& n) {
                return n.state == State::Settled ? Match::None
                                                 : match(n.notification, senders, message.body, message.timestamp);
            },
            [&](const Notice& n) { return std::abs(message.timestamp - n.notification.received); });
        if (notice == notices_.end()) {
            delivered_.push_back({senders, message.body, message.timestamp, now});
            return false;
        }
        const bool shown = notice->state == State::Shown;
        notice->state = State::Settled;
        if (shown)
            shown_handles_.insert(message.handle);
        return shown;
    }

    bool MessageFallback::already_shown(const std::string& handle) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return shown_handles_.contains(handle);
    }

    void MessageFallback::listed(int64_t began) {
        std::lock_guard<std::mutex> lock(mutex_);
        serving_ = true;
        shown_handles_.clear();
        // MAP had its chance at these. What it does not carry, such as a reaction, stays off the desktop as before.
        for (auto& notice : notices_)
            if (notice.state == State::Held && notice.arrived < began)
                notice.state = State::Settled;
    }

    std::vector<ancs::Notification> MessageFallback::unavailable() {
        std::lock_guard<std::mutex> lock(mutex_);
        serving_ = false;
        std::vector<ancs::Notification> held;
        for (auto& notice : notices_) {
            if (notice.state != State::Held)
                continue;
            notice.state = State::Shown;
            held.push_back(notice.notification);
        }
        return held;
    }

    void MessageFallback::withdrawn(uint32_t uid) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& notice : notices_)
            if (notice.state == State::Held && notice.notification.uid == uid)
                notice.state = State::Settled;
    }

} // namespace tether::bluetooth
