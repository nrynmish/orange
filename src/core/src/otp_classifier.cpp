#include "tether/otp_classifier.hpp"
#include "strings.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

// How it decides, in order:
//
//  1. The text is cut into sentences, and each into words.
//  2. Mentions of a code are looked up in each sentence. "OTP" and "verification code" are strong, a bare "code" or
//     "PIN" is weak, and one that names some other code ("promo code") is none.
//  3. Candidates are words shaped like a code, less those the text says are something else: amounts, card endings,
//     order and phone numbers, durations, links.
//  4. A candidate has to be tied to a mention, by standing next to it or by wording such as "is 123456" or
//     "enter 123456". A strong mention then settles it. A weak one also needs the message to be about signing in.
//
// Whatever has a mention and a candidate but fails step 4 is Ambiguous.
namespace tether {

    namespace {

        using Words = std::set<std::string_view>;

        constexpr size_t MAX_TEXT = 4096;

        struct Word {
            std::string text; // as written
            std::string low;
            size_t begin = 0;
            size_t end = 0;
        };

        struct Sentence {
            std::string text;
            std::vector<Word> words;
        };

        struct Mention {
            size_t begin = 0; // offsets in the sentence
            size_t end = 0;
            bool strong = false;
        };

        struct Candidate {
            size_t first = 0; // words
            size_t last = 0;
            std::string code;
            bool digits = false;
        };

        bool digit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
        bool alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }
        bool all_digits(const std::string& s) { return std::all_of(s.begin(), s.end(), digit); }

        // --- Sentences and words ---

        // Letters outside ASCII separate words. The few non-English mentions are looked up in the text instead.
        std::vector<Word> words_of(const std::string& text) {
            std::vector<Word> out;
            for (size_t i = 0; i < text.size();) {
                if (!alnum(text[i])) {
                    ++i;
                    continue;
                }
                size_t end = i;
                while (end < text.size() && alnum(text[end]))
                    ++end;
                const std::string word = text.substr(i, end - i);
                out.push_back({word, lower(word), i, end});
                i = end;
            }
            return out;
        }

        std::vector<Sentence> sentences_of(const std::string& text) {
            static const Words ABBREVIATIONS = {"rs", "no", "ref", "txn", "mr", "mrs", "ms", "dr", "st", "a", "c"};
            std::vector<Sentence> out;
            size_t begin = 0;
            const auto cut = [&](size_t end) {
                std::string part = trim(text.substr(begin, end - begin));
                if (!part.empty())
                    out.push_back({part, words_of(part)});
                begin = end;
            };
            for (size_t i = 0; i < text.size(); ++i) {
                const char c = text[i];
                if (c == '\n' || c == '\r') {
                    cut(i);
                    continue;
                }
                const bool stop = c == '.' || c == '!' || c == '?' || c == ';';
                if (!stop || (i + 1 < text.size() && !std::isspace(static_cast<unsigned char>(text[i + 1]))))
                    continue;
                if (c == '.') {
                    size_t word = i;
                    while (word > begin && alnum(text[word - 1]))
                        --word;
                    if (ABBREVIATIONS.contains(lower(text.substr(word, i - word))))
                        continue;
                }
                cut(i + 1);
            }
            cut(text.size());
            return out;
        }

        // --- Mentions ---

        // Phrases that need no English around them.
        constexpr std::string_view FOREIGN_MENTIONS[] = {
            "código de verificación",
            "codigo de verificacion",
            "código de verificação",
            "código de seguridad",
            "code de vérification",
            "code de verification",
            "code de sécurité",
            "bestätigungscode",
            "verifizierungscode",
            "codice di verifica",
            "verificatiecode",
            "kod weryfikacyjny",
            "验证码",
            "驗證碼",
            "認証コード",
            "인증번호",
        };

