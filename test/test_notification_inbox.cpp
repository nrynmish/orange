#include "../src/ui_common/notification_inbox.hpp"
#include <gtest/gtest.h>

using nlohmann::json;
using namespace tether::ui;
using Update = NotificationInbox::Update;

namespace {

    json item(const std::string& id, const std::string& app, int64_t at, bool read = false) {
        return {{"id", id},
                {"app_id", "id." + app},
                {"app_name", app},
                {"title", "title " + id},
                {"body", "body " + id},
                {"timestamp", at},
                {"read", read},
                {"on_phone", nullptr}};
    }

    NotificationInbox inbox_of(json items, int unread) {
        NotificationInbox inbox;
        EXPECT_EQ(
            inbox.handle(
                {{"command", "bt_notification_history"}, {"notifications", std::move(items)}, {"unread", unread}}),
            Update::Changed);
        return inbox;
    }

    json change(json changed, json removed, int unread) {
        return {{"command", "bt_notification_history_changed"},
                {"changed", std::move(changed)},
                {"removed", std::move(removed)},
                {"unread", unread}};
    }

    std::string ids(const std::vector<const InboxItem*>& items) {
        std::string out;
        for (const auto* i : items)
            out += i->id;
        return out;
    }

} // namespace

TEST(NotificationInbox, GroupsByAppNewestFirst) {
    const auto inbox =
        inbox_of({item("a", "Mail", 10), item("b", "Chat", 40), item("c", "Mail", 30), item("d", "Chat", 20)}, 4);
    EXPECT_EQ(ids(inbox.select({})), "bdca");
    const auto apps = inbox.apps();
    ASSERT_EQ(apps.size(), 2u);
    EXPECT_EQ(apps[0].name, "Chat");
    EXPECT_EQ(apps[1].total, 2u);
}

TEST(NotificationInbox, Filters) {
    const auto inbox = inbox_of({item("a", "Mail", 30), item("b", "Chat", 20, true), item("c", "Café", 10)}, 2);
    EXPECT_EQ(ids(inbox.select({.app_id = "id.Mail"})), "a");
    EXPECT_EQ(ids(inbox.select({.unread_only = true})), "ac");
    EXPECT_EQ(ids(inbox.select({.unread_only = true, .keep = "b"})), "abc") << "the one being read vanished";
    EXPECT_EQ(ids(inbox.select({.search = "CAFE"})), "c");
    EXPECT_EQ(ids(inbox.select({.search = "body b"})), "b");
    EXPECT_EQ(ids(inbox.select({.app_id = "id.Mail", .search = "chat"})), "");
}

TEST(NotificationInbox, AppliesTargetedChanges) {
    auto inbox = inbox_of({item("a", "Mail", 10), item("b", "Chat", 20)}, 2);
    EXPECT_EQ(inbox.handle(change({item("a", "Mail", 10, true)}, {}, 1)), Update::Changed);
    EXPECT_TRUE(inbox.find("a")->read);
    EXPECT_EQ(inbox.unread(), 1u);
    inbox.handle(change({item("c", "Mail", 20)}, {"b"}, 2));
    EXPECT_EQ(inbox.find("b"), nullptr);
    EXPECT_EQ(inbox.items().front().id, "c");
    EXPECT_EQ(inbox.items().size(), 2u);
}

TEST(NotificationInbox, AsksAgainAfterAReset) {
    auto inbox = inbox_of({item("a", "Mail", 10)}, 1);
    auto reset = change(json::array(), json::array(), 7);
    reset["reset"] = true;
    EXPECT_EQ(inbox.handle(reset), Update::Reload);
    EXPECT_EQ(inbox.unread(), 7u);
    EXPECT_EQ(inbox.handle({{"command", "bt_notification"}}), Update::Ignored);
}

TEST(NotificationInbox, CountsUnreadBeforeTheListArrives) {
    NotificationInbox inbox;
    EXPECT_FALSE(inbox.loaded());
    inbox.handle(change({item("a", "Mail", 10)}, json::array(), 3));
    EXPECT_EQ(inbox.unread(), 3u);
    EXPECT_TRUE(inbox.items().empty());
}

TEST(NotificationInbox, SurvivesOddPayloads) {
    auto inbox = inbox_of({5, json::object(), {{"id", "x"}, {"title", 3}, {"timestamp", "soon"}, {"read", 1}}}, 0);
    ASSERT_EQ(inbox.items().size(), 1u);
    EXPECT_EQ(inbox.items()[0].primary(), "New notification");
    EXPECT_FALSE(inbox.items()[0].on_phone.has_value());
    inbox.handle({{"command", "bt_notification_history_changed"}, {"changed", 4}, {"removed", {1}}});
    EXPECT_EQ(inbox.items().size(), 1u);
}

TEST(NotificationInbox, SplitsTheText) {
    InboxItem one{.title = "T", .subtitle = "S", .body = "B"};
    EXPECT_EQ(one.primary(), "T");
    EXPECT_EQ(one.secondary(), "S\nB");
    InboxItem two{.subtitle = "S", .body = "B"};
    EXPECT_EQ(two.primary(), "B");
    EXPECT_EQ(two.secondary(), "S");
}

TEST(NotificationInbox, TextsWithACodeAreNamedAndFound) {
    json sms = item("a", "Messages", 30);
    sms.update({{"kind", "sms_code"}, {"code", "481516"}, {"title", "EXBANK"}, {"body", "Your OTP is 481 516"}});
    const auto inbox = inbox_of({sms, item("b", "Mail", 20)}, 2);
    ASSERT_NE(inbox.find("a"), nullptr);
    EXPECT_TRUE(inbox.find("a")->sms_code);
    EXPECT_EQ(inbox.find("a")->code, "481516");
    EXPECT_EQ(inbox.find("a")->primary(), "EXBANK");
    EXPECT_EQ(inbox.find("a")->secondary(), "Your OTP is 481 516");
    EXPECT_FALSE(inbox.find("b")->sms_code);
    EXPECT_NE(inbox.apps()[1].name.find("OTP"), std::string::npos);
    for (const char* wanted : {"481516", "481 516", "exbank", "sms"})
        EXPECT_EQ(ids(inbox.select({.search = wanted})), "a") << wanted;
}

TEST(NotificationInbox, NeverCallsAQueuedDismissalDone) {
    EXPECT_EQ(dismissal_problem({{"state", "confirmed"}, {"reason", ""}}), "");
    EXPECT_EQ(dismissal_problem({{"state", "requested"}, {"reason", ""}}), "");
    EXPECT_NE(dismissal_problem({{"state", "unconfirmed"}, {"reason", "timeout"}}).find("did not confirm"),
              std::string::npos);
    EXPECT_NE(dismissal_problem({{"id", "a"}, {"reason", "something new"}}), "");
    EXPECT_EQ(dismiss_result_text({{"refused", json::array()}}), "");
    const json refusal{{"id", "a"}, {"reason", "unsupported"}};
    EXPECT_NE(dismiss_result_text({{"refused", {refusal, refusal}}}).find("2 notifications"), std::string::npos);
    EXPECT_EQ(open_problem({{"success", true}}), "");
    EXPECT_NE(open_problem({{"success", false}, {"reason", "no_app"}}), "");
}
