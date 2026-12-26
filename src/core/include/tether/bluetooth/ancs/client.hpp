#pragma once

#include "tether/bluetooth/ancs/notifications.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tether::bluetooth {
    class BluezMonitor;
}

namespace tether::bluetooth::ancs {

    // How often to retry discovery, subscription and the readiness probe.
    inline constexpr int ANCS_RETRY_SECONDS = 5;

    // Ceilings the retries back off to while nothing changes. A link coming up starts them over, so these only bound
    // how late a change nobody reported is noticed.
    inline constexpr int ANCS_RETRY_MAX_SECONDS = 60;
    inline constexpr int ANCS_PROBE_MAX_SECONDS = 20;

    // What the GLib thread may buffer for a tick() held up in a D-Bus call. A replay of a full Notification Center is
    // a few hundred packets.
    inline constexpr size_t MAX_BUFFERED_PACKETS = 2048;

    // Doubles from ANCS_RETRY_SECONDS up to a ceiling.
    class RetryBackoff {
    public:
        explicit RetryBackoff(int ceiling) : ceiling_(ceiling) {}
        // Seconds until the next attempt.
        int next() {
            const int wait = wait_;
            wait_ = std::min(wait_ * 2, ceiling_);
            return wait;
        }
        void reset() { wait_ = ANCS_RETRY_SECONDS; }

    private:
        int ceiling_;
        int wait_ = ANCS_RETRY_SECONDS;
    };

    // Appends a packet, dropping the oldest at MAX_BUFFERED_PACKETS. False when one was dropped.
    bool buffer_packet(std::deque<std::vector<uint8_t>>& queue, std::vector<uint8_t> packet);

    // How often a live subscription is re-confirmed against BlueZ.
    inline constexpr int ANCS_VERIFY_SECONDS = 30;

    // Defined in client.cpp.
    struct AncsClientState;

    // GATT client for Apple's notification service.
    //
    // Everything here is driven from one thread by tick(). BlueZ delivers
    // characteristic values on the GLib thread, which only buffers the bytes;
    // the sequencer and all D-Bus writes stay on the caller's thread, so no ANCS
    // state is touched from two places at once.
    class AncsClient {
    public:
        using NotificationFn = std::function<void(const Notification&)>;
        using WithdrawFn = std::function<void(uint32_t uid)>;
        // Reported when readiness changes; `reason` is shown to the user.
        using StatusFn = std::function<void(bool ready, const std::string& reason)>;
        using RemovedFn = std::function<void(uint32_t uid, uint64_t session)>;
        using AppNameFn = std::function<void(const std::string& app_id, const std::string& name)>;

        AncsClient(BluezMonitor& monitor, NotificationFn on_notification, WithdrawFn on_withdraw, StatusFn on_status);
        ~AncsClient();

        AncsClient(const AncsClient&) = delete;
        AncsClient& operator=(const AncsClient&) = delete;

        // The BlueZ object path of the connected iPhone, or empty when LE drops.
        void set_device(const std::string& device_path);

        // Whether to ask for notification contents or only which app sent them.
        void set_content_enabled(bool enabled);

        // Whether to fetch each app's icon and hold a popup briefly until it is ready.
        void set_app_icons_enabled(bool enabled);

        // Ends a live subscription so the next tick resubscribes on whatever link
        // is up then. No-op when not subscribed.
        void drop_session(const std::string& reason);

        // A link to the phone came up: retry now rather than when the backoff says.
        void link_changed();

        void tick(int64_t now);

        // Processes what has arrived since the last tick (replies, notifications, queued actions) and sends the
        // next request, without the rest of tick(). Same thread as tick().
        void pump(int64_t now);

        // Called from any thread when something arrives that pump() should process. Set before the first tick.
        void set_inbox_wake(std::function<void()> wake);

        // `on_removed` hears only what the phone itself reported gone, unlike WithdrawFn. `on_app_name` hears each
        // display name the phone gives. Set before the first tick.
        void set_history_handlers(RemovedFn on_removed, AppNameFn on_app_name);

        bool ready() const;
        // Whether a notification subscription is held. tick()'s thread only.
        bool subscribed() const;
        // Whether something here is timed to the second: a request in flight or a popup held back. tick()'s thread
        // only.
        bool busy() const;
        const std::string& status_reason() const;

        // Queues a notification's positive or negative action. ANCS offers only these two.
        bool perform_action(uint32_t uid, ActionId action);

        // Queues the negative action for a notification of `session`. The caller has checked clears_on_dismiss();
        // so does this, for a notification still retained here. Safe from any thread.
        DismissRequest dismiss(uint32_t uid, uint64_t session);

        // Newest first. Safe from any thread.
        std::vector<Notification> recent_notifications(size_t limit = 50) const;

    private:
        std::unique_ptr<AncsClientState> state_;
    };

} // namespace tether::bluetooth::ancs
