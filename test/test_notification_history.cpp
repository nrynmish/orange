#include "scoped_env.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <tether/bluetooth/notification_history.hpp>
#include <unistd.h>

using namespace tether;
using namespace tether::bluetooth;
using ancs::CategoryId;
using ancs::DismissRequest;
namespace fs = std::filesystem;

namespace {

    constexpr int64_t START = 1'800'000'000;

    std::string read_file(const fs::path& path) {
        std::ifstream in(path);
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }

    ancs::Notification make(uint32_t uid, const std::string& title, int64_t at = START, uint64_t session = 1) {
        ancs::Notification n;
        n.uid = uid;
        n.session = session;
        n.app_id = "net.whatsapp.WhatsApp";
        n.app_name = "WhatsApp";
        n.title = title;
        n.body = "body of " + title;
        n.received = at;
        n.dated = true;
        n.has_negative_action = true;
        return n;
    }

    ancs::Notification replay(ancs::Notification n, uint32_t uid, uint64_t session) {
        n.uid = uid;
        n.session = session;
        n.pre_existing = true;
        return n;
    }

    const std::string OTP_BODY = "Your Example Bank OTP is 481516.\nValid for 10 minutes. Do not share it.";

    // As MAP lists it.
    Message text(const std::string& handle, const std::string& body = OTP_BODY, int64_t at = START) {
        Message m;
        m.handle = handle;
        m.thread_key = "tel:+15550001";
        m.peer_address = "+15550001";
        m.body = body;
        m.timestamp = at;
        return m;
    }

    // As the Messages app announces it, a moment apart and with the line breaks gone.
    ancs::Notification
        text_notice(uint32_t uid, const std::string& body = OTP_BODY, int64_t at = START + 2, uint64_t session = 1) {
        ancs::Notification n = make(uid, "+1 555-0001", at, session);
        n.app_id = ancs::APP_ID_MESSAGES;
        n.app_name = "MobileSMS";
        n.body = body;
        std::replace(n.body.begin(), n.body.end(), '\n', ' ');
        n.body.resize(std::min<size_t>(n.body.size(), 256));
        return n;
    }

    class History : public ::testing::Test {
    protected:
        void SetUp() override {
            char dir[] = "/tmp/tether-history-XXXXXX";
            home = mkdtemp(dir);
            env = std::make_unique<tether::testing::ScopedEnv>("HOME", home);
            secret::reset_for_test();
            secret::set_retention(Retention::Encrypted);
            restart();
        }

        void TearDown() override {
            history.reset();
            secret::reset_for_test();
            env.reset();
            fs::permissions(home, fs::perms::owner_all);
            fs::remove_all(home);
        }

        // What a restart of the daemon does.
        void restart() {
            history.reset();
            NotificationHistory::Hooks hooks;
            hooks.publish = [this](const nlohmann::json& event) { events.push_back(event); };
            hooks.dismiss = [this](uint32_t uid, uint64_t session) {
                if (answer == DismissRequest::Queued)
                    sent.emplace_back(uid, session);
                return answer;
            };
            hooks.app_for = [](const std::string& app) {
                return app == "net.whatsapp.WhatsApp" ? std::string("WhatsApp for Linux") : std::string();
            };
            hooks.open_app = [this](const std::string& app) {
                opened.push_back(app);
                return open_works;
            };
            hooks.schedule = [this] { ++scheduled; };
            hooks.now = [this] { return clock; };
            history = std::make_unique<NotificationHistory>(hooks);
            history->open();
            list(); // loads an encrypted history
            events.clear();
        }

        nlohmann::json list(size_t limit = 5000) {
            nlohmann::json out;
            history->list(limit, [&](const nlohmann::json& reply) { out = reply; });
            return out;
        }

        nlohmann::json only() {
            const auto all = list()["notifications"];
            EXPECT_EQ(all.size(), 1u) << all.dump(1);
            return all.empty() ? nlohmann::json::object() : all[0];
        }

        std::vector<std::string> states(const std::string& id) const {
            std::vector<std::string> out;
            for (const auto& event : events)
                if (event["command"] == "bt_notification_dismissal" && event["id"] == id)
                    out.push_back(event["state"].get<std::string>() +
                                  (event["reason"] == "" ? "" : ":" + event["reason"].get<std::string>()));
            return out;
        }

        void advance(int64_t seconds) {
            clock += seconds;
            history->tick();
        }

        fs::path home;
        std::unique_ptr<tether::testing::ScopedEnv> env;
        std::unique_ptr<NotificationHistory> history;
        std::vector<nlohmann::json> events;
        std::vector<std::pair<uint32_t, uint64_t>> sent;
        std::vector<std::string> opened;
        DismissRequest answer = DismissRequest::Queued;
        bool open_works = true;
        int scheduled = 0;
        int64_t clock = START;
    };

} // namespace

// --- Persistence ---

