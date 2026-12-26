#include "tether/bluetooth/notification_history.hpp"
#include "../strings.hpp"
#include "tether/bluetooth/ancs/protocol.hpp"
#include "tether/bluetooth/message_fallback.hpp"
#include "tether/core.hpp"
#include "tether/log.hpp"
#include "tether/paths.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace tether::bluetooth {

    NotificationHistory* g_notification_history = nullptr;

    namespace {

        // Superseded lines tolerated before the file is rewritten.
        constexpr size_t COMPACT_AFTER_LINES = 256;
        // More changes than this in one go are cheaper as one rewrite.
        constexpr size_t APPEND_MAX_LINES = 32;
        // How much of a text identifies it, along with its code. Either copy can be cut short, but not below this.
        constexpr size_t TEXT_PRINT_LENGTH = 160;

        std::string hex(const unsigned char* bytes, size_t length) {
            static constexpr char DIGITS[] = "0123456789abcdef";
            std::string out;
            out.reserve(length * 2);
            for (size_t i = 0; i < length; ++i) {
                out += DIGITS[bytes[i] >> 4];
                out += DIGITS[bytes[i] & 0xf];
            }
            return out;
        }

        std::string new_id() {
            unsigned char bytes[16];
            if (RAND_bytes(bytes, sizeof(bytes)) == 1)
                return hex(bytes, sizeof(bytes));
            static uint64_t counter = 0;
            return "n" + std::to_string(std::time(nullptr)) + "-" + std::to_string(++counter);
        }

        std::string digest(const HistoryRecord& record) {
            std::string text;
            const auto add = [&](const std::string& part) { text += std::to_string(part.size()) + ":" + part; };
            add(record.app_id);
            if (record.text) {
                // Not the sender, who can be a number in one copy and a name in the other.
                add(record.code);
                add(flatten(record.body).substr(0, TEXT_PRINT_LENGTH));
            } else {
                for (const std::string* part : {&record.title, &record.subtitle, &record.body})
                    add(*part);
            }
            unsigned char hash[EVP_MAX_MD_SIZE];
            unsigned int length = 0;
            if (EVP_Digest(text.data(), text.size(), hash, &length, EVP_sha256(), nullptr) != 1)
                return text;
            return hex(hash, length);
        }

        bool is_blank(const HistoryRecord& record) {
            return record.title.empty() && record.subtitle.empty() && record.body.empty();
        }

        bool clears_on_dismiss(const HistoryRecord& record) {
            ancs::Notification probe;
            probe.category = record.category;
            probe.has_negative_action = record.negative_action;
            return ancs::clears_on_dismiss(probe);
        }

        Retention other_mode(Retention mode) {
            return mode == Retention::Encrypted ? Retention::Plaintext : Retention::Encrypted;
        }

        bool write_all(int fd, const std::string& text) {
            size_t written = 0;
            while (written < text.size()) {
                const ssize_t n = ::write(fd, text.data() + written, text.size() - written);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0)
                    return false;
                written += static_cast<size_t>(n);
            }
            return true;
        }

        // Never readable by others, not even while it is being written.
        bool replace_file(const std::string& path, const std::string& body) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
            const std::string tmp = path + ".tmp";
            std::filesystem::remove(tmp, ec);
            const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            if (fd < 0) {
                debug::log(ERR, "bluetooth: cannot write {}: {}", tmp, std::strerror(errno));
                return false;
            }
            const bool written = write_all(fd, body) && ::fsync(fd) == 0;
            ::close(fd);
            if (written)
                std::filesystem::rename(tmp, path, ec);
            if (!written || ec) {
                debug::log(ERR, "bluetooth: cannot replace {}", path);
                std::filesystem::remove(tmp, ec);
                return false;
            }
            return true;
        }

        // Not synced: a power cut costs the last lines, and a torn one is skipped on loading.
        bool append_file(const std::string& path, const std::string& body) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
            const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
            if (fd < 0)
                return false;
            const bool written = write_all(fd, body);
            ::close(fd);
            return written;
        }

        void remove_file(const std::string& path) {
            std::error_code ec;
            if (path.empty())
                return;
            std::filesystem::remove(path, ec);
            if (ec)
                debug::log(ERR, "bluetooth: cannot delete {}: {}", path, ec.message());
            std::filesystem::remove(path + ".tmp", ec);
        }

    } // namespace

    std::string history_path(Retention mode) {
        const std::filesystem::path dir = paths::data_dir();
        if (dir.empty() || mode == Retention::None)
            return {};
        return (dir / (mode == Retention::Encrypted ? "notifications.ndjson.enc" : "notifications.ndjson")).string();
    }

    NotificationHistory::NotificationHistory(Hooks hooks) : hooks_(std::move(hooks)) {}

    int64_t NotificationHistory::now() const {
        return hooks_.now ? hooks_.now() : static_cast<int64_t>(std::time(nullptr));
    }

    // --- What clients see ---

    nlohmann::json NotificationHistory::to_json(const Entry& entry) const {
        const HistoryRecord& record = entry.record;
        nlohmann::json j{
            {"id", record.id},
            {"app_id", record.app_id},
            {"app_name", record.app_name},
            {"title", record.title},
            {"subtitle", record.subtitle},
            {"body", record.body},
            {"category", static_cast<int>(record.category)},
            {"timestamp", record.timestamp},
            {"dated", record.dated},
            {"silent", record.silent},
            {"read", record.read},
            {"positive_action", record.positive_action},
            {"negative_action", record.negative_action},
            {"can_dismiss", entry.uid.has_value() && clears_on_dismiss(record)},
            {"dismissing", dismissing(record.id)},
        };
        j["on_phone"] = record.on_phone == OnPhone::Unknown ? nlohmann::json(nullptr)
                                                            : nlohmann::json(record.on_phone == OnPhone::Present);
        if (record.text) {
            j["kind"] = "sms_code";
            j["code"] = record.code;
            j["address"] = record.address;
        }
        auto app = linux_apps_.find(record.app_id);
        if (app == linux_apps_.end())
            app = linux_apps_.emplace(record.app_id, hooks_.app_for ? hooks_.app_for(record.app_id) : "").first;
        j["open_with"] = app->second;
        return j;
    }

    size_t NotificationHistory::unread() const {
        return static_cast<size_t>(std::count_if(
            entries_.begin(), entries_.end(), [](const Entry& entry) { return !entry.hidden && !entry.record.read; }));
    }

    void NotificationHistory::publish_change(const std::vector<std::string>& changed,
                                             const std::vector<std::string>& removed) {
        if (!hooks_.publish || (changed.empty() && removed.empty()))
            return;
        nlohmann::json records = nlohmann::json::array();
        const std::unordered_set<std::string> ids(changed.begin(), changed.end());
        for (const auto& entry : entries_)
            if (!entry.hidden && ids.contains(entry.record.id))
                records.push_back(to_json(entry));
        if (records.empty() && removed.empty())
            return;
        hooks_.publish({{"command", "bt_notification_history_changed"},
                        {"changed", std::move(records)},
                        {"removed", removed},
                        {"unread", unread()}});
    }

    void NotificationHistory::publish_reset() {
        if (hooks_.publish)
            hooks_.publish({{"command", "bt_notification_history_changed"},
                            {"reset", true},
                            {"changed", nlohmann::json::array()},
                            {"removed", nlohmann::json::array()},
                            {"unread", unread()}});
    }

    void NotificationHistory::publish_dismissal(const std::string& id, const char* state, const char* reason) {
        if (hooks_.publish)
            hooks_.publish(
                {{"command", "bt_notification_dismissal"}, {"id", id}, {"state", state}, {"reason", reason}});
    }

    // --- Finding records ---

    const NotificationHistory::Entry* NotificationHistory::find(const std::string& id) const {
        const auto it =
            std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.record.id == id; });
        return it == entries_.end() ? nullptr : &*it;
    }

    NotificationHistory::Entry* NotificationHistory::find(const std::string& id) {
        return const_cast<Entry*>(std::as_const(*this).find(id));
    }

    NotificationHistory::Entry* NotificationHistory::find_uid(uint32_t uid) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
            return entry.uid.has_value() && *entry.uid == uid;
        });
        return it == entries_.end() ? nullptr : &*it;
    }

    // The delivery time tells two notifications with the same text apart. Without one, only the phone's word that
    // this is a replay makes it the same notification.
    NotificationHistory::Entry* NotificationHistory::find_replayed(const Entry& incoming, bool pre_existing) {
        Entry* fallback = nullptr;
        for (auto& entry : entries_) {
            // Part of this session already, so it is another notification.
            if (entry.uid || entry.record.app_id != incoming.record.app_id ||
                entry.record.dated != incoming.record.dated)
                continue;
            if (incoming.record.dated) {
                if (entry.record.timestamp != incoming.record.timestamp)
                    continue;
                // Recorded, or replayed, while contents were switched off.
                if (entry.print != incoming.print && !entry.blank && !incoming.blank)
                    continue;
            } else if (!pre_existing || entry.print != incoming.print || incoming.blank) {
                continue;
            }
            if (entry.awaiting_replay && entry.print == incoming.print)
                return &entry;
            if (!fallback)
                fallback = &entry;
        }
        return fallback;
    }

    // The phone's id for a text settles it, but can be given to another text after a pairing is renewed. The two copies
    // of one text are dated by the phone's clock, a little apart. An undated copy is matched by its content alone.
    bool NotificationHistory::same_text(const Entry& a, const Entry& b) {
        if (!a.record.text || !b.record.text)
            return false;
        const bool same_content = a.print == b.print;
        const bool dated = a.record.dated && b.record.dated;
        const int64_t apart = std::abs(a.record.timestamp - b.record.timestamp);
        if (!a.record.handle.empty() && !b.record.handle.empty()) {
            if (a.record.handle == b.record.handle)
                return same_content || (dated && apart <= FALLBACK_MATCH_SECONDS);
            // Two texts, unless the phone renumbered them: a code asked for again is often the same code.
            return same_content && dated && apart == 0;
        }
        return same_content && (!dated || apart <= FALLBACK_MATCH_SECONDS);
    }

    NotificationHistory::Entry* NotificationHistory::find_text(const Entry& incoming) {
        Entry* best = nullptr;
        const auto apart = [&](const Entry& entry) {
            return std::abs(entry.record.timestamp - incoming.record.timestamp);
        };
        for (auto& entry : entries_) {
            if (!same_text(entry, incoming))
                continue;
            if (!incoming.record.handle.empty() && entry.record.handle == incoming.record.handle)
                return &entry;
            // Part of this session under another uid, so it is another notification.
            if (entry.uid && incoming.uid && entry.uid != incoming.uid)
                continue;
            if (!best || apart(entry) < apart(*best))
                best = &entry;
        }
        return best;
    }

    // --- From the phone ---

    void NotificationHistory::begin_session(uint64_t session) {
        session_ = session;
        for (auto& entry : entries_) {
            entry.uid.reset();
            if (entry.record.on_phone != OnPhone::Gone || entry.presumed_gone) {
                entry.presumed_gone = false;
                entry.record.on_phone = OnPhone::Unknown;
                entry.awaiting_replay = true;
            }
        }
        const auto pending = std::move(dismissals_);
        dismissals_.clear();
        for (const auto& dismissal : pending)
            publish_dismissal(
                dismissal.id, dismissal.sent ? "unconfirmed" : "refused", dismissal.sent ? "timeout" : "stale");
        linux_apps_.clear();
        // Everybody's state is up in the air at once.
        publish_reset();
    }

    void NotificationHistory::add(const ancs::Notification& notification) {
        // MAP keeps the texts, with their read state, under the same retention setting.
        const bool text = notification.app_id == ancs::APP_ID_MESSAGES;
        const auto otp = text ? classify_otp(notification.body) : OtpClassification{};
        if (text && otp.verdict != OtpVerdict::Likely)
            return;

        std::lock_guard<std::mutex> lock(mutex_);
        ensure_open();
        const int64_t at = now();

        // A client since replaced can still be handing over what it held.
        const bool live = notification.session != 0 && notification.session >= session_;
        if (live && notification.session > session_)
            begin_session(notification.session);

        Entry incoming;
        HistoryRecord& fresh = incoming.record;
        fresh.app_id = notification.app_id;
        fresh.app_name = notification.app_name;
        fresh.title = notification.title;
        fresh.subtitle = notification.subtitle;
        fresh.body = notification.body;
        fresh.category = notification.category;
        fresh.timestamp = notification.received > 0 ? notification.received : at;
        fresh.dated = notification.dated && notification.received > 0;
        fresh.arrived = at;
        fresh.silent = notification.silent;
        fresh.positive_action = notification.has_positive_action;
        fresh.negative_action = notification.has_negative_action;
        fresh.on_phone = live ? OnPhone::Present : OnPhone::Unknown;
        fresh.text = text;
        fresh.code = otp.code;
        incoming.print = digest(fresh);
        incoming.blank = is_blank(fresh);
        if (live) {
            incoming.uid = notification.uid;
            // Replayed ones keep pushing the end of the replay back.
            if (replay_settles_ == 0
                    ? std::any_of(entries_.begin(),
                                  entries_.end(),
                                  [](const Entry& entry) { return entry.awaiting_replay && !entry.hidden; })
                    : notification.pre_existing) {
                replay_settles_ = at + REPLAY_SETTLE_SECONDS;
                if (hooks_.schedule)
                    hooks_.schedule();
            }
        }

        if (text) {
            file_text(std::move(incoming));
            return;
        }

        // The name guessed from the bundle id must not replace the one the phone gave.
        if (fresh.app_name.empty() || fresh.app_name == ancs::derive_app_name(fresh.app_id)) {
            const auto known = std::find_if(entries_.rbegin(), entries_.rend(), [&](const Entry& entry) {
                return entry.record.app_id == fresh.app_id && !entry.record.app_name.empty();
            });
            if (known != entries_.rend())
                fresh.app_name = known->record.app_name;
        }

        Entry* same = live ? find_uid(notification.uid) : nullptr;
        const bool updated = same != nullptr;
        if (!same)
            same = find_replayed(incoming, notification.pre_existing);

        std::vector<std::string> removed;
        if (same && same->hidden && updated && same->print != incoming.print && !incoming.blank) {
            // Removed here, and it has something new to say.
            removed.push_back(same->record.id);
            entries_.erase(entries_.begin() + (same - entries_.data()));
            same = nullptr;
        }

        std::string id;
        if (same) {
            const Entry before = *same;
            id = same->record.id;
            same->uid = incoming.uid;
            same->awaiting_replay = false;
            same->presumed_gone = false;
            HistoryRecord& record = same->record;
            if (live)
                record.on_phone = OnPhone::Present;
            if (!same->hidden) {
                record.app_name = fresh.app_name;
                record.category = fresh.category;
                record.silent = fresh.silent;
                record.positive_action = fresh.positive_action;
                record.negative_action = fresh.negative_action;
                // Contents switched off take nothing away from what is known.
                if (!incoming.blank && same->print != incoming.print) {
                    record.title = fresh.title;
                    record.subtitle = fresh.subtitle;
                    record.body = fresh.body;
                    same->print = incoming.print;
                    same->blank = false;
                    if (updated && !notification.pre_existing)
                        record.read = false;
                }
                if (updated && fresh.dated) {
                    record.timestamp = fresh.timestamp;
                    record.dated = true;
                }
            }
            if (before.record == record && before.uid == same->uid)
                return;
        } else {
            if (fresh.timestamp < at - HISTORY_MAX_AGE_SECONDS)
                return;
            fresh.id = new_id();
            id = fresh.id;
            entries_.push_back(std::move(incoming));
        }

        commit(id, std::move(removed));
    }

    OtpVerdict NotificationHistory::add_text(const Message& message, const std::string& sender) {
        if (message.outgoing)
            return OtpVerdict::None;
        const auto otp = classify_otp(message.body);
        if (otp.verdict == OtpVerdict::Ambiguous)
            debug::log(DEBUG, "bluetooth: a text may hold a one-time code but does not say so; it stays in Messages");
        if (otp.verdict != OtpVerdict::Likely)
            return otp.verdict;

        std::lock_guard<std::mutex> lock(mutex_);
        ensure_open();
        const int64_t at = now();
        Entry incoming;
        HistoryRecord& fresh = incoming.record;
        fresh.app_id = ancs::APP_ID_MESSAGES;
        fresh.title = sender;
        fresh.body = message.body;
        fresh.category = ancs::CategoryId::Social;
        fresh.dated = message.timestamp > 0;
        fresh.timestamp = fresh.dated ? message.timestamp : at;
        fresh.arrived = at;
        // Read on the phone, as most of a backlog is. From here on the history has its own read state.
        fresh.read = message.read;
        fresh.text = true;
        fresh.code = otp.code;
        fresh.address = message.peer_address;
        fresh.handle = message.handle;
        incoming.print = digest(fresh);
        file_text(std::move(incoming));
        return otp.verdict;
    }

    void NotificationHistory::file_text(Entry incoming) {
        HistoryRecord& fresh = incoming.record;
        fresh.app_name = "Messages";
        // Now used for something else.
        if (incoming.uid)
            if (Entry* holder = find_uid(*incoming.uid); holder && !same_text(*holder, incoming))
                holder->uid.reset();

        Entry* same = find_text(incoming);
        if (!same) {
            if (fresh.timestamp < now() - HISTORY_MAX_AGE_SECONDS)
                return;
            fresh.id = new_id();
            const std::string id = fresh.id;
            entries_.push_back(std::move(incoming));
            commit(id, {});
            return;
        }

        const HistoryRecord before = same->record;
        const auto uid_before = same->uid;
        HistoryRecord& record = same->record;
        if (incoming.uid) {
            same->uid = incoming.uid;
            same->awaiting_replay = false;
            same->presumed_gone = false;
            record.on_phone = OnPhone::Present;
            record.silent = fresh.silent;
            record.positive_action = fresh.positive_action;
            record.negative_action = fresh.negative_action;
        }
        const bool from_map = !fresh.handle.empty();
        if (from_map) {
            record.handle = fresh.handle;
            record.read = record.read || fresh.read;
            if (fresh.dated) {
                record.timestamp = fresh.timestamp;
                record.dated = true;
            }
        }
        if (!same->hidden) {
            if (from_map) {
                record.address = fresh.address;
                record.title = fresh.title;
            }
            // MAP's copy has the line breaks, the notification's may be cut short.
            const size_t known = flatten(record.body).size();
            const size_t offered = flatten(fresh.body).size();
            if (offered > known || (from_map && offered == known)) {
                record.body = fresh.body;
                record.code = fresh.code;
                same->print = incoming.print;
            }
        }
        if (before == record && uid_before == same->uid)
            return;
        // By value: storing may load the file, which moves the entries.
        const std::string id = record.id;
        commit(id, {});
    }

    void NotificationHistory::commit(const std::string& id, std::vector<std::string> removed) {
        for (auto& pruned : prune())
            removed.push_back(std::move(pruned));
        // Older than everything in a full history.
        if (!find(id)) {
            std::erase(removed, id);
            store({}, removed);
            publish_change({}, removed);
            return;
        }
        store({id}, removed);
        publish_change({id}, removed);
    }

    void NotificationHistory::removed_on_phone(uint32_t uid, uint64_t session) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session == 0 || session != session_)
            return;
        Entry* entry = find_uid(uid);
        if (!entry)
            return;
        const std::string id = entry->record.id;
        if (entry->hidden && !entry->record.text) {
            // The phone cannot replay it any more. A text can still come over MAP.
            entries_.erase(entries_.begin() + (entry - entries_.data()));
            store({}, {id});
        } else {
            entry->uid.reset();
            entry->record.on_phone = OnPhone::Gone;
            store({id}, {});
        }
        if (dismissing(id))
            settle_dismissal(id, "confirmed");
        else
            publish_change({id}, {});
        pump_dismissals();
    }

    void NotificationHistory::app_named(const std::string& app_id, const std::string& name) {
        if (app_id.empty() || name.empty())
            return;
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> changed;
        for (auto& entry : entries_) {
            if (!entry.hidden && entry.record.app_id == app_id && entry.record.app_name != name) {
                entry.record.app_name = name;
                changed.push_back(entry.record.id);
            }
        }
        store(changed, {});
        publish_change(changed, {});
    }

    // What the finished replay did not bring is no longer on the phone, as far as can be told. Not stored, so a
    // restart asks again. Removed records keep their mark until they expire.
    void NotificationHistory::finish_replay(std::vector<std::string>& changed) {
        for (auto& entry : entries_) {
            if (!entry.awaiting_replay || entry.hidden)
                continue;
            entry.awaiting_replay = false;
            entry.presumed_gone = true;
            entry.record.on_phone = OnPhone::Gone;
            changed.push_back(entry.record.id);
        }
    }

    // --- From the user ---

    void NotificationHistory::list(size_t limit, const std::function<void(const nlohmann::json&)>& reply) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_open();
        if (const auto expired = prune(); !expired.empty()) {
            store({}, expired);
            publish_change({}, expired);
        }
        // Apps come and go between two looks.
        linux_apps_.clear();

        std::vector<const Entry*> newest;
        for (const auto& entry : entries_)
            if (!entry.hidden)
                newest.push_back(&entry);
        std::reverse(newest.begin(), newest.end());
        std::stable_sort(newest.begin(), newest.end(), [](const Entry* a, const Entry* b) {
            return a->record.timestamp > b->record.timestamp;
        });
        const size_t total = newest.size();
        if (newest.size() > limit)
            newest.resize(limit);

        nlohmann::json records = nlohmann::json::array();
        for (const Entry* entry : newest)
            records.push_back(to_json(*entry));
        reply({{"command", "bt_notification_history"},
               {"notifications", std::move(records)},
               {"total", total},
               {"unread", unread()}});
    }

    namespace {
        // Answers whether a record is meant, without walking the ids for each.
        class Matcher {
        public:
            explicit Matcher(const NotificationHistory::Selection& which)
                : which_(which), ids_(which.ids.begin(), which.ids.end()) {}

            bool operator()(const HistoryRecord& record) const {
                return which_.all || (!which_.app_id.empty() && record.app_id == which_.app_id) ||
                       ids_.contains(record.id);
            }

        private:
            const NotificationHistory::Selection& which_;
            std::unordered_set<std::string> ids_;
        };
    } // namespace

    size_t NotificationHistory::mark_read(const Selection& which, bool read) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_open();
        const Matcher meant(which);
        std::vector<std::string> changed;
        for (auto& entry : entries_) {
            if (entry.hidden || entry.record.read == read || !meant(entry.record))
                continue;
            entry.record.read = read;
            changed.push_back(entry.record.id);
        }
        store(changed, {});
        publish_change(changed, {});
        return changed.size();
    }

    size_t NotificationHistory::remove(const Selection& which) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool writable = ensure_open();
        const Matcher meant(which);
        std::vector<std::string> removed;
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->hidden || !meant(it->record)) {
                ++it;
                continue;
            }
            removed.push_back(it->record.id);
            if (it->record.on_phone == OnPhone::Gone && !it->presumed_gone && !it->record.text) {
                it = entries_.erase(it);
                continue;
            }
            it->hidden = true;
            it->record.app_name.clear();
            it->record.title.clear();
            it->record.subtitle.clear();
            it->record.body.clear();
            it->record.code.clear();
            it->record.address.clear();
            ++it;
        }
        // Lines nobody can read are part of a history that was cleared.
        const bool had_unreadable = which.all && !unreadable_.empty();
        if (which.all)
            unreadable_.clear();
        // Rewritten rather than appended to, so the text is gone from the file too.
        if (writable && (!removed.empty() || had_unreadable))
            rewrite();
        publish_change({}, removed);
        return removed.size();
    }

    bool NotificationHistory::dismissing(const std::string& id) const {
        return std::any_of(
            dismissals_.begin(), dismissals_.end(), [&](const Dismissal& dismissal) { return dismissal.id == id; });
    }

    void NotificationHistory::settle_dismissal(const std::string& id, const char* state, const char* reason) {
        std::erase_if(dismissals_, [&](const Dismissal& dismissal) { return dismissal.id == id; });
        // The queue moved, so what waits in it has not been waiting for nothing.
        for (auto& waiting : dismissals_)
            if (!waiting.sent)
                waiting.deadline = now() + DISMISS_QUEUE_SECONDS;
        publish_change({id}, {});
        publish_dismissal(id, state, reason);
    }

    std::vector<std::pair<std::string, std::string>> NotificationHistory::pump_dismissals() {
        std::vector<std::pair<std::string, std::string>> refused;
        size_t outstanding = static_cast<size_t>(std::count_if(
            dismissals_.begin(), dismissals_.end(), [](const Dismissal& dismissal) { return dismissal.sent; }));
        std::vector<std::string> requested;
        for (auto& dismissal : dismissals_) {
            if (outstanding >= DISMISS_BATCH)
                break;
            if (dismissal.sent)
                continue;
            const auto answer =
                hooks_.dismiss ? hooks_.dismiss(dismissal.uid, dismissal.session) : ancs::DismissRequest::NotConnected;
            if (answer == ancs::DismissRequest::Busy)
                break;
            switch (answer) {
            case ancs::DismissRequest::Queued:
                dismissal.sent = true;
                dismissal.deadline = now() + DISMISS_CONFIRM_SECONDS;
                ++outstanding;
                requested.push_back(dismissal.id);
                break;
            case ancs::DismissRequest::Stale:
                refused.emplace_back(dismissal.id, "stale");
                break;
            case ancs::DismissRequest::Unsupported:
                refused.emplace_back(dismissal.id, "unsupported");
                break;
            default:
                refused.emplace_back(dismissal.id, "not_connected");
                break;
            }
        }
        for (const auto& id : requested)
            publish_dismissal(id, "requested");
        for (const auto& [id, reason] : refused)
            settle_dismissal(id, "refused", reason.c_str());
        return refused;
    }

    nlohmann::json NotificationHistory::dismiss(const Selection& which) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_open();
        nlohmann::json refused = nlohmann::json::array();
        const auto refuse = [&](const std::string& id, const std::string& reason) {
            refused.push_back({{"id", id}, {"reason", reason}});
        };
        for (const auto& id : which.ids)
            if (const Entry* entry = find(id); !entry || entry->hidden)
                refuse(id, "unknown");

        const Matcher meant(which);
        const std::unordered_set<std::string> named(which.ids.begin(), which.ids.end());
        std::vector<std::string> accepted;
        for (const auto& entry : entries_) {
            const HistoryRecord& record = entry.record;
            if (entry.hidden || !meant(record))
                continue;
            if (!entry.uid) {
                // Asked about in bulk, what is not on the phone needs nothing.
                if (named.contains(record.id))
                    refuse(record.id, record.on_phone == OnPhone::Gone ? "not_on_phone" : "stale");
                continue;
            }
            if (!clears_on_dismiss(record)) {
                refuse(record.id, "unsupported");
                continue;
            }
            accepted.push_back(record.id);
            if (!dismissing(record.id))
                dismissals_.push_back({record.id, *entry.uid, session_, false, now() + DISMISS_QUEUE_SECONDS});
        }

        for (const auto& [id, reason] : pump_dismissals()) {
            if (std::erase(accepted, id))
                refuse(id, reason);
        }
        publish_change(accepted, {});
        if (!dismissals_.empty() && hooks_.schedule)
            hooks_.schedule();
        return {{"command", "bt_notification_dismiss_result"},
                {"requested", std::move(accepted)},
                {"refused", std::move(refused)}};
    }

    nlohmann::json NotificationHistory::open_app(const std::string& id) {
        nlohmann::json result{{"command", "bt_notification_open_result"}, {"id", id}, {"success", false}};
        std::string app_id;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const Entry* entry = find(id);
            if (!entry || entry->hidden) {
                result["reason"] = "unknown";
                return result;
            }
            app_id = entry->record.app_id;
        }
        // Launching can wait on the desktop, so nothing is held meanwhile.
        if (!hooks_.app_for || hooks_.app_for(app_id).empty()) {
            result["reason"] = "no_app";
            return result;
        }
        if (!hooks_.open_app || !hooks_.open_app(app_id)) {
            result["reason"] = "failed";
            return result;
        }
        mark_read({.ids = {id}}, true);
        result["success"] = true;
        result["reason"] = "";
        return result;
    }

    void NotificationHistory::tick() {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t at = now();
        if (replay_settles_ && at >= replay_settles_) {
            replay_settles_ = 0;
            std::vector<std::string> changed;
            finish_replay(changed);
            publish_change(changed, {});
        }
        std::vector<Dismissal> late;
        for (const auto& dismissal : dismissals_)
            if (at >= dismissal.deadline)
                late.push_back(dismissal);
        for (const auto& dismissal : late)
            settle_dismissal(
                dismissal.id, dismissal.sent ? "unconfirmed" : "refused", dismissal.sent ? "timeout" : "busy");
        pump_dismissals();
    }

    bool NotificationHistory::needs_tick() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return replay_settles_ != 0 || !dismissals_.empty();
    }

    std::vector<HistoryRecord> NotificationHistory::records() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<HistoryRecord> out;
        for (const auto& entry : entries_)
            if (!entry.hidden)
                out.push_back(entry.record);
        return out;
    }

    // --- Limits ---

    std::vector<std::string> NotificationHistory::prune() {
        std::vector<std::string> removed;
        const int64_t oldest = now() - HISTORY_MAX_AGE_SECONDS;
        const auto drop_if = [&](const auto& unwanted) {
            std::erase_if(entries_, [&](const Entry& entry) {
                if (!unwanted(entry))
                    return false;
                removed.push_back(entry.record.id);
                return true;
            });
        };
        // A clock that ran ahead on the phone must not keep a record for longer.
        drop_if([&](const Entry& entry) { return std::min(entry.record.timestamp, entry.record.arrived) < oldest; });
        for (const bool hidden : {false, true}) {
            std::vector<std::pair<int64_t, std::string>> kind;
            for (const auto& entry : entries_)
                if (entry.hidden == hidden)
                    kind.emplace_back(entry.record.timestamp, entry.record.id);
            if (kind.size() <= HISTORY_MAX_NOTIFICATIONS)
                continue;
            std::stable_sort(kind.begin(), kind.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            std::unordered_set<std::string> excess;
            for (size_t i = 0; i < kind.size() - HISTORY_MAX_NOTIFICATIONS; ++i)
                excess.insert(kind[i].second);
            drop_if([&](const Entry& entry) { return excess.contains(entry.record.id); });
        }
        return removed;
    }

    // --- Storage ---
    //
    // One record per line, a later line replacing an earlier one with the same id. Each line is sealed by itself, so a
    // damaged one costs that record alone.

    namespace {

        nlohmann::json
            stored_json(const HistoryRecord& record, bool hidden, bool gone, const std::string& print, bool blank) {
            nlohmann::json j{{"id", record.id},
                             {"app_id", record.app_id},
                             {"timestamp", record.timestamp},
                             {"dated", record.dated},
                             {"arrived", record.arrived}};
            if (record.text) {
                j["text"] = true;
                j["handle"] = record.handle;
            }
            if (hidden) {
                j["hidden"] = true;
                j["print"] = print;
                j["blank"] = blank;
                return j;
            }
            j["app_name"] = record.app_name;
            j["title"] = record.title;
            j["subtitle"] = record.subtitle;
            j["body"] = record.body;
            j["category"] = static_cast<int>(record.category);
            j["silent"] = record.silent;
            j["positive_action"] = record.positive_action;
            j["negative_action"] = record.negative_action;
            j["read"] = record.read;
            j["on_phone"] = !gone;
            if (record.text) {
                j["code"] = record.code;
                j["address"] = record.address;
            }
            return j;
        }

    } // namespace

    bool
        NotificationHistory::load(Retention mode, std::vector<Entry>& out, std::vector<std::string>& unreadable) const {
        const std::string path = history_path(mode);
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return errno == ENOENT;
        std::string text;
        char buffer[65536];
        ssize_t n = 0;
        while ((n = ::read(fd, buffer, sizeof(buffer))) > 0 || (n < 0 && errno == EINTR))
            if (n > 0)
                text.append(buffer, static_cast<size_t>(n));
        ::close(fd);
        if (n < 0)
            return false;

        std::unordered_map<std::string, size_t> at;
        std::vector<std::optional<Entry>> found;
        size_t start = 0;
        while (start < text.size()) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos)
                end = text.size();
            const std::string line = text.substr(start, end - start);
            start = end + 1;
            if (line.empty())
                continue;

            std::string plain;
            Entry entry;
            bool deleted = false;
            bool usable = secret::unseal(line, plain, mode);
            if (usable) {
                try {
                    const auto j = nlohmann::json::parse(plain);
                    HistoryRecord& record = entry.record;
                    record.id = j.at("id").get<std::string>();
                    deleted = j.value("deleted", false);
                    if (!deleted) {
                        record.app_id = j.value("app_id", "");
                        record.app_name = j.value("app_name", "");
                        record.title = j.value("title", "");
                        record.subtitle = j.value("subtitle", "");
                        record.body = j.value("body", "");
                        record.category = static_cast<ancs::CategoryId>(j.value("category", 0));
                        record.arrived = j.at("arrived").get<int64_t>();
                        record.timestamp = j.value("timestamp", record.arrived);
                        record.dated = j.value("dated", true);
                        record.silent = j.value("silent", false);
                        record.positive_action = j.value("positive_action", false);
                        record.negative_action = j.value("negative_action", false);
                        record.read = j.value("read", false);
                        record.on_phone = j.value("on_phone", true) ? OnPhone::Unknown : OnPhone::Gone;
                        record.text = j.value("text", false);
                        record.code = j.value("code", "");
                        record.address = j.value("address", "");
                        record.handle = j.value("handle", "");
                        entry.hidden = j.value("hidden", false);
                        entry.awaiting_replay = record.on_phone == OnPhone::Unknown;
                        entry.print = entry.hidden ? j.value("print", "") : digest(record);
                        entry.blank = entry.hidden ? j.value("blank", false) : is_blank(record);
                    }
                    usable = !record.id.empty();
                } catch (const std::exception&) {
                    usable = false;
                }
            }
            if (!usable) {
                unreadable.push_back(line);
                continue;
            }
            const auto [slot, first] = at.emplace(entry.record.id, found.size());
            if (first)
                found.emplace_back();
            if (deleted)
                found[slot->second].reset();
            else
                found[slot->second] = std::move(entry);
        }
        for (auto& entry : found)
            if (entry)
                out.push_back(std::move(*entry));
        if (unreadable.size() > HISTORY_MAX_NOTIFICATIONS)
            unreadable.erase(unreadable.begin(), unreadable.end() - HISTORY_MAX_NOTIFICATIONS);
        return true;
    }

    // What was gathered in memory while the file could not be read stays under the ids clients have seen.
    void NotificationHistory::merge(std::vector<Entry> stored) {
        std::vector<Entry> kept;
        std::unordered_set<std::string> paired;
        for (auto& entry : stored) {
            if (find(entry.record.id))
                continue;
            const auto twin = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& other) {
                if (entry.record.text)
                    return same_text(entry, other) && !paired.contains(other.record.id);
                return other.record.dated == entry.record.dated && other.record.app_id == entry.record.app_id &&
                       other.print == entry.print && !paired.contains(other.record.id) &&
                       (entry.record.dated ? other.record.timestamp == entry.record.timestamp : !entry.blank);
            });
            if (twin == entries_.end()) {
                kept.push_back(std::move(entry));
                continue;
            }
            paired.insert(twin->record.id);
            twin->record.read = twin->record.read || entry.record.read;
            if (twin->record.handle.empty())
                twin->record.handle = entry.record.handle;
            if (twin->record.address.empty())
                twin->record.address = entry.record.address;
            if (entry.hidden) {
                twin->hidden = true;
                twin->record.title.clear();
                twin->record.subtitle.clear();
                twin->record.body.clear();
                twin->record.code.clear();
                twin->record.address.clear();
            }
        }
        kept.insert(kept.end(), std::make_move_iterator(entries_.begin()), std::make_move_iterator(entries_.end()));
        entries_ = std::move(kept);
    }

    bool NotificationHistory::ensure_open() {
        const Retention mode = secret::retention();
        if (mode == Retention::None) {
            if (opened_ != mode) {
                for (const auto kept : {Retention::Encrypted, Retention::Plaintext})
                    remove_file(history_path(kept));
                entries_.clear();
                dismissals_.clear();
                unreadable_.clear();
                superseded_lines_ = 0;
                stale_file_ = false;
                replay_settles_ = 0;
                opened_ = mode;
                publish_reset();
            }
            return false;
        }
        if (opened_ == mode)
            return true;
        if (history_path(mode).empty() || (mode == Retention::Encrypted && !secret::have_key()))
            return false;

        std::vector<Entry> stored;
        std::vector<std::string> unreadable;
        if (!load(mode, stored, unreadable)) {
            debug::log(ERR, "bluetooth: cannot read {}; keeping notifications in memory", history_path(mode));
            return false;
        }
        merge(std::move(stored));
        unreadable_ = std::move(unreadable);

        // Left from before the mode was changed.
        const Retention other = other_mode(mode);
        std::error_code ec;
        const bool migrate = std::filesystem::exists(history_path(other), ec);
        bool migrated = false;
        if (migrate && (other == Retention::Plaintext || secret::have_key())) {
            std::vector<Entry> previous;
            std::vector<std::string> lost;
            migrated = load(other, previous, lost);
            if (!lost.empty())
                debug::log(WARN, "bluetooth: {} stored notifications could not be read and were dropped", lost.size());
            merge(std::move(previous));
        }
        if (!unreadable_.empty())
            debug::log(WARN, "bluetooth: {} stored notifications cannot be read; keeping them", unreadable_.size());

        opened_ = mode;
        prune();
        if (rewrite() && migrated)
            remove_file(history_path(other));
        publish_reset();
        return true;
    }

    nlohmann::json NotificationHistory::stored_line(const Entry& entry) {
        const bool gone = entry.record.on_phone == OnPhone::Gone && !entry.presumed_gone;
        return stored_json(entry.record, entry.hidden, gone, entry.print, entry.blank);
    }

    bool NotificationHistory::rewrite() {
        const Retention mode = *opened_;
        std::string body;
        for (const auto& line : unreadable_)
            body += line + '\n';
        for (const auto& entry : entries_) {
            const std::string line = secret::seal(dump_lossy(stored_line(entry)), mode);
            if (line.empty()) {
                stale_file_ = true;
                return false;
            }
            body += line + '\n';
        }
        std::error_code ec;
        if (body.empty() && !std::filesystem::exists(history_path(mode), ec)) {
            stale_file_ = false;
            return true;
        }
        stale_file_ = !replace_file(history_path(mode), body);
        if (!stale_file_)
            superseded_lines_ = 0;
        return !stale_file_;
    }

    void NotificationHistory::store(const std::vector<std::string>& changed, const std::vector<std::string>& removed) {
        if ((changed.empty() && removed.empty()) || !ensure_open())
            return;
        const size_t lines = changed.size() + removed.size();
        if (stale_file_ || lines > APPEND_MAX_LINES || superseded_lines_ + lines > COMPACT_AFTER_LINES) {
            rewrite();
            return;
        }
        std::string body;
        const auto add_line = [&](const nlohmann::json& j) {
            const std::string line = secret::seal(dump_lossy(j), *opened_);
            if (line.empty())
                return false;
            body += line + '\n';
            return true;
        };
        bool sealed = true;
        for (const auto& id : changed)
            if (const Entry* entry = find(id))
                sealed = add_line(stored_line(*entry)) && sealed;
        for (const auto& id : removed)
            sealed = add_line({{"id", id}, {"deleted", true}}) && sealed;
        superseded_lines_ += lines;
        if (!sealed || !append_file(history_path(*opened_), body)) {
            debug::log(ERR, "bluetooth: failed to store notifications; will retry");
            stale_file_ = true;
        }
    }

    void NotificationHistory::open() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (secret::retention() != Retention::Encrypted)
            ensure_open();
    }

    void NotificationHistory::retention_changed() {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_open();
    }

} // namespace tether::bluetooth
