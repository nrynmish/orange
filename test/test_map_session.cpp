#include "fake_map_obexd.hpp"
#include "scoped_env.hpp"

#include <gtest/gtest.h>
#include <memory>
#include <tether/bluetooth/bmessage.hpp>
#include <tether/bluetooth/map_session.hpp>

using namespace tether::bluetooth;
using tether::testing::FakeMapObexd;
using tether::testing::OBEX_TIMEOUT;
using Answer = FakeMapObexd::Answer;
using Log = std::vector<std::string>;

namespace {

    constexpr MapTimeouts SHORT{.call_ms = 300, .push_call_ms = 300, .push_seconds = 1, .get_seconds = 1};
    constexpr const char* SESSION = "/org/bluez/obex/client/session1";

    class MapSessionTest : public ::testing::Test {
    protected:
        void SetUp() override {
            gchar* daemon = g_find_program_in_path("dbus-daemon");
            if (!daemon)
                GTEST_SKIP() << "dbus-daemon is not installed";
            g_free(daemon);
            bus_ = g_test_dbus_new(G_TEST_DBUS_NONE);
            g_test_dbus_up(bus_);
        }

        void TearDown() override {
            session.reset();
            obexd.reset();
            g_clear_object(&conn_);
            if (bus_) {
                g_test_dbus_stop(bus_);
                g_object_unref(bus_);
            }
        }

        void open(FakeMapObexd::Script script, MapTimeouts timeouts = SHORT) {
            obexd = std::make_unique<FakeMapObexd>(std::move(script));
            conn_ = FakeMapObexd::connect();
            GVariant* reply =
                g_dbus_connection_call_sync(conn_,
                                            "org.bluez.obex",
                                            "/org/bluez/obex",
                                            "org.bluez.obex.Client1",
                                            "CreateSession",
                                            g_variant_new_parsed("('00:11:22:33:44:55', {'Target': <'map'>})"),
                                            nullptr,
                                            G_DBUS_CALL_FLAGS_NONE,
                                            -1,
                                            nullptr,
                                            nullptr);
            ASSERT_NE(reply, nullptr);
            g_variant_unref(reply);
            session = std::make_unique<MapSession>(conn_, SESSION, timeouts);
        }

        const char* previous_ = g_getenv("DBUS_SESSION_BUS_ADDRESS");
        tether::testing::ScopedEnv restore_{"DBUS_SESSION_BUS_ADDRESS", std::string(previous_ ? previous_ : "")};
        GTestDBus* bus_ = nullptr;
        GDBusConnection* conn_ = nullptr;
        std::unique_ptr<FakeMapObexd> obexd;
        std::unique_ptr<MapSession> session;
        MapFolders folders;
        std::vector<MapListing> listings;
        std::string err;
    };

} // namespace

// The failure in the field: the fallback and a second listing went out behind a request the phone still owed an
// answer to, and held the supervisor thread for another 70 seconds.
TEST_F(MapSessionTest, AnUnansweredListingEndsTheSession) {
    open([](const auto&) { return Answer{Answer::Error, OBEX_TIMEOUT}; });
    EXPECT_FALSE(folders.list(*session, 10, listings, err));
    EXPECT_TRUE(session->timed_out());

    EXPECT_FALSE(session->set_folder("telecom/msg", err));
    EXPECT_FALSE(session->set_read(std::string(SESSION) + "/message1", true, err));
    EXPECT_FALSE(session->push_message("telecom/msg/outbox", "BEGIN:BMSG", err));
    BMessage body;
    EXPECT_FALSE(session->fetch_bmessage(std::string(SESSION) + "/message1", body, err));
    EXPECT_FALSE(err.empty());
    EXPECT_EQ(obexd->log(), (Log{"session1 CreateSession", "session1 ListMessages inbox"}));
}

