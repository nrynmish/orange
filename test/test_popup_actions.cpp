#include "../src/daemon/message_popups.hpp"
#include "../src/daemon/notification.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <gio/gio.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tether/bluetooth/ancs/notifications.hpp>
#include <tether/bluetooth/connection.hpp>
#include <tether/bluetooth/notification_history.hpp>
#include <tether/bluetooth/removed_threads.hpp>
#include <tether/net.hpp>
#include <tether/secret_store.hpp>
#include <thread>
#include <utility>
#include <vector>

// The daemon's own popups, through the real libnotify, against a server that closes
// them the way GNOME Shell does. What must hold: only a popup the user dismissed is
// cleared on the iPhone.
namespace {

    constexpr auto WAIT = std::chrono::seconds(10);

    constexpr guint32 EXPIRED = 1;
    constexpr guint32 DISMISSED = 2;
    constexpr guint32 CLOSED_BY_APP = 3;

    std::filesystem::path g_root;

    struct Popup {
        guint32 id = 0;
        std::string app;
        std::string summary;
        std::vector<std::string> actions;

        bool has(const std::string& action) const {
            return std::find(actions.begin(), actions.end(), action) != actions.end();
        }
    };

    // org.freedesktop.Notifications with the close rules of GNOME Shell 46: messageTray.js
    // Notification.activate()/addAction()/destroy() and notificationDaemon.js Source.open().
    class FakeShell {
    public:
        FakeShell() {
            std::promise<bool> ready;
            auto started = ready.get_future();
            thread_ = std::thread([this, &ready] { serve(ready); });
            up = started.get();
        }

        ~FakeShell() {
            g_main_loop_quit(loop_);
            thread_.join();
            g_main_loop_unref(loop_);
            g_main_context_unref(context_);
        }

        bool up = false;

        // Waits for the popup with this summary to be shown.
        Popup shown(const std::string& summary) {
            std::unique_lock<std::mutex> lock(mutex_);
            Popup out;
            changed_.wait_for(lock, WAIT, [&] {
                for (const auto& [id, popup] : popups_)
                    if (popup.summary == summary)
                        out = popup;
                return out.id != 0;
            });
            EXPECT_NE(out.id, 0u) << summary << " never appeared";
            return out;
        }

        bool open(guint32 id) {
            std::lock_guard<std::mutex> lock(mutex_);
            return popups_.contains(id);
        }

        bool wait_closed(guint32 id) {
            std::unique_lock<std::mutex> lock(mutex_);
            return changed_.wait_for(lock, WAIT, [&] { return !popups_.contains(id); });
        }

        // Popups ever shown with this summary.
        int times_shown(const std::string& summary) {
            std::lock_guard<std::mutex> lock(mutex_);
            return shown_[summary];
        }

        // A click on the body of the popup.
        void click(guint32 id) {
            std::lock_guard<std::mutex> lock(mutex_);
            const Popup popup = popups_.at(id);
            if (popup.has("default")) {
                invoke(id, "default");
            } else {
                std::vector<guint32> group;
                for (const auto& [other, candidate] : popups_)
                    if (candidate.app == popup.app)
                        group.push_back(other);
                for (const guint32 other : group)
                    close(other, DISMISSED);
            }
            close(id, DISMISSED);
        }

        void press(guint32 id, const std::string& action) {
            std::lock_guard<std::mutex> lock(mutex_);
            ASSERT_TRUE(popups_.at(id).has(action)) << "no " << action << " button";
            invoke(id, action);
            close(id, DISMISSED);
        }

        // The close button, or Clear All.
        void dismiss(guint32 id) {
            std::lock_guard<std::mutex> lock(mutex_);
            close(id, DISMISSED);
        }

        void expire(guint32 id) {
            std::lock_guard<std::mutex> lock(mutex_);
            close(id, EXPIRED);
        }

    private:
        void emit(const char* signal, GVariant* args) {
            g_dbus_connection_emit_signal(conn_,
                                          nullptr,
                                          "/org/freedesktop/Notifications",
                                          "org.freedesktop.Notifications",
                                          signal,
                                          args,
                                          nullptr);
        }

        void invoke(guint32 id, const std::string& action) {
            emit("ActionInvoked", g_variant_new("(us)", id, action.c_str()));
        }

        void close(guint32 id, guint32 reason) {
            if (popups_.erase(id)) {
                emit("NotificationClosed", g_variant_new("(uu)", id, reason));
                changed_.notify_all();
            }
        }

