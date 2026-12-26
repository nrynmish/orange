#include "fake_map_obexd.hpp"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <gtest/gtest.h>
#include <optional>
#include <tether/bluetooth/connection.hpp>
#include <tether/bluetooth/journal.hpp>
#include <tether/bluetooth/monitor.hpp>
#include <tether/bluetooth/notification_history.hpp>
#include <tether/secret_store.hpp>

// The real ConnectionManager against a stand-in BlueZ and obexd on a private bus. Its own process, because GIO
// connects to the system bus once.
using namespace tether::bluetooth;
using namespace std::chrono_literals;
using tether::testing::FakeMapObexd;
using tether::testing::FakeText;
using tether::testing::OBEX_TIMEOUT;
using Answer = FakeMapObexd::Answer;

namespace {

    const FakeText FIRST{"message1", "Ann", "+15550001", "first", "20261226T001700"};
    const FakeText SECOND{"message2", "Ann", "+15550001", "second", "20261226T001800"};

    class MapRecovery : public ::testing::Test {
    protected:
        void SetUp() override {
            if (!g_getenv("DBUS_SESSION_BUS_ADDRESS"))
                GTEST_SKIP() << "dbus-daemon is not installed";
        }

        void run(FakeMapObexd::Script script, const std::string& until) {
            obexd = std::make_unique<FakeMapObexd>(std::move(script), true);
            BluezMonitor monitor;
            ASSERT_TRUE(monitor.start());
            {
                ConnectionManager connections(monitor, {}, [this](const Message& message, bool backfill) {
                    if (history)
                        history->add_text(message, message.peer_name);
                    events.push_back((backfill ? "backfill " : "live ") + message.body);
                });
                connections.set_backfill_handler(
                    [this](const std::vector<Message>& messages, std::optional<int64_t> known) {
                        events.push_back("batch " + std::to_string(messages.size()) + (known ? " after known" : ""));
                    });
                connections.set_map_handler([this](std::optional<int64_t> listed_at) {
                    const std::string event = listed_at ? "serving" : "down";
                    if (events.empty() || events.back() != event)
                        events.push_back(event);
                });
                connections.start(FakeMapObexd::PHONE, false);
                EXPECT_TRUE(obexd->wait_for(until, 40s));
                connections.stop();
            }
            monitor.stop();
        }

        std::chrono::steady_clock::time_point when(const std::string& session, const std::string& method) {
            for (const auto& call : obexd->calls())
                if (call.session == session && call.method == method)
                    return call.at;
            ADD_FAILURE() << session << " never got " << method;
            return {};
        }

        std::unique_ptr<FakeMapObexd> obexd;
        std::unique_ptr<NotificationHistory> history;
        // Written on the supervisor thread, read once it has been joined.
        std::vector<std::string> events;
    };

} // namespace

TEST_F(MapRecovery, ASilentSessionIsRemovedBeforeTheNextOneOpens) {
    run(
        [](const FakeMapObexd::Call& call) {
            return call.session == "session1" && call.method == "ListMessages" ? Answer{Answer::Error, OBEX_TIMEOUT}
                                                                               : Answer{};
        },
        "session2 ListMessages sent");

    const std::vector<std::string> expected = {"session1 CreateSession",
                                               "session1 SetFolder telecom/msg",
                                               "session1 ListMessages inbox",
                                               "session1 RemoveSession",
                                               "session2 CreateSession",
                                               "session2 SetFolder telecom/msg",
                                               "session2 ListMessages inbox",
                                               "session2 ListMessages sent"};
    auto log = obexd->log();
    ASSERT_GE(log.size(), expected.size());
    log.resize(expected.size());
    EXPECT_EQ(log, expected);
    // obexd needs 10 seconds to close a channel the phone will not say goodbye on.
    EXPECT_GE(when("session2", "CreateSession") - when("session1", "RemoveSession"), 10s);
}

// The inbox is answered, then the phone goes quiet. What was listed is announced, and what arrives before the
// next session turns up there as missed.
TEST_F(MapRecovery, NothingListedOrMissedIsLost) {
    run(
        [](const FakeMapObexd::Call& call) -> Answer {
            if (call.folder == "sent" && call.session == "session1")
                return {Answer::Error, OBEX_TIMEOUT};
            if (call.folder == "inbox" && call.method == "ListMessages")
                return {.texts = call.session == "session1" ? std::vector{FIRST} : std::vector{FIRST, SECOND}};
            if (call.method == "Get")
                return {Answer::Error, "Not Found"};
            return {};
        },
        "session2 Get");

    const std::vector<std::string> expected = {
        "down", "backfill first", "batch 1", "serving", "down", "backfill second", "batch 1 after known", "serving"};
    EXPECT_EQ(events, expected);
    const auto log = obexd->log();
    EXPECT_EQ(std::count(log.begin(), log.end(), "session1 Get"), 0) << "a body was asked for on a silent session";
}

