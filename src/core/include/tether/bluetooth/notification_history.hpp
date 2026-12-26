#pragma once

#include "tether/bluetooth/ancs/notifications.hpp"
#include "tether/bluetooth/messages.hpp"
#include "tether/otp_classifier.hpp"
#include "tether/secret_store.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The notification centre: what the iPhone showed, kept across reconnects and restarts under ids of our own.
//
// An ANCS uid only means something within one session, so it is never stored. A replayed notification finds its
// record again by app, content and delivery time instead.
//
// Texts stay in Messages, except that one delivering a one-time code gets a record here as well. It can arrive as a
// MAP message, as a Messages notification, or both, and is one record either way.
namespace tether::bluetooth {

    inline constexpr size_t HISTORY_MAX_NOTIFICATIONS = 1000;
    inline constexpr int64_t HISTORY_MAX_AGE_SECONDS = 30LL * 24 * 3600;

    // Dismissals the phone has been sent and not confirmed. The rest wait, so clearing a full list neither overruns
    // the ANCS queue nor starves the notifications arriving meanwhile.
    inline constexpr size_t DISMISS_BATCH = 8;
    // How long the phone has to report the notification gone.
    inline constexpr int DISMISS_CONFIRM_SECONDS = 15;
    // How long a dismissal may wait for its turn while the queue does not move.
    inline constexpr int DISMISS_QUEUE_SECONDS = 60;
    // How long after a new session's first notification its replay counts as over.
    inline constexpr int REPLAY_SETTLE_SECONDS = 60;

    // Where the history is kept: sealed under Encrypted, readable under Plaintext.
    std::string history_path(Retention mode);

    enum class OnPhone { Unknown, Present, Gone };

    struct HistoryRecord {
        std::string id;
        std::string app_id;
        std::string app_name;
        std::string title;
        std::string subtitle;
        std::string body;
        ancs::CategoryId category = ancs::CategoryId::Other;
        // When the phone says it was delivered, or when it arrived here if the phone did not say.
        int64_t timestamp = 0;
        bool dated = true;
        int64_t arrived = 0;
        bool silent = false;
        bool positive_action = false;
        bool negative_action = false;
        bool read = false;
        OnPhone on_phone = OnPhone::Unknown;

        // A text with a one-time code. `title` is its sender, and `on_phone` is about its notification.
        bool text = false;
        std::string code;
        // Empty while only the notification has arrived.
        std::string address;
        std::string handle;

        bool operator==(const HistoryRecord&) const = default;
    };

    class NotificationHistory {
    public:
        struct Hooks {
            // Receives every event for local clients, in order.
            std::function<void(const nlohmann::json&)> publish;
            // Hands one dismissal to the ANCS client.
            std::function<ancs::DismissRequest(uint32_t uid, uint64_t session)> dismiss;
            // The installed Linux app for an iPhone app, or empty.
            std::function<std::string(const std::string& app_id)> app_for;
            std::function<bool(const std::string& app_id)> open_app;
            // Asks for tick() once a second until needs_tick() is false.
            std::function<void()> schedule;
            // Wall clock, in seconds. Unset uses the system's.
            std::function<int64_t()> now;
        };

        explicit NotificationHistory(Hooks hooks);

        NotificationHistory(const NotificationHistory&) = delete;
        NotificationHistory& operator=(const NotificationHistory&) = delete;

        // Applies the retention setting at start-up. An encrypted history is loaded on first use instead, as asking
        // the wallet for the key can take long. Without a key it runs from memory until the wallet opens.
        void open();

        // From the ANCS client.
        void add(const ancs::Notification& notification);
        // From MAP, with the name to show for the sender. Kept only if the message delivers a one-time code. A message
        // delivered again finds its record, or the mark it left when it was removed.
        OtpVerdict add_text(const Message& message, const std::string& sender);
        // The phone reported the notification gone.
        void removed_on_phone(uint32_t uid, uint64_t session);
        void app_named(const std::string& app_id, const std::string& name);