        void handle(const std::string& method, GVariant* args, GDBusMethodInvocation* call) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (method == "GetServerInformation") {
                g_dbus_method_invocation_return_value(call,
                                                      g_variant_new("(ssss)", "gnome-shell", "GNOME", "46", "1.2"));
            } else if (method == "GetCapabilities") {
                const char* caps[] = {"actions", "body", "persistence", nullptr};
                g_dbus_method_invocation_return_value(call, g_variant_new("(^as)", caps));
            } else if (method == "CloseNotification") {
                guint32 id = 0;
                g_variant_get(args, "(u)", &id);
                g_dbus_method_invocation_return_value(call, nullptr);
                close(id, CLOSED_BY_APP);
            } else {
                Popup popup;
                const char *app, *icon, *summary, *body;
                GVariantIter* actions = nullptr;
                GVariant* hints = nullptr;
                guint32 replaces = 0;
                gint32 timeout = 0;
                g_variant_get(
                    args, "(&su&s&s&sas@a{sv}i)", &app, &replaces, &icon, &summary, &body, &actions, &hints, &timeout);
                const char *id, *label;
                while (g_variant_iter_next(actions, "&s", &id) && g_variant_iter_next(actions, "&s", &label))
                    popup.actions.push_back(id);
                popup.id = replaces ? replaces : ++last_id_;
                popup.app = app;
                popup.summary = summary;
                g_variant_iter_free(actions);
                g_variant_unref(hints);
                // Answered before anyone can act on the popup, so the caller always knows its id.
                g_dbus_method_invocation_return_value(call, g_variant_new("(u)", popup.id));
                popups_[popup.id] = popup;
                ++shown_[popup.summary];
                changed_.notify_all();
            }
        }

        static void on_call(GDBusConnection*,
                            const gchar*,
                            const gchar*,
                            const gchar*,
                            const gchar* method,
                            GVariant* args,
                            GDBusMethodInvocation* call,
                            gpointer self) {
            static_cast<FakeShell*>(self)->handle(method, args, call);
        }

        void serve(std::promise<bool>& ready) {
            context_ = g_main_context_new();
            g_main_context_push_thread_default(context_);
            loop_ = g_main_loop_new(context_, FALSE);
            conn_ = g_dbus_connection_new_for_address_sync(
                g_getenv("DBUS_SESSION_BUS_ADDRESS"),
                static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                  G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
                nullptr,
                nullptr,
                nullptr);
            GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(
                "<node><interface name='org.freedesktop.Notifications'>"
                "<method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/>"
                "<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='in'/>"
                "<arg type='as' direction='in'/><arg type='a{sv}' direction='in'/><arg type='i' direction='in'/>"
                "<arg type='u' direction='out'/></method>"
                "<method name='CloseNotification'><arg type='u' direction='in'/></method>"
                "<method name='GetCapabilities'><arg type='as' direction='out'/></method>"
                "<method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/>"
                "<arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
                "</interface></node>",
                nullptr);
            GVariant* named = nullptr;
            if (conn_ && node) {
                static const GDBusInterfaceVTable table{on_call, nullptr, nullptr, {}};
                g_dbus_connection_register_object(
                    conn_, "/org/freedesktop/Notifications", node->interfaces[0], &table, this, nullptr, nullptr);
                named = g_dbus_connection_call_sync(conn_,
                                                    "org.freedesktop.DBus",
                                                    "/org/freedesktop/DBus",
                                                    "org.freedesktop.DBus",
                                                    "RequestName",
                                                    g_variant_new("(su)", "org.freedesktop.Notifications", 4u),
                                                    nullptr,
                                                    G_DBUS_CALL_FLAGS_NONE,
                                                    -1,
                                                    nullptr,
                                                    nullptr);
            }
            ready.set_value(named != nullptr);
            g_clear_pointer(&named, g_variant_unref);
            g_main_loop_run(loop_);
            g_clear_pointer(&node, g_dbus_node_info_unref);
            g_clear_object(&conn_);
            g_main_context_pop_thread_default(context_);
        }

        std::thread thread_;
        GMainContext* context_ = nullptr;
        GMainLoop* loop_ = nullptr;
        GDBusConnection* conn_ = nullptr;