        std::vector<Mention> mentions_of(const Sentence& sentence) {
            static const Words NOUNS = {"code", "pin", "passcode", "password", "passphrase", "token"};
            static const Words PURPOSES = {"verification",
                                           "authentication",
                                           "authenticator",
                                           "auth",
                                           "login",
                                           "signin",
                                           "logon",
                                           "security",
                                           "authorization",
                                           "authorisation",
                                           "activation",
                                           "validation",
                                           "mfa",
                                           "2fa",
                                           "verify"};
            // The second half of "log in code", "two-factor code" and "password reset code".
            static const std::set<std::pair<std::string_view, std::string_view>> PURPOSE_PAIRS = {{"log", "in"},
                                                                                                  {"sign", "in"},
                                                                                                  {"two", "factor"},
                                                                                                  {"2", "factor"},
                                                                                                  {"multi", "factor"},
                                                                                                  {"two", "step"},
                                                                                                  {"2", "step"},
                                                                                                  {"password", "reset"},
                                                                                                  {"second", "factor"}};
            // Codes that are not for signing in, and the ones too often printed on a booking to count by themselves.
            static const Words OTHER_CODES = {
                "promo",    "promotion",   "promotional", "discount", "coupon",     "voucher",  "gift",    "referral",
                "referrer", "invite",      "invitation",  "booking",  "order",      "tracking", "zip",     "postal",
                "post",     "area",        "country",     "dial",     "dialing",    "door",     "gate",    "garage",
                "entry",    "lockbox",     "locker",      "pickup",   "collection", "error",    "status",  "dress",
                "source",   "product",     "item",        "qr",       "bar",        "sort",     "swift",   "ifsc",
                "branch",   "reservation", "offer",       "building", "wifi",       "fi",       "meeting", "party",
                "course",   "class",       "tax",         "color",    "colour",     "morse",    "package", "parcel",
                "delivery"};
            static const Words VERIFYING = {"verify", "authenticate", "login", "signin"};

            const auto& words = sentence.words;
            std::vector<Mention> out;
            const auto word = [&](size_t i) { return i < words.size() ? std::string_view(words[i].low) : ""; };
            const auto add = [&](size_t first, size_t last, bool strong) {
                out.push_back({words[first].begin, words[last].end, strong});
            };
            for (size_t i = 0; i < words.size(); ++i) {
                if (word(i) == "otp" || word(i) == "totp" || word(i) == "otac") {
                    add(i, i, true);
                } else if (word(i) == "o" && word(i + 1) == "t" && word(i + 2) == "p") {
                    add(i, i + 2, true);
                } else if ((word(i) == "one" && word(i + 1) == "time" && NOUNS.contains(word(i + 2)))) {
                    add(i, i + 2, true);
                } else if (word(i) == "onetime" && NOUNS.contains(word(i + 1))) {
                    add(i, i + 1, true);
                } else if ((word(i) == "verification" || word(i) == "authentication") && word(i + 1) == "number") {
                    add(i, i + 1, true);
                } else if (PURPOSES.contains(word(i)) && NOUNS.contains(word(i + 1))) {
                    add(i, i + 1, true);
                    ++i;
                } else if (PURPOSE_PAIRS.contains({word(i), word(i + 1)}) && NOUNS.contains(word(i + 2))) {
                    add(i, i + 2, true);
                    i += 2;
                } else if (NOUNS.contains(word(i))) {
                    if (i == 0 || !OTHER_CODES.contains(word(i - 1)))
                        add(i, i, false);
                } else if (word(i) == "to" &&
                           (VERIFYING.contains(word(i + 1)) || PURPOSE_PAIRS.contains({word(i + 1), word(i + 2)}))) {
                    // "Enter 123456 to sign in" names no code at all.
                    add(i, i + 1, false);
                }
            }

            const std::string low = lower(sentence.text);
            for (const std::string_view phrase : FOREIGN_MENTIONS)
                if (const size_t at = low.find(phrase); at != std::string::npos)
                    out.push_back({at, at + phrase.size(), true});
            return out;
        }

        // --- Candidates ---

        // Whether the word is part of a link, an address or an e-mail address. "@example.com #123456", which marks a
        // code for browsers, is not one.
        bool in_link(const Sentence& sentence, const Word& word) {
            const auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
            size_t begin = word.begin;
            size_t end = word.end;
            while (begin > 0 && !space(sentence.text[begin - 1]))
                --begin;
            while (end < sentence.text.size() && !space(sentence.text[end]))
                ++end;
            const std::string chunk = lower(sentence.text.substr(begin, end - begin));
            return chunk.find("://") != std::string::npos || chunk.find('/') != std::string::npos ||
                   chunk.starts_with("www.") || chunk.find('@') != std::string::npos;
        }