TEST_F(History, SurvivesARestartWithEveryField) {
    auto n = make(7, "Ann");
    n.subtitle = "Family";
    n.category = CategoryId::Social;
    n.silent = true;
    n.has_positive_action = true;
    history->add(n);
    const auto before = history->records();
    ASSERT_EQ(before.size(), 1u);
    history->mark_read({.ids = {before[0].id}}, true);

    restart();
    const auto after = history->records();
    ASSERT_EQ(after.size(), 1u);
    HistoryRecord expected = before[0];
    expected.read = true;
    expected.on_phone = OnPhone::Unknown; // nobody has asked the phone yet
    EXPECT_EQ(after[0], expected);
    EXPECT_TRUE(only()["on_phone"].is_null());
}

TEST_F(History, IsSealedAndPrivateOnDisk) {
    auto n = make(1, "Bank");
    n.body = "Your code is 481516";
    history->add(n);

    const fs::path path = history_path(Retention::Encrypted);
    const std::string text = read_file(path);
    EXPECT_FALSE(text.empty());
    EXPECT_EQ(text.find("481516"), std::string::npos);
    EXPECT_EQ(text.find("WhatsApp"), std::string::npos);
    EXPECT_FALSE(fs::exists(history_path(Retention::Plaintext)));
    struct stat st {};
    ASSERT_EQ(stat(path.c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600);

    restart();
    EXPECT_EQ(only()["body"], "Your code is 481516") << "one-time codes are kept like anything else";
}

TEST_F(History, LogsNoContent) {
    ::testing::internal::CaptureStderr();
    ::testing::internal::CaptureStdout();
    auto n = make(1, "SecretTitle");
    n.body = "code 481516";
    history->add(n);
    history->add(text_notice(2));
    history->add_text(text("m1"), "SecretTitle");
    history->add_text(text("m2", "The code is 481516"), "SecretTitle");
    std::ofstream(history_path(Retention::Encrypted), std::ios::app) << "broken\n";
    restart();
    history->dismiss({.all = true});
    const std::string out = ::testing::internal::GetCapturedStdout() + ::testing::internal::GetCapturedStderr();
    EXPECT_EQ(out.find("481516"), std::string::npos);
    EXPECT_EQ(out.find("SecretTitle"), std::string::npos);
    EXPECT_EQ(out.find("Example Bank"), std::string::npos);
    EXPECT_EQ(out.find("+15550001"), std::string::npos);
}

TEST_F(History, ADamagedRecordCostsOnlyItself) {
    for (uint32_t i = 1; i <= 3; ++i)
        history->add(make(i, "n" + std::to_string(i), START + i));
    const std::string path = history_path(Retention::Encrypted);
    std::vector<std::string> lines;
    std::istringstream in(read_file(path));
    for (std::string line; std::getline(in, line);)
        lines.push_back(line);
    ASSERT_EQ(lines.size(), 3u);
    lines[1][10] = lines[1][10] == 'A' ? 'B' : 'A';
    // The last write was cut off as well.
    std::ofstream(path) << lines[0] << "\n" << lines[1] << "\n" << lines[2] << "\n" << lines[0].substr(0, 20);

    restart();
    EXPECT_EQ(history->records().size(), 2u);
    EXPECT_NE(read_file(path).find(lines[1]), std::string::npos) << "an unreadable record was thrown away";

    // Writing goes on behind it.
    history->add(make(9, "later", START + 9));
    restart();
    EXPECT_EQ(history->records().size(), 3u);

    history->remove({.all = true});
    EXPECT_EQ(read_file(path).find(lines[1]), std::string::npos) << "clearing left something behind";
}

TEST_F(History, IncompleteRecordsLoadWithWhatTheyHave) {
    history.reset();
    secret::set_retention(Retention::Plaintext);
    fs::create_directories(fs::path(history_path(Retention::Plaintext)).parent_path());
    std::ofstream(history_path(Retention::Plaintext))
        << R"({"id":"a","app_id":"x.y","arrived":1800000000})" << "\n"
        << R"({"app_id":"no.id","arrived":1800000000})" << "\n"
        << R"({"id":"b","arrived":"never"})" << "\n"
        << R"([1,2])" << "\n\n"
        << R"({"id":"c","app_id":"x.y","arrived":1800000000,"title":5})" << "\n";
    restart();
    const auto records = history->records();
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].id, "a");
    EXPECT_EQ(records[0].timestamp, START);
}

TEST_F(History, ManyUpdatesDoNotGrowTheFileForever) {
    history->add(make(1, "n"));
    const auto id = only()["id"].get<std::string>();
    for (int i = 0; i < 1000; ++i)
        history->mark_read({.ids = {id}}, i % 2 == 0);
    const std::string text = read_file(history_path(Retention::Encrypted));
    EXPECT_LT(std::count(text.begin(), text.end(), '\n'), 300);
    restart();
    EXPECT_FALSE(only()["read"].get<bool>());
}

// --- Retention ---