        std::mutex mutex_;
        std::condition_variable changed_;
        std::map<guint32, Popup> popups_;
        std::map<std::string, int> shown_;
        guint32 last_id_ = 0;
    };

    // What the daemon was told, across threads.
    template <typename T> class Recorder {
    public:
        void add(T value) {
            std::lock_guard<std::mutex> lock(mutex_);
            values_.push_back(std::move(value));
            changed_.notify_all();
        }

        std::vector<T> wait(size_t count) {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait_for(lock, WAIT, [&] { return values_.size() >= count; });
            return values_;
        }

    private:
        std::mutex mutex_;
        std::condition_variable changed_;
        std::vector<T> values_;
    };

    class PopupActions : public ::testing::Test {
    protected:
        void SetUp() override {
            if (!g_getenv("DBUS_SESSION_BUS_ADDRESS"))
                GTEST_SKIP() << "dbus-daemon is not installed";
            shell = std::make_unique<FakeShell>();
            ASSERT_TRUE(shell->up);
            tether::set_desktop_popups_enabled(true);
            notifier = std::make_unique<tether::DesktopNotifier>();
            notifier->set_dismiss_handler([this](uint32_t uid) { cleared.add(uid); });
            notifier->set_copy_handler(
                [this](const std::string& code, const std::string& handle) { copied.add({code, handle}); });
            ASSERT_TRUE(notifier->init());
        }

        void TearDown() override {
            notifier.reset();
            shell.reset();
        }

        // Shows a notification as the daemon does, and returns what the server got.
        Popup show(uint32_t uid,
                   const std::string& title,
                   const std::string& otp = {},
                   const std::string& app_id = "com.example.chat") {
            tether::bluetooth::ancs::Notification notification;
            notification.uid = uid;
            notification.app_id = app_id;
            notification.app_name = "Chat";
            notification.title = title;
            notification.body = "body";
            notification.has_negative_action = true;
            const auto spec = tether::notification_popup(notification, otp);
            EXPECT_TRUE(spec);
            notifier->notify(*spec);
            return shell->shown(title);
        }

        // The UIDs cleared on the phone so far. Signals are handled in order on one thread, so once
        // this popup's own dismissal comes through, everything before it has been decided.
        std::vector<uint32_t> cleared_so_far(size_t expected) {
            constexpr uint32_t MARKER = 9999;
            shell->dismiss(show(MARKER, "marker").id);
            auto uids = cleared.wait(expected + 1);
            EXPECT_FALSE(uids.empty());
            if (!uids.empty()) {
                EXPECT_EQ(uids.back(), MARKER);
                uids.pop_back();
            }
            return uids;
        }

        // A text's notification, as ANCS delivers it.
        static tether::bluetooth::ancs::Notification text(uint32_t uid, const std::string& from) {
            tether::bluetooth::ancs::Notification notification;
            notification.uid = uid;
            notification.app_id = tether::bluetooth::ancs::APP_ID_MESSAGES;
            notification.app_name = "Messages";
            notification.title = from;
            notification.body = "text from " + from;
            notification.received = SENT;
            notification.has_negative_action = true;
            return notification;
        }

        // The same text over MAP.
        static tether::bluetooth::Message map_copy(const std::string& from) {
            tether::bluetooth::Message message;
            message.handle = from;
            message.thread_key = "tel:+15551234567";
            message.peer_name = from;
            message.body = "text from " + from;
            message.timestamp = SENT;
            return message;
        }

        static constexpr int64_t SENT = 1'766'700'000;

        std::unique_ptr<FakeShell> shell;
        std::unique_ptr<tether::DesktopNotifier> notifier;
        Recorder<uint32_t> cleared;
        Recorder<std::pair<std::string, std::string>> copied;
    };

    using Uids = std::vector<uint32_t>;

} // namespace

TEST_F(PopupActions, AClickDoesNotClearThePhone) {
    const auto popup = show(1, "one");
    EXPECT_TRUE(popup.has("default"));
    shell->click(popup.id);
    EXPECT_EQ(cleared_so_far(0), Uids{});
}

TEST_F(PopupActions, ADismissalClearsThePhone) {
    shell->dismiss(show(1, "one").id);
    EXPECT_EQ(cleared_so_far(1), Uids{1});
}

// GNOME closes a whole group when a popup in it is clicked and has no default action.
TEST_F(PopupActions, AClickLeavesTheRestOfTheGroupAlone) {
    const auto first = show(1, "one");
    const auto second = show(2, "two");
    const auto third = show(3, "three");
    ASSERT_EQ(first.app, second.app);

    shell->click(second.id);
    EXPECT_EQ(cleared_so_far(0), Uids{});
    EXPECT_TRUE(shell->open(first.id));
    EXPECT_FALSE(shell->open(second.id));
    EXPECT_TRUE(shell->open(third.id));
}

