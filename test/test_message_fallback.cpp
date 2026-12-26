#include <gtest/gtest.h>
#include <tether/bluetooth/message_fallback.hpp>

using namespace tether::bluetooth;

namespace {

    constexpr int64_t T = 1'766'700'000;

    ancs::Notification notice(uint32_t uid, const std::string& title, const std::string& body, int64_t at = T) {
        ancs::Notification n;
        n.uid = uid;
        n.app_id = ancs::APP_ID_MESSAGES;
        n.title = title;
        n.body = body;
        n.received = at;
        return n;
    }

    Message text(const std::string& handle, const std::string& body, int64_t at = T) {
        Message m;
        m.handle = handle;
        m.body = body;
        m.timestamp = at;
        return m;
    }

    const std::vector<std::string> ANN = {"Ann", "+15550001234"};
    const std::vector<std::string> BOB = {"Bob", "+15550005678"};

} // namespace

TEST(MessageFallback, ShowsTextsWhileMapIsDown) {
    MessageFallback fallback;
    EXPECT_TRUE(fallback.notified(notice(1, "Ann", "hi"), T));
}

TEST(MessageFallback, LeavesTextsToMapWhileItIsServing) {
    MessageFallback fallback;
    fallback.listed(T);
    EXPECT_FALSE(fallback.notified(notice(1, "Ann", "hi"), T));
    EXPECT_FALSE(fallback.delivered(text("a", "hi"), ANN, T + 5)) << "MAP must show it";
    fallback.listed(T + 5);
    EXPECT_TRUE(fallback.unavailable().empty()) << "shown by both";
}

// MAP can look connected for a minute after it stopped answering.
TEST(MessageFallback, HandsBackWhatMapNeverDelivered) {
    MessageFallback fallback;
    fallback.listed(T);
    EXPECT_FALSE(fallback.notified(notice(1, "Ann", "one"), T + 1));
    EXPECT_FALSE(fallback.notified(notice(2, "Ann", "two"), T + 2));
    const auto held = fallback.unavailable();
    ASSERT_EQ(held.size(), 2u);
    EXPECT_EQ(held[0].body, "one");
    EXPECT_EQ(held[1].body, "two");
    EXPECT_TRUE(fallback.unavailable().empty()) << "handed back twice";
}

// A listing that began before the text arrived says nothing about it.
TEST(MessageFallback, OnlyALaterListingSettlesAText) {
    MessageFallback fallback;
    fallback.listed(T);
    fallback.notified(notice(1, "Ann", "hi"), T + 5);
    fallback.listed(T + 4);
    EXPECT_EQ(fallback.unavailable().size(), 1u);

    fallback.listed(T + 10);
    fallback.notified(notice(2, "Ann", "Liked a message", T + 11), T + 11);
    fallback.listed(T + 20);
    EXPECT_TRUE(fallback.unavailable().empty());
}

TEST(MessageFallback, RecoveryDoesNotRepeatWhatWasShown) {
    MessageFallback fallback;
    EXPECT_TRUE(fallback.notified(notice(1, "Ann", "hi"), T));
    EXPECT_TRUE(fallback.delivered(text("a", "hi"), ANN, T + 600));
    EXPECT_TRUE(fallback.already_shown("a"));
    EXPECT_FALSE(fallback.delivered(text("b", "missed by ANCS", T + 30), ANN, T + 600));
    EXPECT_FALSE(fallback.already_shown("b"));
    fallback.listed(T + 600);
    EXPECT_FALSE(fallback.already_shown("a"));
}

TEST(MessageFallback, EachNotificationAccountsForOneMessage) {
    MessageFallback fallback;
    fallback.notified(notice(1, "Ann", "ok"), T);
    EXPECT_TRUE(fallback.delivered(text("a", "ok"), ANN, T + 60));
    EXPECT_FALSE(fallback.delivered(text("b", "ok", T + 20), ANN, T + 60));
}

TEST(MessageFallback, TheSenderDecidesBetweenEqualTexts) {
    MessageFallback fallback;
    fallback.notified(notice(1, "+1 (555) 000-5678", "ok"), T);
    fallback.listed(T + 1);
    fallback.notified(notice(2, "Ann", "ok", T + 2), T + 2);
    // Ann's is still held, so MAP shows it. Bob's has been shown.
    EXPECT_FALSE(fallback.delivered(text("a", "ok", T + 2), ANN, T + 10));
    EXPECT_TRUE(fallback.delivered(text("b", "ok"), BOB, T + 10));
}

TEST(MessageFallback, TheSameWordsLaterAreANewText) {
    MessageFallback fallback;
    fallback.notified(notice(1, "Ann", "ok"), T);
    EXPECT_FALSE(fallback.delivered(text("a", "ok", T + 3600), ANN, T + 3600));
}

TEST(MessageFallback, CutAndFlattenedCopiesMatch) {
    const std::string full = "a first line that goes on for quite a while\nand a second one after it";
    MessageFallback fallback;
    fallback.notified(notice(1, "Ann", full), T);
    EXPECT_TRUE(fallback.delivered(text("a", "a first line that goes on for quite a while and a sec"), ANN, T));
    fallback.notified(notice(2, "Ann", "no", T + 1), T + 1);
    EXPECT_FALSE(fallback.delivered(text("b", "no way", T + 1), ANN, T + 1));
}

TEST(MessageFallback, MatchesWithoutContent) {
    MessageFallback fallback;
    fallback.notified(notice(1, "", ""), T);
    EXPECT_TRUE(fallback.delivered(text("a", "hi"), ANN, T));
    fallback.notified(notice(2, "Ann", "Attachment: 1 Image", T + 5), T + 5);
    EXPECT_TRUE(fallback.delivered(text("b", "", T + 5), ANN, T + 5));
}

// ANCS can be the slower of the two.
TEST(MessageFallback, ANotificationBehindItsMessageIsNotShown) {
    MessageFallback fallback;
    fallback.listed(T);
    EXPECT_FALSE(fallback.delivered(text("a", "hi"), ANN, T + 1));
    fallback.listed(T + 1);
    EXPECT_TRUE(fallback.unavailable().empty());
    EXPECT_FALSE(fallback.notified(notice(1, "Ann", "hi"), T + 2));
    EXPECT_TRUE(fallback.notified(notice(2, "Ann", "new", T + 3), T + 3));
}

TEST(MessageFallback, AReadTextIsNotHandedBack) {
    MessageFallback fallback;
    fallback.listed(T);
    fallback.notified(notice(1, "Ann", "hi"), T + 1);
    fallback.withdrawn(1);
    EXPECT_TRUE(fallback.unavailable().empty());
}

TEST(MessageFallback, AnUpdateFollowsTheFirstDecision) {
    MessageFallback fallback;
    EXPECT_TRUE(fallback.notified(notice(1, "Ann", "hi"), T));
    EXPECT_TRUE(fallback.notified(notice(1, "Ann", "hi"), T + 1));
    fallback.delivered(text("a", "hi"), ANN, T + 2);
    EXPECT_FALSE(fallback.notified(notice(1, "Ann", "hi"), T + 3)) << "MAP has it now";
    // UIDs start over with each ANCS session.
    EXPECT_TRUE(fallback.notified(notice(1, "Ann", "other", T + 500), T + 500));
}

TEST(MessageFallback, APopupThatWasDeclinedLeavesTheChoiceToMap) {
    MessageFallback fallback;
    const auto hidden = notice(1, "Ann", "hi");
    EXPECT_TRUE(fallback.notified(hidden, T));
    fallback.declined(hidden);
    EXPECT_FALSE(fallback.delivered(text("a", "hi"), ANN, T + 5));
}