        // Whether the words first..last are printed as the text says something else than a code.
        bool is_something_else(const Sentence& sentence, size_t first, size_t last) {
            static const Words CURRENCIES = {
                "rs", "inr", "usd", "eur", "gbp", "aud", "cad", "aed", "sgd", "chf", "jpy"};
            static const Words NAMED = {// of a card or an account
                                        "ending",
                                        "ends",
                                        "card",
                                        "account",
                                        "acct",
                                        "ac",
                                        "xx",
                                        "xxx",
                                        "xxxx",
                                        // references
                                        "order",
                                        "ref",
                                        "reference",
                                        "txn",
                                        "transaction",
                                        "booking",
                                        "flight",
                                        "invoice",
                                        "ticket",
                                        "tracking",
                                        "awb",
                                        "case",
                                        "policy",
                                        "bill",
                                        "id",
                                        "train",
                                        "bus",
                                        "room",
                                        "flat",
                                        // phone numbers
                                        "call",
                                        "dial",
                                        "phone",
                                        "tel",
                                        "telephone",
                                        "mobile",
                                        "helpline",
                                        "contact",
                                        "whatsapp",
                                        "sms",
                                        "to",
                                        // times and amounts
                                        "till",
                                        "until",
                                        "by",
                                        "before",
                                        "at",
                                        "after",
                                        "for",
                                        "within",
                                        "in",
                                        "on",
                                        "from",
                                        "of",
                                        "than",
                                        "upto",
                                        "expires",
                                        "expire",
                                        "worth"};
            static const Words FILLERS = {"no", "number", "num", "with", "in", "id"};
            static const Words UNITS = {"minutes", "minute", "mins",  "min",     "hours",   "hour",   "hrs",
                                        "hr",      "days",   "day",   "seconds", "secs",    "sec",    "am",
                                        "pm",      "km",     "kg",    "gb",      "mb",      "points", "miles",
                                        "people",  "times",  "years", "weeks",   "percent", "off"};
            static const Words MONTHS = {"jan",  "feb",     "mar",       "apr",     "may",      "jun",
                                         "jul",  "aug",     "sep",       "sept",    "oct",      "nov",
                                         "dec",  "january", "february",  "march",   "april",    "june",
                                         "july", "august",  "september", "october", "november", "december"};

            const auto& words = sentence.words;
            const std::string& text = sentence.text;
            const size_t begin = words[first].begin;
            const size_t end = words[last].end;
            const auto ends_with = [&](std::string_view symbol) {
                size_t at = begin;
                while (at > 0 && text[at - 1] == ' ')
                    --at;
                return at >= symbol.size() && text.compare(at - symbol.size(), symbol.size(), symbol) == 0;
            };
            for (const std::string_view symbol : {"$", "€", "£", "₹", "¥", "+", "•"})
                if (ends_with(symbol))
                    return true;
            // **1234 is masked, *482913* is only emphasised.
            const bool starred = end < text.size() && text[end] == '*';
            if (ends_with("*") != starred || (end < text.size() && text[end] == '%'))
                return true;
            // 10.30, 5,000, 12:45, 1/2: part of something longer.
            const auto joins = [](char c) { return c == '.' || c == ',' || c == ':' || c == '/' || c == '-'; };
            if (begin >= 2 && joins(text[begin - 1]) && digit(text[begin - 2]))
                return true;
            if (end + 1 < text.size() && joins(text[end]) && digit(text[end + 1]))
                return true;
            // More groups of digits, as in a phone or card number.
            const auto group = [&](size_t i) { return all_digits(words[i].text); };
            if (first > 0 && group(first - 1) && words[first - 1].end + 1 == begin)
                return true;
            if (last + 1 < words.size() && group(last + 1) && end + 1 == words[last + 1].begin)
                return true;

            if (last + 1 < words.size()) {
                const std::string_view next = words[last + 1].low;
                if (UNITS.contains(next) || CURRENCIES.contains(next) || MONTHS.contains(next))
                    return true;
            }
            size_t before = first;
            if (before == 0)
                return false;
            --before;
            if (CURRENCIES.contains(words[before].low) || MONTHS.contains(words[before].low))
                return true;
            while (before > 0 && FILLERS.contains(words[before].low) && !NAMED.contains(words[before].low))
                --before;
            return NAMED.contains(words[before].low);
        }