// The mark belongs to one popup: dismissing its neighbour still counts.
TEST_F(PopupActions, ADismissalAfterAClickStillClears) {
    const auto clicked = show(1, "one");
    const auto dismissed = show(2, "two");
    shell->click(clicked.id);
    shell->dismiss(dismissed.id);
    EXPECT_EQ(cleared_so_far(1), Uids{2});
}

TEST_F(PopupActions, ANotificationShownAgainStartsUnactivated) {
    shell->click(show(1, "before").id);
    shell->dismiss(show(1, "after").id);
    EXPECT_EQ(cleared_so_far(1), Uids{1});
}

TEST_F(PopupActions, CopyCodeCopiesAndDoesNotClear) {
    const auto popup = show(1, "one", "123456");
    shell->press(popup.id, "copy-code");
    const auto codes = copied.wait(1);
    ASSERT_EQ(codes.size(), 1u);
    EXPECT_EQ(codes[0].first, "123456");
    EXPECT_EQ(cleared_so_far(0), Uids{});
}

TEST_F(PopupActions, OpeningTheLinuxAppDoesNotClear) {
    const auto marker = g_root / "launched";
    for (const bool button : {false, true}) {
        std::filesystem::remove(marker);
        const auto popup = show(1, button ? "button" : "body", {}, "com.facebook.Messenger");
        ASSERT_TRUE(popup.has("open-app"));
        button ? shell->press(popup.id, "open-app") : shell->click(popup.id);

        const auto deadline = std::chrono::steady_clock::now() + WAIT;
        while (!std::filesystem::exists(marker) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        EXPECT_TRUE(std::filesystem::exists(marker)) << (button ? "button" : "body") << " opened nothing";
    }
    EXPECT_EQ(cleared_so_far(0), Uids{});
}

TEST_F(PopupActions, ExpiryAndWithdrawalDoNotClear) {
    shell->expire(show(1, "one").id);
    const auto gone = show(2, "two");
    notifier->withdraw(2);
    EXPECT_TRUE(shell->wait_closed(gone.id));
    EXPECT_EQ(cleared_so_far(0), Uids{});
}

// Calls are never cleared by a dismissal: the negative action would hang up.
TEST_F(PopupActions, AnUnclearablePopupIsNeverCleared) {
    tether::NotificationSpec spec;
    spec.app_name = "Chat";
    spec.app_id = "com.example.chat";
    spec.summary = "call";
    spec.ancs_uid = 1;
    notifier->notify(spec);
    shell->dismiss(shell->shown("call").id);
    EXPECT_EQ(cleared_so_far(0), Uids{});
}

// A text keeps its own default action and its Reply button, and never carries an ANCS UID.
TEST_F(PopupActions, ATextKeepsItsReplyAction) {
    tether::NotificationSpec spec;
    spec.app_name = "Messages";
    spec.app_id = "com.apple.MobileSMS";
    spec.summary = "text";
    spec.reply_thread = "tel:+15550100";
    notifier->notify(spec);
    const auto popup = shell->shown("text");
    EXPECT_EQ(popup.actions, (std::vector<std::string>{"default", "reply"}));
    shell->dismiss(popup.id);
    EXPECT_EQ(cleared_so_far(0), Uids{});
}

// Tether's own status popups have nothing to activate and stay as they were.
TEST_F(PopupActions, AStatusPopupHasNoActions) {
    notifier->notify({.app_name = "Tether", .summary = "status"});
    EXPECT_TRUE(shell->shown("status").actions.empty());
}

// With MAP down the text's own notification stands in, and a click still leaves the phone alone.
TEST_F(PopupActions, ATextStandsInWhileMapIsDown) {
    tether::bluetooth::MessageFallback fallback;
    tether::announce_notification(*notifier, fallback, text(50, "Ann"), {});
    tether::announce_notification(*notifier, fallback, text(51, "Bob"), {});
    const Popup ann = shell->shown("Ann");
    const Popup bob = shell->shown("Bob");
    EXPECT_FALSE(ann.has("reply")) << "a reply needs MAP";
    shell->click(ann.id);
    EXPECT_TRUE(shell->open(bob.id));
    shell->dismiss(bob.id);
    EXPECT_EQ(cleared_so_far(1), std::vector<uint32_t>{51});
}

TEST_F(PopupActions, AHealthyMapShowsATextOnce) {
    tether::bluetooth::MessageFallback fallback;
    tether::follow_map(*notifier, fallback, 1);
    tether::announce_notification(*notifier, fallback, text(52, "Cat"), {});
    show(90, "in between");
    EXPECT_EQ(shell->times_shown("Cat"), 0);
    tether::announce_message(*notifier, fallback, map_copy("Cat"), {}, false);
    EXPECT_TRUE(shell->shown("Cat").has("reply"));
    tether::follow_map(*notifier, fallback, std::nullopt);
    show(91, "after");
    EXPECT_EQ(shell->times_shown("Cat"), 1);
}

TEST_F(PopupActions, ATextMapDiedOnIsShownAndNotRepeated) {
    tether::bluetooth::MessageFallback fallback;
    tether::follow_map(*notifier, fallback, 1);
    tether::announce_notification(*notifier, fallback, text(53, "Dan"), {});
    tether::follow_map(*notifier, fallback, std::nullopt);
    shell->shown("Dan");

    // MAP comes back with it, and with one ANCS never reported.
    const std::vector missed = {map_copy("Dan"), map_copy("Eve")};
    for (const auto& message : missed)
        tether::announce_message(*notifier, fallback, message, {}, true);
    tether::announce_missed_messages(*notifier, fallback, missed, SENT - 1);
    shell->shown("Eve");
    show(92, "after recovery");
    EXPECT_EQ(shell->times_shown("Dan"), 1);
    EXPECT_EQ(shell->times_shown("Eve"), 1);
}

// What the daemon does with every MAP message besides announcing it.
TEST_F(PopupActions, ACodeSentByTextGoesToTheHistory) {
    namespace bt = tether::bluetooth;
    tether::secret::set_retention(tether::Retention::None);
    bt::NotificationHistory history({});
    auto otp = map_copy("Ann");
    otp.body = "Your OTP is 481516";
    otp.timestamp = std::time(nullptr);
    tether::keep_text_code(otp); // no history yet
    bt::g_notification_history = &history;

    tether::keep_text_code(map_copy("Ann"));
    tether::keep_text_code(otp);
    tether::keep_text_code(otp);
    auto deleted = otp;
    deleted.handle = "deleted";
    deleted.thread_key = "tel:+15559999";
    deleted.timestamp += 5000;
    {
        std::lock_guard<std::mutex> lock(bt::message_store_mutex());
        bt::removed_threads().remove(deleted.thread_key, deleted.timestamp + 1);
    }
    tether::keep_text_code(deleted);
    const auto records = history.records();
    bt::g_notification_history = nullptr;

    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].code, "481516");
    EXPECT_EQ(records[0].title, "Ann");
}