// The same inbox is listed after a reconnect, after a restart, and by a daemon that has lost its messages.
TEST_F(MapRecovery, ACodeSentByTextIsFiledOnce) {
    const auto stamp = [](int minutes_ago) {
        const time_t at = time(nullptr) - minutes_ago * 60;
        tm local{};
        localtime_r(&at, &local);
        char out[32];
        strftime(out, sizeof(out), "%Y%m%dT%H%M%S", &local);
        return std::string(out);
    };
    const std::vector<FakeText> inbox = {
        {"message1", "EXBANK", "+15550001", "Your OTP is 481516. Do not share it.", stamp(50)},
        {"message2", "Ann", "+15550002", "See you at 1830 in room 4521", stamp(40)}};
    const auto phone = [&](bool reconnect) {
        return [&inbox, reconnect](const FakeMapObexd::Call& call) -> Answer {
            if (reconnect && call.folder == "sent" && call.session == "session1")
                return {Answer::Error, OBEX_TIMEOUT};
            if (call.folder == "inbox" && call.method == "ListMessages")
                return {.texts = inbox};
            if (call.method == "Get")
                return {Answer::Error, "Not Found"};
            return {};
        };
    };

    tether::secret::set_retention(tether::Retention::Plaintext);
    const auto start_history = [&] {
        history = std::make_unique<NotificationHistory>(NotificationHistory::Hooks{});
        history->open();
    };
    ::testing::internal::CaptureStdout();
    ::testing::internal::CaptureStderr();

    start_history();
    run(phone(true), "session2 ListMessages sent");
    const auto first = history->records();

    start_history();
    run(phone(false), "session1 ListMessages sent");
    const auto restarted = history->records();
    const bool kept_in_messages = message_store().find("1") != nullptr;

    discard_retained_messages();
    std::filesystem::remove(journal_path(tether::Retention::Plaintext));
    events.clear();
    start_history();
    run(phone(false), "session1 ListMessages sent");
    const auto relisted = history->records();
    const std::string log = ::testing::internal::GetCapturedStdout() + ::testing::internal::GetCapturedStderr();

    history.reset();
    discard_retained_messages();
    tether::secret::set_retention(tether::Retention::None);

    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(first[0].code, "481516");
    EXPECT_EQ(first[0].body, inbox[0].subject);
    EXPECT_EQ(first[0].title, "EXBANK");
    EXPECT_TRUE(kept_in_messages);
    EXPECT_EQ(first[0].handle, "1") << "the phone's own number, the same in every session";
    EXPECT_EQ(restarted, first);
    EXPECT_EQ(std::count(events.begin(), events.end(), "backfill " + inbox[0].subject), 1)
        << "the message was not delivered again, so this proves nothing";
    EXPECT_EQ(relisted, first);
    EXPECT_NE(log.find("bluetooth:"), std::string::npos) << "nothing was logged, so this proves nothing";
    for (const char* secret : {"481516", "Do not share", "room 4521"})
        EXPECT_EQ(log.find(secret), std::string::npos) << secret;
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    gchar* root = g_dir_make_tmp("tether-map-XXXXXX", nullptr);
    for (const char* name : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"})
        g_setenv(name, root, TRUE);
    tether::secret::set_retention(tether::Retention::None);

    GTestDBus* bus = nullptr;
    g_unsetenv("DBUS_SESSION_BUS_ADDRESS");
    if (gchar* daemon = g_find_program_in_path("dbus-daemon")) {
        g_free(daemon);
        bus = g_test_dbus_new(G_TEST_DBUS_NONE);
        g_test_dbus_up(bus);
        // The real adapter must be out of reach.
        g_setenv("DBUS_SYSTEM_BUS_ADDRESS", g_getenv("DBUS_SESSION_BUS_ADDRESS"), TRUE);
        g_setenv("PATH", root, TRUE);
    }

    const int result = RUN_ALL_TESTS();
    if (bus) {
        g_test_dbus_stop(bus);
        g_object_unref(bus);
    }
    std::filesystem::remove_all(root);
    g_free(root);
    return result;
}