        std::vector<Candidate> candidates_of(const Sentence& sentence) {
            const auto& words = sentence.words;
            const std::string& text = sentence.text;
            std::vector<Candidate> out;
            // Joined by exactly one space or dash.
            const auto joined = [&](size_t i, bool dash_only) {
                if (i + 1 >= words.size() || words[i].end + 1 != words[i + 1].begin)
                    return false;
                return text[words[i].end] == '-' || (!dash_only && text[words[i].end] == ' ');
            };
            const auto shouted = [](const std::string& s) {
                return std::none_of(s.begin(), s.end(), [](char c) { return c >= 'a' && c <= 'z'; });
            };
            const auto add = [&](size_t first, size_t last, std::string code, bool digits) {
                if (!in_link(sentence, words[first]) && !is_something_else(sentence, first, last))
                    out.push_back({first, last, std::move(code), digits});
            };
            for (size_t i = 0; i < words.size(); ++i) {
                const std::string& word = words[i].text;
                if (all_digits(word)) {
                    // 123 456, 1234-5678
                    if ((word.size() == 3 || word.size() == 4) && joined(i, false) && all_digits(words[i + 1].text) &&
                        words[i + 1].text.size() == word.size()) {
                        add(i, i + 1, word + words[i + 1].text, true);
                        ++i;
                    } else if (word.size() >= 4 && word.size() <= 8) {
                        add(i, i, word, true);
                    }
                    continue;
                }
                const auto digits = std::count_if(word.begin(), word.end(), digit);
                // BH4K-9TRW, where either half may be all letters.
                if (word.size() >= 3 && word.size() <= 5 && shouted(word) && joined(i, true) &&
                    shouted(words[i + 1].text) && words[i + 1].text.size() == word.size() &&
                    !all_digits(words[i + 1].text)) {
                    const std::string code = word + words[i + 1].text;
                    if (std::any_of(code.begin(), code.end(), digit)) {
                        add(i, i + 1, code, false);
                        ++i;
                    }
                    continue;
                }
                if (digits == 0 || word.size() < 5 || word.size() > 10)
                    continue;
                // XX1234 is a masked number.
                if (words[i].low.starts_with("xx"))
                    continue;
                // 10minutes, 2nd and iPhone15 are words with a number at one end. In capitals it can be either.
                const size_t letters_at = word.find_first_not_of("0123456789");
                const bool number_at_an_end =
                    std::all_of(
                        word.begin() + static_cast<long>(letters_at), word.end(), [](char c) { return !digit(c); }) ||
                    word.find_first_of("0123456789") + static_cast<size_t>(digits) == word.size();
                if (!shouted(word) && number_at_an_end)
                    continue;
                add(i, i, word, false);
            }
            return out;
        }

        // --- Tying them together ---

        // Whether the wording around a candidate hands it over as the mentioned code.
        bool is_tied(const Sentence& sentence, const Candidate& candidate, const std::vector<Mention>& mentions) {
            static const Words BEFORE = {
                "is", "are", "use", "enter", "type", "input", "es", "est", "ist", "lautet", "jest"};
            static const Words AFTER = {"is", "as", "es", "est", "ist", "jest"};
            const auto& words = sentence.words;
            const size_t begin = words[candidate.first].begin;
            const size_t end = words[candidate.last].end;

            for (const Mention& mention : mentions) {
                const size_t from = std::min(end, mention.end);
                const size_t to = std::max(begin, mention.begin);
                if (std::none_of(
                        words.begin(), words.end(), [&](const Word& w) { return w.begin >= from && w.end <= to; }))
                    return true;
            }
            // G-593012
            size_t first = candidate.first;
            if (first > 0 && words[first - 1].text.size() <= 3 && words[first - 1].end + 1 == begin &&
                sentence.text[begin - 1] == '-')
                --first;
            if (first == 0 || BEFORE.contains(words[first - 1].low))
                return true;
            // A colon counts from a mention on, as in "OTP for Amazon: 482913".
            const std::string gap =
                sentence.text.substr(words[first - 1].end, words[first].begin - words[first - 1].end);
            if (gap.find_first_of(":=#") != std::string::npos &&
                std::any_of(mentions.begin(), mentions.end(), [&](const Mention& m) { return m.end <= begin; }))
                return true;
            return candidate.last + 1 < words.size() && AFTER.contains(words[candidate.last + 1].low);
        }