TEST_F(PopupActions, ABacklogOfTextsIsNotShown) {
    tether::bluetooth::MessageFallback fallback;
    auto old = text(54, "Fay");
    old.pre_existing = true;
    tether::announce_notification(*notifier, fallback, old, {});
    show(93, "after the backlog");
    EXPECT_EQ(shell->times_shown("Fay"), 0);
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);

    // Before GIO or libnotify read any of it. No real app, config or bus is touched.
    gchar* root = g_dir_make_tmp("tether-popup-XXXXXX", nullptr);
    g_root = root;
    g_free(root);
    for (const char* name : {"HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_HOME", "XDG_STATE_HOME"})
        g_setenv(name, g_root.c_str(), TRUE);
    std::filesystem::create_directories(g_root / "applications");
    std::ofstream(g_root / "applications" / "caprine.desktop")
        << "[Desktop Entry]\nType=Application\nName=Caprine\nExec=touch " << (g_root / "launched").string() << "\n";

    GTestDBus* bus = nullptr;
    g_unsetenv("DBUS_SESSION_BUS_ADDRESS");
    if (gchar* daemon = g_find_program_in_path("dbus-daemon")) {
        g_free(daemon);
        bus = g_test_dbus_new(G_TEST_DBUS_NONE);
        g_test_dbus_up(bus);
    }

    const int result = RUN_ALL_TESTS();

    if (bus) {
        g_test_dbus_stop(bus);
        g_object_unref(bus);
    }
    std::filesystem::remove_all(g_root);
    return result;
}
