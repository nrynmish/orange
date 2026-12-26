#include <gtest/gtest.h>
#include <tether/otp_classifier.hpp>

using namespace tether;

namespace {

    struct Delivered {
        const char* text;
        const char* code;
    };

    void expect(OtpVerdict verdict, std::initializer_list<const char*> texts) {
        for (const char* text : texts) {
            const auto got = classify_otp(text);
            EXPECT_EQ(static_cast<int>(got.verdict), static_cast<int>(verdict)) << text << " -> " << got.code;
            EXPECT_EQ(got.code, "") << text;
        }
    }

    void expect_codes(std::initializer_list<Delivered> texts) {
        for (const auto& [text, code] : texts) {
            const auto got = classify_otp(text);
            EXPECT_EQ(static_cast<int>(got.verdict), static_cast<int>(OtpVerdict::Likely)) << text;
            EXPECT_EQ(got.code, code) << text;
        }
    }

} // namespace

TEST(OtpClassifier, KnowsTheUsualWordings) {
    expect_codes({
        {"Your OTP is 482913", "482913"},
        {"482913 is your OTP.", "482913"},
        {"Your one-time password is 482913.", "482913"},
        {"One time passcode: 482913", "482913"},
        {"Your verification code is 123456", "123456"},
        {"Your authentication code is 90210", "90210"},
        {"Your login code: 5518", "5518"},
        {"Your log-in code is 5518", "5518"},
        {"Use 482913 as your sign-in code", "482913"},
        {"Your two-factor code is 482913", "482913"},
        {"PayPal: 482913 is your security code. Don't share it.", "482913"},
        {"Password reset code 482913", "482913"},
        {"O.T.P. 482913", "482913"},
        {"YOUR OTP IS 482913. VALID FOR 10 MINUTES.", "482913"},
        {"Your Uber code is 4821. Never share this code.", "4821"},
        {"Hi Sam, your DoorDash code is 482913.", "482913"},
        {"482913 is SECRET OTP for txn of Rs.499.00 on card ending 1234 at AMAZON. Pls do not share", "482913"},
        {"Share OTP 4829 with the delivery partner", "4829"},
        {"Your WhatsApp code: 482-913\nDon't share this code with others", "482913"},
        {"Enter 482913 to sign in to Discord", "482913"},
        {"4821 is the code. It expires in 10 minutes.", "4821"},
        {"Use passcode X7F2QK9 to sign in.", "X7F2QK9"},
    });
}

TEST(OtpClassifier, KnowsTheUsualFormats) {
    expect_codes({
        {"Your OTP is 4821", "4821"},
        {"Your OTP is 48291357", "48291357"},
        {"Your verification code is 482 913", "482913"},
        {"Your verification code is 482-913.", "482913"},
        {"Your verification code is 4829 1357", "48291357"},
        {"G-593012 is your Google verification code.", "593012"},
        {"FB-59301 is your Facebook confirmation code. Don't share it", "59301"},
        {"Your verification code is BH4K-9TRW", "BH4K9TRW"},
        {"Your verification code is a7f3q9", "a7f3q9"},
        {"Your OTP is A1B2C3.", "A1B2C3"},
        {"Your OTP is 012345", "012345"},
        {"Your one-time code is *482913*", "482913"},
        // A code may happen to look like a year.
        {"Your verification code is 2026", "2026"},
        {"Your Apple ID Code is: 482913. Don't share it with anyone.\n@apple.com #482913 %apple.com", "482913"},
        {"<#> 482913 is your code\nFA+9qCX9VSu", "482913"},
    });
}

TEST(OtpClassifier, KnowsACodeOnItsOwnLine) {
    expect_codes({
        {"Your Uber verification code:\n4821", "4821"},
        {"482913\nUse this code to verify your account.", "482913"},
        {"Here is your login code. 482913. Never share it.", "482913"},
    });
}

TEST(OtpClassifier, KnowsAFewOtherLanguages) {
    expect_codes({
        {"Tu código de verificación es 482913", "482913"},
        {"Votre code de vérification est 482913", "482913"},
        {"Ihr Bestätigungscode lautet: 482913", "482913"},
        {"【微信】您的验证码是482913，请勿泄露。", "482913"},
    });
}

TEST(OtpClassifier, PicksTheCodeAmongOtherNumbers) {
    expect_codes({
        {"Your OTP for transaction of Rs. 5,000 at Amazon on card ending 1234 is 482913. Valid for 5 mins.", "482913"},
        {"482913 is the OTP for txn 88912345 of INR 2500 on your card XX4321. Not you? Call 18002662.", "482913"},
        {"OTP for Amazon: 482913. Order 11223344. Expires at 1830.", "482913"},
        {"Ref 987654 for the ticket. Your verification code is 112233.", "112233"},
        {"Dear customer, 482913 is your one time password for login at 10:32 from 10.0.0.1. Do not share.", "482913"},
        {"Your login code is 482913, valid for 1440 minutes", "482913"},
        {"Your code is 482913. See https://example.com/v/77665544 to verify", "482913"},
    });
}

TEST(OtpClassifier, OrdinaryNumbersAreNotCodes) {
    expect(OtpVerdict::None,
           {
               "",
               "Running late, be there at 1830",
               "Call me back on 5551234",
               "My new number is 555-123-4567",
               "Rs 5000 debited from a/c 4321 on 26 Dec. Bal Rs 18200",
               "Your order 8891234 has shipped",
               "Flight 482913 boards at gate 12",
               "The match ended 2026 to 1998 points",
               "Room 4521, see you there!",
               "Your appointment is confirmed for 12302026",
               "Can you log in and check invoice 88213?",
               "Remember the PIN for the garage",
               "Your code is here",
           });
}

TEST(OtpClassifier, OtherKindsOfCodeAreNotCodes) {
    expect(OtpVerdict::None,
           {
               "Get 20% off with promo code SAVE20",
               "Your discount code is WINTER25, shop now",
               "Your zip code 90210 is outside our delivery area",
               "Your tracking code 88912345 is active",
               "Country code 4412 not supported",
               "Your voucher code: 48291357",
               "Your package code 4829 expires tomorrow",
               "Zoom meeting passcode: 482913",
           });
}

TEST(OtpClassifier, WarningsAboutCodesAreNotCodes) {
    expect(OtpVerdict::None,
           {
               "Rs 5000 debited from a/c 4321. Never share your OTP. Call 18002662 for help.",
               "We will never ask for your OTP or password. Report fraud on 1552.",
               "Your OTP has been sent to your email.",
               "An OTP was requested for card ending 4321.",
               "An OTP was requested for card **4321",
               "Your OTP is valid for 1440 minutes",
           });
}

// Kept out of the history, and told apart from None so the daemon can note that it happened.
TEST(OtpClassifier, UnclearOnesAreCalledAmbiguous) {
    expect(OtpVerdict::Ambiguous,
           {
               "The code is 4821",
               "Your PIN is 4821",
               "Passcode: 482913",
               "Confirmation code AB12CD for your flight",
               "Your Airbnb door is open with code 4821",
               "Use code SAVE20 at checkout, valid for 3 days",
               "Bring the OTP slip, counter 4521",
               "Reply 4521 to verify your appointment",
           });
}

TEST(OtpClassifier, IsSafeOnOddInput) {
    expect(OtpVerdict::None, {" ", "\n\n", ".", "otp", "OTP: ", "\xff\xfe code", "code code code", "---"});
    EXPECT_EQ(classify_otp(std::string(100000, '1') + " otp").code, "");
    EXPECT_EQ(classify_otp("Your OTP is 482913\xf0\x9f").code, "482913");
}