        bool has_any(const std::string& text, std::initializer_list<std::string_view> phrases) {
            return std::any_of(phrases.begin(), phrases.end(), [&](std::string_view phrase) {
                return text.find(phrase) != std::string::npos;
            });
        }

    } // namespace

    OtpClassification classify_otp(const std::string& input) {
        if (input.empty() || input.size() > MAX_TEXT)
            return {};

        std::string text = input;
        // Typographic apostrophes, so "don’t share" reads like the rest.
        for (size_t at = 0; (at = text.find("\u2019", at)) != std::string::npos;)
            text.replace(at, 3, "'");
        const std::string low = lower(text);

        const bool warns = has_any(low,
                                   {"not share",
                                    "n't share",
                                    "never share",
                                    "not disclose",
                                    "never disclose",
                                    "not forward",
                                    "never ask",
                                    "not ask",
                                    "with anyone",
                                    "to anyone",
                                    "didn't request",
                                    "did not request",
                                    "not requested",
                                    "wasn't you",
                                    "was not you",
                                    "not you,"});
        const bool signs_in = has_any(low,
                                      {"verify",
                                       "verification",
                                       "log in",
                                       "login",
                                       "log-in",
                                       "sign in",
                                       "sign-in",
                                       "signing in",
                                       "authenticat",
                                       "2fa",
                                       "two-factor",
                                       "two factor",
                                       "your identity"});
        const bool expires = has_any(low, {"expire", "valid for", "valid till", "valid until"});
        // WebOTP's closing line and Android's opening one mark a code for programs.
        const bool marked = low.starts_with("<#>") || has_any(low, {"\n@"});
        const auto sentences = sentences_of(text);
        // What a bare "code" may belong to instead.
        static const Words OTHER_CONTEXTS = {
            "discount",    "coupon",  "voucher", "cashback",  "checkout",    "sale",   "promo",  "booking",
            "reservation", "flight",  "hotel",   "itinerary", "appointment", "parcel", "locker", "pickup",
            "meeting",     "webinar", "zoom",    "wifi",      "door",        "gate"};
        const bool other_context =
            has_any(low, {"% off", "pick up", "wi-fi", "gift card"}) ||
            std::any_of(sentences.begin(), sentences.end(), [](const Sentence& sentence) {
                return std::any_of(sentence.words.begin(), sentence.words.end(), [](const Word& word) {
                    return OTHER_CONTEXTS.contains(word.low);
                });
            });

        std::vector<std::vector<Mention>> mentions;
        std::vector<std::vector<Candidate>> candidates;
        size_t total = 0;
        for (const auto& sentence : sentences) {
            mentions.push_back(mentions_of(sentence));
            candidates.push_back(candidates_of(sentence));
            total += candidates.back().size();
        }

        struct Pick {
            int rank = 0;
            std::string code;
        };
        std::optional<Pick> best;
        bool unclear = false;
        for (size_t i = 0; i < sentences.size(); ++i) {
            for (const auto& candidate : candidates[i]) {
                const std::vector<Mention>* around = &mentions[i];
                bool tied = false;
                size_t mentioned_in = i;
                if (!around->empty()) {
                    tied = is_tied(sentences[i], candidate, *around);
                } else {
                    // By itself, before or after the sentence that says what it is.
                    const bool alone = candidate.last - candidate.first + 1 == sentences[i].words.size();
                    if (i > 0 && !mentions[i - 1].empty())
                        mentioned_in = i - 1;
                    else if (i + 1 < sentences.size() && !mentions[i + 1].empty())
                        mentioned_in = i + 1;
                    else
                        continue;
                    if (!alone)
                        continue;
                    around = &mentions[mentioned_in];
                    tied = true;
                }

                const bool strong =
                    std::any_of(around->begin(), around->end(), [](const Mention& mention) { return mention.strong; });
                bool likely = false;
                if (strong) {
                    // Untied, it still has to be the code when nothing else could be.
                    likely = tied || (total == 1 && candidate.digits && (warns || expires));
                } else if (tied && !other_context) {
                    const auto& words = sentences[mentioned_in].words;
                    const auto has = [&](std::string_view wanted) {
                        return std::any_of(words.begin(), words.end(), [&](const Word& w) { return w.low == wanted; });
                    };
                    // "Your Uber code is 4821" is how it is handed over. "Your PIN is 4821" may be the door's.
                    const bool issued = has("your") && has("code") && candidate.digits;
                    likely = warns || signs_in || marked || issued || (expires && candidate.digits);
                }
                if (!likely) {
                    unclear = true;
                    continue;
                }
                const int rank = (strong ? 4 : 0) + (tied ? 2 : 0) + (candidate.digits ? 1 : 0);
                if (!best || rank > best->rank)
                    best = Pick{rank, candidate.code};
            }
        }
        if (best)
            return {OtpVerdict::Likely, best->code};
        return {unclear ? OtpVerdict::Ambiguous : OtpVerdict::None, {}};
    }

} // namespace tether
