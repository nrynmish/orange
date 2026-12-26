#pragma once

#include <cstdint>
#include <string>

namespace tether::bluetooth {

    // Poll fast until the first session opens, then slowly.
    inline constexpr int PROFILE_INITIAL_POLL_SECONDS = 5;
    inline constexpr int PROFILE_STEADY_POLL_SECONDS = 15;
    // Ceiling for the poll while the iPhone does not answer at all. Every attempt
    // pages the phone, which holds the radio and starves other Bluetooth audio.
    inline constexpr int PROFILE_ABSENT_BACKOFF_MAX_SECONDS = 300;

    // How often obexd is asked whether an open session still exists. A failed listing and a change of the link ask at
    // once, so this is for a session that ended with nobody using it.
    inline constexpr int PROFILE_SESSION_CHECK_SECONDS = 10;

    // How long a MAP session the phone stopped answering is left alone before the next one is opened. obexd asks
    // the phone to disconnect and waits 10 seconds for an answer before it closes the channel, and the iPhone
    // refuses a second MAP session while the first is up. Doubles each time in a row it happens, because every
    // silent session also holds up the thread notifications arrive on.
    inline constexpr int MAP_SILENT_WAIT_SECONDS = 15;
    inline constexpr int MAP_SILENT_WAIT_MAX_SECONDS = 120;

    // Why an OBEX session could not be opened. Forbidden and Busy look alike from a distance, and reporting one as the
    // other sends the user off re-pairing for nothing.
    enum class ObexError {
        None,
        // OBEX Forbidden / 0x43: the iPhone's permission toggle is off. Not a pairing failure
        Forbidden,
        // Transport-level "Connection refused (111)": another computer probably
        // owns the iPhone's single MAP session. Keep polling; do not re-pair.
        Busy,
        // obexd's live SDP query found no MAS/PSE record. NOT a permissions failure. Recovers on its own once the phone
        // serves them again.
        NoRecord,
        // The phone is not reachable right now.
        Unavailable,
        // org.bluez.obex is not on the session bus and cannot be activated,
        // meaning obexd is not installed. No phone-side setting affects this.
        NoDaemon,
        Other,
    };

    const char* to_string(ObexError error);

    // Maps an obexd/D-Bus error message onto the cases above. Pure so the
    // classification can be pinned down by tests against real message text.
    ObexError classify_obex_error(const std::string& message);

    // Advice for the user, phrased so it can be shown verbatim. `ertm_disabled`
    // names the local cause of a NoRecord that would otherwise blame the phone.
    std::string obex_error_advice(ObexError error, const std::string& profile, bool ertm_disabled = false);

    // Session operations on obexd.
    class ProfileOps {
    public:
        virtual ~ProfileOps() = default;

        // Returns the new session's object path, or an empty string with err set.
        virtual std::string create_session(const std::string& target, std::string& err) = 0;
        virtual void remove_session(const std::string& target, const std::string& path) = 0;
        // False when obexd has dropped the session
        virtual bool session_exists(const std::string& target, const std::string& path) = 0;
    };

    struct ProfileStatus {
        bool map_open = false;
        bool pbap_open = false;
        ObexError map_error = ObexError::None;
        ObexError pbap_error = ObexError::None;
        // Released on purpose, so another computer can open it.
        bool map_held = false;
        bool pbap_held = false;
        std::string reason;

        bool operator==(const ProfileStatus&) const = default;
    };

    // Whether both profiles are wanted and the phone answers neither. A refusal
    // such as Forbidden or Busy is an answer, and has its own remedy.
    inline bool obex_unanswered(const ProfileStatus& status) {
        const auto silent = [](bool open, bool held, ObexError error) {
            return !open && !held && (error == ObexError::Other || error == ObexError::Unavailable);
        };
        return silent(status.map_open, status.map_held, status.map_error) &&
               silent(status.pbap_open, status.pbap_held, status.pbap_error);
    }

    // Keeps exactly one MAP and one PBAP session alive for the daemon's lifetime.
    class ProfileSupervisor {
    public:
        explicit ProfileSupervisor(ProfileOps& ops);

        // Releases both obexd sessions. The iPhone serves one MAP session at a
        // time, so a session abandoned here blocks the next one.
        ~ProfileSupervisor();

        // Drive periodically with a monotonic clock. `device_ready` is a paired
        // device, not a link: obexd opens its own transport.
        bool tick(int64_t now, bool device_ready, bool link_up = false);

        // Drops both sessions after a disconnect so the next tick reopens them.
        void reset();

        // Asks obexd on the next tick whether the sessions are still there, instead of within
        // PROFILE_SESSION_CHECK_SECONDS.
        void check_sessions() { next_session_check_ = 0; }

        // Drops only the MAP session, for a caller that has found it dead while
        // the link itself is still up. The next tick reopens it.
        void drop_map();

        // Drops a MAP session the phone stopped answering, and holds the next one back.
        void drop_silent_map(int64_t now);
        // The phone answered on the MAP session, which ends the run of silent ones.
        void map_answered() { silent_maps_ = 0; }

        // Counts the MAP sessions opened. obexd reuses paths once it restarts, so a path alone does not tell a
        // new session from the last one.
        uint64_t map_generation() const { return map_generation_; }

        // A held profile has its session removed and is not reopened until the
        // hold is lifted. `by_inactivity` only changes the reason shown.
        void set_held(bool map, bool pbap, bool by_inactivity);

        const ProfileStatus& status() const { return status_; }
        const std::string& map_session() const { return map_path_; }
        const std::string& pbap_session() const { return pbap_path_; }

    private:
        bool open_profile(const std::string& target, std::string& path, ObexError& error, bool& retried);
        void forget_if_gone(const std::string& target, std::string& path, bool& open, bool& retried);

        ProfileOps& ops_;
        ProfileStatus status_;
        std::string map_path_;
        std::string pbap_path_;
        bool map_retried_ = false;
        bool pbap_retried_ = false;
        int64_t next_attempt_ = 0;
        int64_t next_session_check_ = 0;
        bool link_was_up_ = false;
        int absent_backoff_ = 0;
        int silent_maps_ = 0;
        int64_t map_not_before_ = 0;
        uint64_t map_generation_ = 0;
        bool opened_once_ = false;
        bool held_by_inactivity_ = false;
    };

} // namespace tether::bluetooth