TEST_F(History, FollowsTheRetentionSetting) {
    history->add(make(1, "kept"));
    const auto id = only()["id"];

    secret::set_retention(Retention::Plaintext);
    history->retention_changed();
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
    EXPECT_NE(read_file(history_path(Retention::Plaintext)).find("kept"), std::string::npos);

    secret::set_retention(Retention::Encrypted);
    history->retention_changed();
    EXPECT_FALSE(fs::exists(history_path(Retention::Plaintext)));
    restart();
    EXPECT_EQ(only()["id"], id);
}

TEST_F(History, TurningRetentionOffDeletesEverything) {
    history->add(make(1, "gone"));
    events.clear();
    secret::set_retention(Retention::None);
    history->retention_changed();
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
    EXPECT_FALSE(fs::exists(history_path(Retention::Plaintext)));
    EXPECT_TRUE(history->records().empty());
    ASSERT_FALSE(events.empty());
    EXPECT_TRUE(events.back().value("reset", false));

    // Still shown while it runs, never written.
    history->add(make(2, "live"));
    EXPECT_EQ(history->records().size(), 1u);
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
    restart();
    EXPECT_TRUE(history->records().empty());
}

TEST_F(History, StartingWithRetentionOffDeletesWhatIsThere) {
    history->add(make(1, "old"));
    secret::set_retention(Retention::None);
    restart();
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
}

// Interrupted between writing the new file and deleting the old one.
TEST_F(History, AnInterruptedModeChangeLosesAndDoublesNothing) {
    history->add(make(1, "a", START + 1));
    history->add(make(2, "b", START + 2));
    const std::string sealed = read_file(history_path(Retention::Encrypted));
    secret::set_retention(Retention::Plaintext);
    history->retention_changed();
    std::ofstream(history_path(Retention::Encrypted)) << sealed;
    restart();
    EXPECT_EQ(history->records().size(), 2u);
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
}

// --- Limits ---

TEST_F(History, KeepsTheNewestThousand) {
    for (uint32_t i = 0; i < HISTORY_MAX_NOTIFICATIONS + 20; ++i)
        history->add(make(i + 1, "n" + std::to_string(i), START - 5000 + i));
    auto records = history->records();
    EXPECT_EQ(records.size(), HISTORY_MAX_NOTIFICATIONS);
    EXPECT_EQ(records.front().title, "n20");

    // Older than all of a full history, so it is not worth an event.
    events.clear();
    history->add(make(90000, "ancient", START - 9000));
    EXPECT_EQ(history->records().size(), HISTORY_MAX_NOTIFICATIONS);
    EXPECT_TRUE(events.empty());

    restart();
    EXPECT_EQ(history->records().size(), HISTORY_MAX_NOTIFICATIONS);
}

TEST_F(History, ForgetsAfterThirtyDays) {
    history->add(make(1, "old"));
    clock += HISTORY_MAX_AGE_SECONDS - 10;
    history->add(make(2, "new", clock));
    EXPECT_EQ(history->records().size(), 2u);
    clock += 20;
    EXPECT_EQ(only()["title"], "new");
    history->add(replay(make(3, "from last year", START - 1), 3, 1));
    EXPECT_EQ(history->records().size(), 1u);
    restart();
    EXPECT_EQ(history->records().size(), 1u);
}

// --- Duplicates ---

TEST_F(History, AReplayFindsItsRecordAfterReconnectAndRestart) {
    const auto n = make(5, "Ann");
    history->add(n);
    const auto id = only()["id"];
    history->mark_read({.all = true}, true);

    history->add(replay(n, 105, 2));
    EXPECT_EQ(only()["id"], id);
    EXPECT_TRUE(only()["read"].get<bool>()) << "a replay made it unread";
    EXPECT_EQ(only()["on_phone"], true);

    restart();
    // Not flagged as a replay by the phone, which does happen.
    auto unflagged = replay(n, 3, 3);
    unflagged.pre_existing = false;
    history->add(unflagged);
    EXPECT_EQ(only()["id"], id);
    EXPECT_TRUE(only()["read"].get<bool>());
}

TEST_F(History, TheIdIsNotTheSessionUid) {
    history->add(make(5, "first"));
    history->add(make(5, "second", START + 60, 2));
    const auto records = history->records();
    ASSERT_EQ(records.size(), 2u) << "a reused uid took over another notification";
    EXPECT_NE(records[0].id, records[1].id);
}

TEST_F(History, UpdatesInPlace) {
    history->add(make(5, "1 new message"));
    history->mark_read({.all = true}, true);
    const auto id = only()["id"];
    events.clear();
    auto update = make(5, "2 new messages", START + 30);
    history->add(update);
    EXPECT_EQ(only()["id"], id);
    EXPECT_EQ(only()["title"], "2 new messages");
    EXPECT_EQ(only()["timestamp"], START + 30);
    EXPECT_FALSE(only()["read"].get<bool>()) << "new content is unread";
    ASSERT_EQ(events.size(), 1u);

    events.clear();
    history->add(update);
    EXPECT_TRUE(events.empty()) << "nothing changed";
}