        // Follows secret::retention() after the user changed it. None deletes everything.
        void retention_changed();

        // Which records a command is about: named ones, one app's, or all.
        struct Selection {
            std::vector<std::string> ids;
            std::string app_id;
            bool all = false;
        };

        // Calls `reply` with the bt_notification_history payload, before any later change is published.
        void list(size_t limit, const std::function<void(const nlohmann::json&)>& reply);
        size_t mark_read(const Selection& which, bool read);
        // Local only; the phone keeps its copy, and a replay of it does not bring the record back.
        size_t remove(const Selection& which);
        // Asks the phone to dismiss. Returns what was accepted and what was refused; the outcome of the accepted
        // ones follows as bt_notification_dismissal events.
        nlohmann::json dismiss(const Selection& which);
        // Opens the Linux counterpart of the notification's app and marks the record read.
        nlohmann::json open_app(const std::string& id);

        void tick();
        bool needs_tick() const;

        std::vector<HistoryRecord> records() const;

    private:
        struct Entry {
            HistoryRecord record;
            // Removed here while the phone may still replay it: only what recognises it is kept.
            bool hidden = false;
            // Digest of app and content, or of code and content for a text, and whether there was no content.
            std::string print;
            bool blank = false;
            // Set while the notification is part of the current session.
            std::optional<uint32_t> uid;
            // Was on the phone last session and has not been replayed in this one yet.
            bool awaiting_replay = false;
            // Gone because a replay did not bring it, not because the phone said so. A replay cut short looks the
            // same, so the next one may still bring it.
            bool presumed_gone = false;
        };

        struct Dismissal {
            std::string id;
            uint32_t uid = 0;
            uint64_t session = 0;
            bool sent = false;
            int64_t deadline = 0;
        };

        int64_t now() const;
        nlohmann::json to_json(const Entry& entry) const;
        size_t unread() const;
        void publish_change(const std::vector<std::string>& changed, const std::vector<std::string>& removed);
        void publish_reset();
        void publish_dismissal(const std::string& id, const char* state, const char* reason = "");

        Entry* find(const std::string& id);
        const Entry* find(const std::string& id) const;
        Entry* find_uid(uint32_t uid);
        Entry* find_replayed(const Entry& incoming, bool pre_existing);
        // The same text, whichever way each of the two came.
        static bool same_text(const Entry& a, const Entry& b);
        Entry* find_text(const Entry& incoming);
        void file_text(Entry incoming);
        // Applies the limits, then stores and publishes one added or updated record.
        void commit(const std::string& id, std::vector<std::string> removed);
        std::vector<std::string> prune();

        void begin_session(uint64_t session);
        void finish_replay(std::vector<std::string>& changed);
        void settle_dismissal(const std::string& id, const char* state, const char* reason = "");
        // Sends what fits. Returns what could not be sent at all, with the reason.
        std::vector<std::pair<std::string, std::string>> pump_dismissals();
        bool dismissing(const std::string& id) const;

        // Brings memory and disk in line with the retention setting. False while nothing may be written.
        bool ensure_open();
        bool load(Retention mode, std::vector<Entry>& out, std::vector<std::string>& unreadable) const;
        void merge(std::vector<Entry> stored);
        static nlohmann::json stored_line(const Entry& entry);
        void store(const std::vector<std::string>& changed, const std::vector<std::string>& removed);
        bool rewrite();

        Hooks hooks_;
        mutable std::mutex mutex_;
        // Oldest arrival first.
        std::vector<Entry> entries_;
        uint64_t session_ = 0;
        int64_t replay_settles_ = 0;
        std::deque<Dismissal> dismissals_;
        mutable std::map<std::string, std::string> linux_apps_;

        // The mode whose file entries_ was merged with. Unset while nothing could be loaded.
        std::optional<Retention> opened_;
        // Lines that could not be read, kept as they are.
        std::vector<std::string> unreadable_;
        size_t superseded_lines_ = 0;
        bool stale_file_ = false;
    };

    extern NotificationHistory* g_notification_history;

} // namespace tether::bluetooth
