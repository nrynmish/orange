#pragma once

#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

// What stands between the user and call control, one question at a time: does the phone's hands-free link exist,
// does anything on this computer offer call control over it, and is that service ready. A working link with no
// interface on top of it is normal on older PipeWire and BlueZ, and is not a failed connection.
namespace tether::bluetooth {

    struct BluezObjects;

    enum class HfpState {
        Off,         // call control is switched off here
        Unsupported, // neither BlueZ nor PipeWire offers call control
        Waiting,     // it could be offered, and the phone has no gateway up
        Connecting,  // the gateway exists and is not usable yet
        Ready,
    };

    // Whether an audio stack on this computer publishes call control.
    enum class CallInterface { Unsupported, Unknown, Available };

    // The RFCOMM link hands-free runs on, whoever holds it.
    enum class LinkState { Unknown, NotDetected, Established };

    struct HandsFreeLink {
        LinkState state = LinkState::Unknown;
        // The program or stack holding it, e.g. "wireplumber".
        std::string holder;

        bool operator==(const HandsFreeLink&) const = default;
    };

    struct HandsFree {
        bool enabled = false;
        CallInterface call_interface = CallInterface::Unknown;
        // The stack serving the phone's calls ("bluez", "pipewire"), or empty.
        std::string backend;
        bool ready = false;
        HandsFreeLink link;

        // An undetermined interface under a link that some service already holds is as good as none: the interface
        // would have been published along with it.
        bool supported() const;
        HfpState state() const;

        bool operator==(const HandsFree&) const = default;
    };

    const char* to_string(HfpState state);
    const char* to_string(CallInterface call_interface);
    const char* to_string(LinkState state);

    // The sentence to show, in the user's language.
    std::string hands_free_reason(const HandsFree& status);

    nlohmann::json to_json(const HandsFree& status);

    // What a front end shows for the `hands_free` object of a bt_connection payload, translated. Empty for a
    // payload from an older tetherd.
    std::string hfp_state_label(const nlohmann::json& hands_free);
    std::string hands_free_link_label(const nlohmann::json& hands_free);
    std::string call_interface_label(const nlohmann::json& hands_free);
    // The reason, then the link and the interface on lines of their own.
    std::string hands_free_details(const nlohmann::json& connection);

    // The first BlueZ with org.bluez.Telephony1.
    inline constexpr int BLUEZ_TELEPHONY_VERSION = 587;

    // The running bluetoothd's version from its own Device ID, "usb:v1D6Bp0246d0548" -> 572. Empty when
    // main.conf's DeviceID replaced it.
    std::optional<int> bluez_version_from_modalias(const std::string& modalias);
    // "5.72" -> 572.
    std::optional<int> parse_bluez_version(const std::string& text);

    // Whether this BlueZ offers Telephony1. An exported object settles it; otherwise the version does.
    // `installed_version` stands in when the adapter does not carry BlueZ's Device ID.
    CallInterface bluez_call_interface(const BluezObjects& objects, const std::string& installed_version);

    // The audio service of this user that holds an RFCOMM socket, or empty. No value when that cannot be told.
    // They open RFCOMM for headset and hands-free only. `proc` is /proc outside tests.
    std::optional<std::string> rfcomm_audio_holder(const std::filesystem::path& proc = "/proc");

    // The phone's hands-free link. Unknown while another connected device could be the one behind the socket.
    HandsFreeLink detect_hands_free_link(const BluezObjects& objects,
                                         const std::string& address,
                                         const std::filesystem::path& proc = "/proc");

    // detect_hands_free_link() without walking every process each time: the answer holds while the kernel's RFCOMM
    // sockets and the devices do, and is looked up again every RESCAN_SECONDS in case it does not.
    class HandsFreeLinkProbe {
    public:
        static constexpr int RESCAN_SECONDS = 60;

        HandsFreeLink look(const BluezObjects& objects,
                           const std::string& address,
                           int64_t now,
                           const std::filesystem::path& proc = "/proc");

    private:
        std::string seen_;
        HandsFreeLink link_;
        int64_t next_scan_ = 0;
    };

} // namespace tether::bluetooth
