#pragma once

#include <string>

namespace tether {

    // Whether a text message delivers a one-time code, for keeping it in the notification history.
    //
    // Stricter than otp_extract(), which only feeds an offer to autofill: that one takes any number near a word such
    // as "code" or "confirm", while a wrong answer here files an ordinary text under the codes for a month.
    enum class OtpVerdict {
        // Nothing in it reads as a code being delivered.
        None,
        // A number or code next to wording that may or may not be about signing in, such as "the code is 4821". Left
        // out of the history; the text itself is in Messages either way.
        Ambiguous,
        Likely,
    };

    struct OtpClassification {
        OtpVerdict verdict = OtpVerdict::None;
        // The code without the spaces or dashes it was printed with. Only set for Likely.
        std::string code;
    };

    OtpClassification classify_otp(const std::string& text);

} // namespace tether