TEST_F(History, SameTextTwiceIsTwoNotifications) {
    history->add(make(5, "Ann"));
    history->add(make(6, "Ann"));
    history->add(make(7, "Ann", START + 60));
    EXPECT_EQ(history->records().size(), 3u);
    const auto n = make(0, "Ann");
    history->add(replay(n, 15, 2));
    history->add(replay(n, 16, 2));
    history->add(replay(make(0, "Ann", START + 60), 17, 2));
    EXPECT_EQ(history->records().size(), 3u);
}

TEST_F(History, HandlesMissingTimestamps) {
    auto n = make(5, "undated");
    n.dated = false;
    n.received = clock;
    history->add(n);
    EXPECT_EQ(only()["timestamp"], START);
    EXPECT_EQ(only()["dated"], false);

    // A replay arrives with another arrival time, which says nothing.
    clock += 3600;
    n.received = clock;
    history->add(replay(n, 6, 2));
    EXPECT_EQ(only()["timestamp"], START);

    // The same words later are news, not a replay.
    n.uid = 7;
    n.session = 2;
    history->add(n);
    EXPECT_EQ(history->records().size(), 2u);

    // An update without a date keeps the time it had.
    n.title = "changed";
    n.received = ++clock;
    history->add(n);
    EXPECT_EQ(history->records().back().timestamp, START + 3600);

    n = make(8, "zero", 0);
    history->add(n);
    EXPECT_EQ(history->records().back().timestamp, clock);
}

TEST_F(History, ContentTurnedOffAndOnAgainStaysOneRecord) {
    auto blank = make(5, "");
    blank.body.clear();
    history->add(blank);
    history->add(replay(make(5, "Ann"), 9, 2));
    EXPECT_EQ(only()["title"], "Ann");
    history->add(replay(blank, 10, 3));
    EXPECT_EQ(only()["title"], "Ann") << "a blank replay took the text away";
}

TEST_F(History, KeepsTheNameThePhoneGave) {
    auto n = make(1, "a");
    n.app_id = "ph.telegra.Telegraph";
    n.app_name = "Telegraph"; // the guess
    history->add(n);
    events.clear();
    history->app_named("ph.telegra.Telegraph", "Telegram");
    EXPECT_EQ(only()["app_name"], "Telegram");
    EXPECT_EQ(events.size(), 1u);

    restart();
    n.uid = 2;
    n.received += 5;
    history->add(n);
    for (const auto& record : history->records())
        EXPECT_EQ(record.app_name, "Telegram");
}

TEST_F(History, TextsAreLeftToMessages) {
    auto n = make(1, "Ann");
    n.app_id = ancs::APP_ID_MESSAGES;
    history->add(n);
    EXPECT_TRUE(history->records().empty());
}

// --- Texts with a one-time code ---

TEST_F(History, ATextWithACodeIsKeptWhole) {
    EXPECT_EQ(static_cast<int>(history->add_text(text("m1"), "EXBANK")), static_cast<int>(OtpVerdict::Likely));
    const auto before = only();
    EXPECT_EQ(before["kind"], "sms_code");
    EXPECT_EQ(before["code"], "481516");
    EXPECT_EQ(before["title"], "EXBANK");
    EXPECT_EQ(before["address"], "+15550001");
    EXPECT_EQ(before["body"], OTP_BODY);
    EXPECT_EQ(before["timestamp"], START);
    EXPECT_EQ(before["dated"], true);
    EXPECT_EQ(before["read"], false);
    EXPECT_EQ(before["can_dismiss"], false);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0]["changed"][0], before);

    restart();
    EXPECT_EQ(only(), before);
    EXPECT_EQ(list()["unread"], 1);
}

TEST_F(History, OtherTextsStayInMessages) {
    for (const char* body : {"See you at 1830", "The code is 4821", "Your order 8891234 has shipped", ""})
        EXPECT_NE(static_cast<int>(history->add_text(text("m1", body), "Ann")), static_cast<int>(OtpVerdict::Likely));
    auto sent = text("m2");
    sent.outgoing = true;
    history->add_text(sent, "Ann");
    EXPECT_TRUE(history->records().empty());
    EXPECT_TRUE(events.empty());
}

TEST_F(History, ATextDeliveredAgainIsOneRecord) {
    history->add_text(text("m1"), "EXBANK");
    const auto id = only()["id"];
    events.clear();
    for (int i = 0; i < 5; ++i)
        history->add_text(text("m1"), "EXBANK");
    EXPECT_TRUE(events.empty()) << "nothing changed, so nobody is told";
    restart();
    history->add_text(text("m1"), "EXBANK");
    // The phone numbers its messages anew after a pairing is renewed.
    history->add_text(text("m77"), "EXBANK");
    // Listed with the preview, as when its body could not be fetched.
    auto preview = text("m77");
    std::replace(preview.body.begin(), preview.body.end(), '\n', ' ');
    history->add_text(preview, "EXBANK");
    EXPECT_EQ(only()["id"], id);
}