TEST_F(MapSessionTest, ObexdNotAnsweringCountsToo) {
    open([](const auto&) { return Answer{Answer::Never}; });
    EXPECT_FALSE(folders.list(*session, 10, listings, err));
    EXPECT_TRUE(session->timed_out());
    EXPECT_EQ(obexd->log().size(), 2u);
}

// A read receipt or a reply comes from another thread, and must not be queued behind a listing that is stuck.
TEST_F(MapSessionTest, AnOperationWaitingItsTurnIsNotSentAfterATimeout) {
    open([](const auto&) { return Answer{Answer::Never}; });
    std::thread stuck([&] {
        std::string ignored;
        session->list_messages("inbox", 10, ignored);
    });
    ASSERT_TRUE(obexd->wait_for("session1 ListMessages inbox", std::chrono::seconds(5)));
    EXPECT_FALSE(session->set_folder("telecom/msg", err));
    stuck.join();
    EXPECT_EQ(obexd->log(), (Log{"session1 CreateSession", "session1 ListMessages inbox"}));
}

TEST_F(MapSessionTest, AClosedSessionSendsNothing) {
    open([](const auto&) { return Answer{}; });
    session->close();
    EXPECT_FALSE(session->usable());
    EXPECT_FALSE(session->timed_out());
    EXPECT_FALSE(session->set_folder("telecom/msg", err));
    EXPECT_EQ(obexd->log().size(), 1u);
}

// An answer the phone did give is not silence: the inbox fallback still works.
TEST_F(MapSessionTest, ARefusedFolderFallsBackToTheInbox) {
    open([](const FakeMapObexd::Call& call) {
        return call.folder == "inbox" && call.method == "ListMessages" ? Answer{Answer::Error, "Not Found"} : Answer{};
    });
    EXPECT_TRUE(folders.list(*session, 10, listings, err));
    EXPECT_TRUE(session->usable());
    EXPECT_EQ(obexd->log(),
              (Log{"session1 CreateSession",
                   "session1 ListMessages inbox",
                   "session1 SetFolder inbox",
                   "session1 ListMessages"}));
}

TEST_F(MapSessionTest, ADisconnectedSessionIsGoneNotSilent) {
    open([](const auto&) { return Answer{Answer::Error, "Transport got disconnected"}; });
    EXPECT_FALSE(folders.list(*session, 10, listings, err));
    EXPECT_TRUE(map_session_gone(err));
    EXPECT_FALSE(session->timed_out());
    EXPECT_EQ(obexd->log().size(), 2u);
}

// The inbox arrived. Its messages must not be lost to what came after it.
TEST_F(MapSessionTest, ASilentSentFolderKeepsTheInbox) {
    open([](const FakeMapObexd::Call& call) {
        return call.folder == "sent" ? Answer{Answer::Error, OBEX_TIMEOUT}
                                     : Answer{.texts = {{"message1", "Ann", "+15550001", "hi", "20261226T001700"}}};
    });
    EXPECT_TRUE(folders.list(*session, 10, listings, err));
    ASSERT_EQ(listings.size(), 1u);
    EXPECT_EQ(listings[0].subject, "hi");
    EXPECT_TRUE(session->timed_out());
}

TEST_F(MapSessionTest, ABodyThatNeverStartsEndsTheSession) {
    open([](const auto&) { return Answer{}; });
    BMessage body;
    EXPECT_FALSE(session->fetch_bmessage(std::string(SESSION) + "/message1", body, err));
    EXPECT_TRUE(session->timed_out());
}

TEST_F(MapSessionTest, ALargeBodyIsAbortedAndTheSessionKept) {
    open([](const auto&) { return Answer{}; });
    obexd->transferred = 4096;
    BMessage body;
    EXPECT_FALSE(session->fetch_bmessage(std::string(SESSION) + "/message1", body, err));
    EXPECT_TRUE(session->usable());
    EXPECT_EQ(obexd->calls().back().method, "Cancel");
}