TEST_F(History, BothCopiesOfATextAreOneRecord) {
    // The notification usually comes first.
    history->add(text_notice(5));
    const auto id = only()["id"];
    EXPECT_EQ(only()["on_phone"], true);
    history->add_text(text("m1"), "EXBANK");
    auto record = only();
    EXPECT_EQ(record["id"], id);
    EXPECT_EQ(record["title"], "EXBANK");
    EXPECT_EQ(record["body"], OTP_BODY) << "MAP's copy has the line breaks";
    EXPECT_EQ(record["timestamp"], START);
    EXPECT_EQ(record["can_dismiss"], true);

    // The other way round.
    clock += 600;
    history->add_text(text("m2", "Your login code is 777888", clock), "EXBANK");
    history->add(text_notice(6, "Your login code is 777888", clock + 3));
    EXPECT_EQ(list()["notifications"].size(), 2u);

    // Reconnected, then restarted: the phone replays both, and MAP lists both.
    for (uint64_t session : {2, 3}) {
        history->add(replay(text_notice(1), 1, session));
        history->add(replay(text_notice(2, "Your login code is 777888", clock + 3), 2, session));
        history->add_text(text("m1"), "EXBANK");
        history->add_text(text("m2", "Your login code is 777888", clock), "EXBANK");
        EXPECT_EQ(list()["notifications"].size(), 2u);
        restart();
    }
}

TEST_F(History, ACutNotificationStillMatches) {
    const std::string body = OTP_BODY + " " + std::string(400, 'x') + " end";
    history->add_text(text("m1", body), "EXBANK");
    history->add(text_notice(5, body));
    EXPECT_EQ(only()["body"], body);
    history->remove({.all = true});
    history->add(replay(text_notice(5, body), 9, 2));
    EXPECT_TRUE(history->records().empty());
}

TEST_F(History, TwoTextsAreTwoRecords) {
    // Asked for again within the minute: the same code, and the same words with another.
    history->add_text(text("m1"), "EXBANK");
    history->add_text(text("m2", OTP_BODY, START + 40), "EXBANK");
    history->add_text(text("m3", "Your Example Bank OTP is 232425. Do not share it.", START + 50), "EXBANK");
    EXPECT_EQ(history->records().size(), 3u);
    history->add(text_notice(1, OTP_BODY, START + 1));
    history->add(text_notice(2, OTP_BODY, START + 41));
    EXPECT_EQ(history->records().size(), 3u);
    for (const auto& record : list()["notifications"])
        EXPECT_EQ(record["can_dismiss"], record["code"] == "481516");
    // Months later the phone may use a handle again.
    clock += 20 * 24 * 3600;
    history->add_text(text("m1", "Your login code is 999000", clock), "EXBANK");
    EXPECT_EQ(history->records().size(), 4u);
}

TEST_F(History, AnUndatedTextIsStillOneRecord) {
    history->add_text(text("m1", OTP_BODY, 0), "EXBANK");
    EXPECT_EQ(only()["dated"], false);
    clock += 3600;
    restart();
    history->add_text(text("m1", OTP_BODY, 0), "EXBANK");
    history->add(text_notice(3, OTP_BODY, clock));
    EXPECT_EQ(only()["timestamp"], START);
}

TEST_F(History, ARemovedTextStaysRemoved) {
    history->add(text_notice(5));
    history->add_text(text("m1"), "EXBANK");
    history->removed_on_phone(5, 1);
    EXPECT_EQ(only()["on_phone"], false);
    history->remove({.app_id = ancs::APP_ID_MESSAGES});
    history->add_text(text("m1"), "EXBANK");
    restart();
    history->add_text(text("m1"), "EXBANK");
    history->add(replay(text_notice(5), 8, 2));
    history->removed_on_phone(8, 2);
    history->add_text(text("m1"), "EXBANK");
    EXPECT_TRUE(history->records().empty());
}

TEST_F(History, ARemovedTextLeavesNoCodeInTheFile) {
    secret::set_retention(Retention::Plaintext);
    history->retention_changed();
    history->add_text(text("m1"), "EXBANK");
    EXPECT_NE(read_file(history_path(Retention::Plaintext)).find("481516"), std::string::npos);
    history->remove({.all = true});
    const auto kept = read_file(history_path(Retention::Plaintext));
    for (const char* secret : {"481516", "Example Bank", "EXBANK", "+15550001"})
        EXPECT_EQ(kept.find(secret), std::string::npos) << secret;
}

TEST_F(History, ATextsReadStateBelongsToTheHistory) {
    auto seen = text("m1");
    seen.read = true;
    history->add_text(seen, "EXBANK");
    EXPECT_EQ(list()["unread"], 0) << "already read on the phone";
    history->add_text(text("m2", "Your login code is 777888", START + 500), "EXBANK");
    EXPECT_EQ(list()["unread"], 1);
    history->mark_read({.all = true}, true);
    restart();
    history->add_text(text("m2", "Your login code is 777888", START + 500), "EXBANK");
    history->add(text_notice(4, "Your login code is 777888", START + 501));
    EXPECT_EQ(list()["unread"], 0) << "another delivery does not make it new";
}

TEST_F(History, TextsShareTheLimits) {
    history->add_text(text("old", OTP_BODY, START - HISTORY_MAX_AGE_SECONDS - 1), "EXBANK");
    EXPECT_TRUE(history->records().empty());

    history->add_text(text("m1"), "EXBANK");
    clock += HISTORY_MAX_AGE_SECONDS - 5;
    EXPECT_EQ(list()["notifications"].size(), 1u);
    clock += 10;
    EXPECT_EQ(list()["notifications"].size(), 0u);
    restart();
    history->add_text(text("m1"), "EXBANK");
    EXPECT_TRUE(history->records().empty());

    for (uint32_t i = 0; i < HISTORY_MAX_NOTIFICATIONS; ++i)
        history->add(make(i + 1, "n" + std::to_string(i), clock + 10 + i));
    history->add_text(text("older than all", OTP_BODY, clock), "EXBANK");
    EXPECT_EQ(history->records().size(), HISTORY_MAX_NOTIFICATIONS);
    history->add_text(text("newest", OTP_BODY, clock + 5000), "EXBANK");
    const auto all = list()["notifications"];
    EXPECT_EQ(all.size(), HISTORY_MAX_NOTIFICATIONS);
    EXPECT_EQ(all[0]["code"], "481516");
}

TEST_F(History, TextsFollowTheRetentionSetting) {
    history->add_text(text("m1"), "EXBANK");
    const auto sealed = read_file(history_path(Retention::Encrypted));
    ASSERT_FALSE(sealed.empty());
    for (const char* secret : {"481516", "Example Bank", "EXBANK", "+15550001", "m1\""})
        EXPECT_EQ(sealed.find(secret), std::string::npos) << secret;
    secret::set_retention(Retention::None);
    history->retention_changed();
    EXPECT_TRUE(history->records().empty());
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
    history->add_text(text("m2", OTP_BODY, START + 900), "EXBANK");
    EXPECT_FALSE(fs::exists(history_path(Retention::Encrypted)));
    EXPECT_FALSE(fs::exists(history_path(Retention::Plaintext)));
}

TEST_F(History, ATextGatheredWhileTheStoreWasLockedIsNotDoubled) {
    history->add_text(text("m1"), "EXBANK");
    const auto id = only()["id"];
    // Everything lands in memory first, then the stored history is read.
    const auto stored = read_file(history_path(Retention::Encrypted));
    fs::remove(history_path(Retention::Encrypted));
    fs::create_directory(history_path(Retention::Encrypted));
    restart();
    history->add(text_notice(5));
    history->add_text(text("m1"), "EXBANK");
    fs::remove(history_path(Retention::Encrypted));
    std::ofstream(history_path(Retention::Encrypted)) << stored;
    const auto record = only();
    EXPECT_EQ(record["code"], "481516");
    EXPECT_EQ(record["can_dismiss"], true);
}

// --- On the phone or not ---

TEST_F(History, RemovedOnThePhoneStaysHere) {
    history->add(make(5, "Ann"));
    history->removed_on_phone(5, 1);
    EXPECT_EQ(only()["on_phone"], false);
    EXPECT_EQ(only()["can_dismiss"], false);
    restart();
    EXPECT_EQ(only()["on_phone"], false);
}

TEST_F(History, ALateRemovalFromAnOldSessionIsIgnored) {
    history->add(make(5, "old"));
    history->add(make(5, "new", START + 60, 2));
    history->removed_on_phone(5, 1);
    history->removed_on_phone(5, 0);
    EXPECT_EQ(list()["notifications"][0]["on_phone"], true);
}

TEST_F(History, AReplayWithoutItMeansItIsGone) {
    history->add(make(5, "dismissed while away"));
    history->add(make(6, "still there", START + 1));
    history->add(replay(make(6, "still there", START + 1), 1, 2));
    EXPECT_GT(scheduled, 0);
    EXPECT_TRUE(history->needs_tick());
    EXPECT_TRUE(list()["notifications"][1]["on_phone"].is_null()) << "decided before the replay was over";
    advance(REPLAY_SETTLE_SECONDS);
    EXPECT_EQ(list()["notifications"][1]["on_phone"], false);
    EXPECT_EQ(list()["notifications"][0]["on_phone"], true);
    EXPECT_FALSE(history->needs_tick());

    // It had been cut short.
    history->add(replay(make(5, "dismissed while away"), 2, 2));
    EXPECT_EQ(history->records().size(), 2u);
    EXPECT_EQ(list()["notifications"][1]["on_phone"], true);
}

// --- Read state and local removal ---

TEST_F(History, MarksReadByIdAppOrAll) {
    history->add(make(1, "a", START));
    auto mail = make(2, "b", START + 1);
    mail.app_id = "com.google.Gmail";
    history->add(mail);
    history->add(make(3, "c", START + 2));
    EXPECT_EQ(list()["unread"], 3);
    events.clear();

    EXPECT_EQ(history->mark_read({.app_id = "com.google.Gmail"}, true), 1u);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0]["command"], "bt_notification_history_changed");
    EXPECT_EQ(events[0]["changed"].size(), 1u) << "a change must not resend the whole list";
    EXPECT_EQ(events[0]["unread"], 2);

    EXPECT_EQ(history->mark_read({.all = true}, true), 2u);
    EXPECT_EQ(list()["unread"], 0);
    events.clear();
    EXPECT_EQ(history->mark_read({.all = true}, true), 0u);
    EXPECT_EQ(history->mark_read({}, false), 0u);
    EXPECT_TRUE(events.empty());
    EXPECT_EQ(history->mark_read({.ids = {history->records()[0].id, "nope"}}, false), 1u);
}

TEST_F(History, RemovingIsLocalAndLasting) {
    auto n = make(5, "Ann");
    n.body = "private words";
    history->add(n);
    const auto id = only()["id"].get<std::string>();
    events.clear();
    EXPECT_EQ(history->remove({.ids = {id}}), 1u);
    EXPECT_TRUE(sent.empty()) << "a local removal reached the phone";
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0]["removed"], nlohmann::json::array({id}));
    EXPECT_TRUE(list()["notifications"].empty());

    restart();
    history->add(replay(n, 1, 2));
    EXPECT_TRUE(history->records().empty()) << "the replay brought it back";
    // Something new under the same uid is worth showing again.
    history->add(make(1, "Ann again", START + 90, 2));
    EXPECT_EQ(only()["title"], "Ann again");
}

TEST_F(History, RemovalLeavesNoTextInTheFile) {
    secret::set_retention(Retention::Plaintext);
    history->retention_changed();
    auto n = make(5, "Ann");
    n.body = "private words";
    history->add(n);
    history->add(make(6, "Bob", START + 1));
    history->remove({.ids = {list()["notifications"][1]["id"]}});
    const std::string text = read_file(history_path(Retention::Plaintext));
    EXPECT_EQ(text.find("private words"), std::string::npos);
    EXPECT_NE(text.find("Bob"), std::string::npos);
}

// --- Dismissing on the phone ---

TEST_F(History, QueuedIsNotDismissed) {
    history->add(make(5, "Ann"));
    const auto id = only()["id"].get<std::string>();
    const auto result = history->dismiss({.ids = {id}});
    EXPECT_EQ(result["requested"], nlohmann::json::array({id}));
    EXPECT_TRUE(result["refused"].empty());
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent[0], (std::pair<uint32_t, uint64_t>{5, 1}));
    EXPECT_EQ(states(id), std::vector<std::string>{"requested"});
    EXPECT_EQ(only()["on_phone"], true) << "reported done on the strength of a queue";
    EXPECT_EQ(only()["dismissing"], true);

    // Asking twice sends once.
    history->dismiss({.ids = {id}});
    EXPECT_EQ(sent.size(), 1u);

    history->removed_on_phone(5, 1);
    EXPECT_EQ(states(id), (std::vector<std::string>{"requested", "confirmed"}));
    EXPECT_EQ(only()["on_phone"], false);
    EXPECT_EQ(only()["dismissing"], false);
}

TEST_F(History, SilenceFromThePhoneIsReportedAsThat) {
    history->add(make(5, "Ann"));
    const auto id = only()["id"].get<std::string>();
    history->dismiss({.ids = {id}});
    advance(DISMISS_CONFIRM_SECONDS - 1);
    EXPECT_EQ(states(id).size(), 1u);
    advance(1);
    EXPECT_EQ(states(id).back(), "unconfirmed:timeout");
    EXPECT_EQ(only()["on_phone"], true);
    EXPECT_FALSE(history->needs_tick());
    // Late, and still the truth.
    history->removed_on_phone(5, 1);
    EXPECT_EQ(only()["on_phone"], false);
}

TEST_F(History, RefusesWhatTheActionWouldNotDismiss) {
    auto call = make(1, "Ann", START + 4);
    call.category = CategoryId::IncomingCall;
    auto active = make(2, "Bob", START + 3);
    active.category = CategoryId::ActiveCall;
    auto fixed = make(3, "fixed", START + 2);
    fixed.has_negative_action = false;
    for (const auto& n : {call, active, fixed, make(4, "gone", START + 1), make(5, "fine", START)})
        history->add(n);
    history->removed_on_phone(4, 1);

    const auto result = history->dismiss({.all = true});
    EXPECT_EQ(result["requested"].size(), 1u);
    ASSERT_EQ(result["refused"].size(), 3u) << "what is already gone needs no refusal";
    for (const auto& refusal : result["refused"])
        EXPECT_EQ(refusal["reason"], "unsupported");
    ASSERT_EQ(sent.size(), 1u) << "a call would have been declined";
    EXPECT_EQ(sent[0].first, 5u);

    const auto named = history->dismiss({.ids = {list()["notifications"][3]["id"], "nope"}});
    ASSERT_EQ(named["refused"].size(), 2u);
    EXPECT_EQ(named["refused"][0]["reason"], "unknown");
    EXPECT_EQ(named["refused"][1]["reason"], "not_on_phone");
}

TEST_F(History, StaleSessionsAreNeverSentTo) {
    history->add(make(5, "Ann"));
    const auto id = only()["id"].get<std::string>();
    restart();
    EXPECT_EQ(history->dismiss({.ids = {id}})["refused"][0]["reason"], "stale");
    EXPECT_TRUE(sent.empty());

    history->add(replay(make(5, "Ann"), 9, 2));
    answer = DismissRequest::Stale;
    EXPECT_EQ(history->dismiss({.ids = {id}})["refused"][0]["reason"], "stale");
    answer = DismissRequest::NotConnected;
    const auto result = history->dismiss({.ids = {id}});
    EXPECT_TRUE(result["requested"].empty());
    EXPECT_EQ(result["refused"][0]["reason"], "not_connected");
    EXPECT_EQ(states(id).back(), "refused:not_connected");
    advance(REPLAY_SETTLE_SECONDS);
    EXPECT_FALSE(history->needs_tick()) << "a refused dismissal was still waited for";
}

TEST_F(History, AReconnectEndsPendingDismissals) {
    history->add(make(5, "Ann"));
    const auto id = only()["id"].get<std::string>();
    history->dismiss({.ids = {id}});
    history->add(make(1, "other", START + 5, 2));
    EXPECT_EQ(states(id).back(), "unconfirmed:timeout");
    history->removed_on_phone(5, 2);
    EXPECT_EQ(history->records()[0].on_phone, OnPhone::Unknown);
}

TEST_F(History, BulkDismissalsGoOutInBatches) {
    for (uint32_t i = 1; i <= 30; ++i)
        history->add(make(i, "n" + std::to_string(i), START + i));
    EXPECT_EQ(history->dismiss({.all = true})["requested"].size(), 30u);
    EXPECT_EQ(sent.size(), DISMISS_BATCH);

    std::set<uint32_t> confirmed;
    while (confirmed.size() < 30) {
        const uint32_t uid = sent[confirmed.size()].first;
        ASSERT_TRUE(confirmed.insert(uid).second);
        history->removed_on_phone(uid, 1);
        EXPECT_LE(sent.size() - confirmed.size(), DISMISS_BATCH);
    }
    EXPECT_EQ(sent.size(), 30u);
    EXPECT_FALSE(history->needs_tick());
}

TEST_F(History, ABusyQueueIsRetriedThenGivenUpOn) {
    history->add(make(5, "Ann"));
    const auto id = only()["id"].get<std::string>();
    answer = DismissRequest::Busy;
    history->dismiss({.ids = {id}});
    EXPECT_TRUE(states(id).empty());
    advance(1);
    answer = DismissRequest::Queued;
    advance(1);
    EXPECT_EQ(sent.size(), 1u);
    history->removed_on_phone(5, 1);

    history->add(make(6, "Bob", START + 1));
    const auto other = list()["notifications"][0]["id"].get<std::string>();
    answer = DismissRequest::Busy;
    history->dismiss({.ids = {other}});
    advance(DISMISS_QUEUE_SECONDS);
    EXPECT_EQ(states(other), std::vector<std::string>{"refused:busy"});
}

// --- Opening ---

TEST_F(History, OpensTheLinuxAppAndMarksRead) {
    history->add(make(5, "Ann"));
    EXPECT_EQ(only()["open_with"], "WhatsApp for Linux");
    const auto id = only()["id"].get<std::string>();
    open_works = false;
    EXPECT_EQ(history->open_app(id)["reason"], "failed");
    EXPECT_FALSE(only()["read"].get<bool>());
    open_works = true;
    EXPECT_TRUE(history->open_app(id)["success"].get<bool>());
    EXPECT_TRUE(only()["read"].get<bool>());

    auto n = make(6, "Bob", START + 1);
    n.app_id = "com.unknown.App";
    history->add(n);
    EXPECT_EQ(history->open_app(list()["notifications"][0]["id"])["reason"], "no_app");
    EXPECT_EQ(history->open_app("nope")["reason"], "unknown");
    EXPECT_EQ(opened.size(), 2u);
}

TEST_F(History, ListsNewestFirstWithinTheLimit) {
    history->add(make(1, "middle", START + 2));
    history->add(make(2, "oldest", START + 1));
    history->add(make(3, "newest", START + 3));
    const auto reply = list(2);
    EXPECT_EQ(reply["command"], "bt_notification_history");
    ASSERT_EQ(reply["notifications"].size(), 2u);
    EXPECT_EQ(reply["notifications"][0]["title"], "newest");
    EXPECT_EQ(reply["notifications"][1]["title"], "middle");
    EXPECT_EQ(reply["total"], 3);
    EXPECT_EQ(reply["unread"], 3);
}
