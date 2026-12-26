#include "tether/bluetooth/hands_free.hpp"
#include "../strings.hpp"
#include "dbus_util.hpp"
#include "tether/bluetooth/objects.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <set>
#include <sstream>
#include <tether/i18n.hpp>

namespace tether::bluetooth {

    namespace {

        namespace fs = std::filesystem;

        constexpr const char* UUID_HSP_HS = "00001108-0000-1000-8000-00805f9b34fb";
        constexpr const char* UUID_HSP_AG = "00001112-0000-1000-8000-00805f9b34fb";
        constexpr const char* UUID_HFP_HF = "0000111e-0000-1000-8000-00805f9b34fb";

        bool has_headset_profile(const Device& device) {
            return device.has_uuid(UUID_HFP_AG) || device.has_uuid(UUID_HFP_HF) || device.has_uuid(UUID_HSP_HS) ||
                   device.has_uuid(UUID_HSP_AG);
        }

        std::string first_line(const fs::path& path) {
            std::ifstream in(path);
            std::string line;
            std::getline(in, line);
            return line;
        }

        // Names of the holder as shown to the user.
        std::string display_holder(const std::string& holder) {
            if (holder == "wireplumber")
                return "WirePlumber";
            if (holder == "pipewire")
                return "PipeWire";
            if (holder == "bluez")
                return "BlueZ";
            return holder;
        }

        // The kernel cuts comm at 15 characters.
        bool is_audio_service(const std::string& comm) {
            return comm == "wireplumber" || comm == "pipewire" || comm == "pipewire-media-" || comm == "pulseaudio";
        }

    } // namespace

    bool HandsFree::supported() const {
        if (!backend.empty() || call_interface == CallInterface::Available)
            return true;
        return call_interface == CallInterface::Unknown && link.state != LinkState::Established;
    }

    HfpState HandsFree::state() const {
        if (!enabled)
            return HfpState::Off;
        if (!backend.empty())
            return ready ? HfpState::Ready : HfpState::Connecting;
        return supported() ? HfpState::Waiting : HfpState::Unsupported;
    }

    const char* to_string(HfpState state) {
        switch (state) {
        case HfpState::Off:
            return "off";
        case HfpState::Unsupported:
            return "unsupported";
        case HfpState::Waiting:
            return "waiting";
        case HfpState::Connecting:
            return "connecting";
        case HfpState::Ready:
            return "ready";
        }
        return "off";
    }

    const char* to_string(CallInterface call_interface) {
        switch (call_interface) {
        case CallInterface::Unsupported:
            return "unsupported";
        case CallInterface::Unknown:
            return "unknown";
        case CallInterface::Available:
            return "available";
        }
        return "unknown";
    }

    const char* to_string(LinkState state) {
        switch (state) {
        case LinkState::Unknown:
            return "unknown";
        case LinkState::NotDetected:
            return "not_detected";
        case LinkState::Established:
            return "established";
        }
        return "unknown";
    }

    std::string hands_free_reason(const HandsFree& status) {
        switch (status.state()) {
        case HfpState::Off:
            return status.supported() ? _("Call control is off. Turn it on with 'tether --bt-calls-enable on'.")
                                      : _("Call control is off, and this computer's PipeWire and BlueZ offer none.");
        case HfpState::Unsupported:
            if (status.link.state == LinkState::Established)
                return tr_format(_("The iPhone's Hands-Free link is up and {} holds it, but this computer's PipeWire "
                                   "and BlueZ offer no call control. It takes PipeWire 1.4 or BlueZ 5.87. The "
                                   "pairing is fine."),
                                 display_holder(status.link.holder));
            return _("This computer's PipeWire and BlueZ offer no call control. It takes PipeWire 1.4 or BlueZ 5.87. "
                     "The pairing is fine.");
        case HfpState::Waiting:
            return _("The iPhone has not connected Hands-Free to this computer.");
        case HfpState::Connecting:
            return _("Connecting to the iPhone's Hands-Free service.");
        case HfpState::Ready:
            break;
        }
        return {};
    }

    nlohmann::json to_json(const HandsFree& status) {
        return {{"state", to_string(status.state())},
                {"interface", to_string(status.call_interface)},
                {"supported", status.supported()},
                {"backend", status.backend},
                {"ready", status.enabled && status.ready},
                {"link", to_string(status.link.state)},
                {"link_holder", display_holder(status.link.holder)},
                {"reason", hands_free_reason(status)}};
    }

    namespace {
        std::string field(const nlohmann::json& object, const char* key) {
            if (!object.is_object())
                return {};
            const auto it = object.find(key);
            return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
        }

        std::string with_name(const std::string& label, const std::string& name) {
            return name.empty() ? label : label + " (" + name + ")";
        }
    } // namespace

    std::string hfp_state_label(const nlohmann::json& hands_free) {
        const std::string state = field(hands_free, "state");
        if (state == "off")
            return _("Off");
        if (state == "unsupported")
            return _("Not supported on this computer");
        if (state == "waiting")
            return _("Waiting for the iPhone");
        if (state == "connecting")
            return _("Connecting");
        if (state == "ready")
            return _("Ready");
        return state;
    }

    std::string hands_free_link_label(const nlohmann::json& hands_free) {
        const std::string link = field(hands_free, "link");
        if (link == "established")
            return with_name(_("Connected"), field(hands_free, "link_holder"));
        if (link == "not_detected")
            return _("Not detected");
        return link.empty() ? link : _("Unknown");
    }

    std::string call_interface_label(const nlohmann::json& hands_free) {
        const std::string call_interface = field(hands_free, "interface");
        if (call_interface == "available")
            return with_name(_("Available"), display_holder(field(hands_free, "backend")));
        if (call_interface == "unsupported")
            return _("None");
        return call_interface.empty() ? call_interface : _("Unknown");
    }

    std::string hands_free_details(const nlohmann::json& connection) {
        const auto it = connection.is_object() ? connection.find("hands_free") : connection.end();
        if (!connection.is_object() || it == connection.end() || !it->is_object())
            return {};
        std::string out = field(*it, "reason");
        const auto line = [&](const char* format, const std::string& value) {
            if (!value.empty())
                out += (out.empty() ? "" : "\n") + tr_format(format, value);
        };
        // TRANSLATORS: {} is "Off", "Ready", "Not supported on this computer"...
        line(_("Call control: {}"), hfp_state_label(*it));
        // TRANSLATORS: The Bluetooth link calls use. {} is "Connected (WirePlumber)", "Not detected"...
        line(_("Hands-free link: {}"), hands_free_link_label(*it));
        // TRANSLATORS: What Tether controls calls through. {} is "Available (PipeWire)", "None"...
        line(_("Call interface: {}"), call_interface_label(*it));
        return out;
    }

    std::optional<int> parse_bluez_version(const std::string& text) {
        int major = 0;
        int minor = 0;
        const char* end = text.data() + text.size();
        const auto dot = std::from_chars(text.data(), end, major);
        if (dot.ec != std::errc() || dot.ptr == end || *dot.ptr != '.')
            return std::nullopt;
        if (std::from_chars(dot.ptr + 1, end, minor).ec != std::errc() || major <= 0 || minor < 0 || minor > 99)
            return std::nullopt;
        return major * 100 + minor;
    }

    std::optional<int> bluez_version_from_modalias(const std::string& modalias) {
        // The Linux Foundation's vendor id and BlueZ's product id; the device id is the version.
        constexpr std::string_view PREFIX = "usb:v1d6bp0246d";
        const std::string text = lower(modalias);
        if (text.size() != PREFIX.size() + 4 || text.rfind(PREFIX, 0) != 0)
            return std::nullopt;
        unsigned version = 0;
        const char* end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data() + PREFIX.size(), end, version, 16);
        if (parsed.ec != std::errc() || parsed.ptr != end || version == 0)
            return std::nullopt;
        return static_cast<int>((version >> 8) * 100 + (version & 0xff));
    }

    CallInterface bluez_call_interface(const BluezObjects& objects, const std::string& installed_version) {
        if (!objects.telephony.empty())
            return CallInterface::Available;
        std::optional<int> version;
        for (const auto& adapter : objects.adapters)
            if (!version)
                version = bluez_version_from_modalias(adapter.modalias);
        if (!version)
            version = parse_bluez_version(installed_version);
        if (!version)
            return CallInterface::Unknown;
        return *version >= BLUEZ_TELEPHONY_VERSION ? CallInterface::Available : CallInterface::Unsupported;
    }

    std::optional<std::string> rfcomm_audio_holder(const fs::path& proc) {
        std::ifstream table(proc / "net" / "rfcomm");
        std::string line;
        // The header is there even with no sockets.
        if (!table.is_open() || !std::getline(table, line))
            return std::nullopt;
        std::istringstream header(line);
        int column = -1;
        std::string word;
        for (int i = 0; header >> word; ++i)
            if (word == "Inode")
                column = i;
        if (column < 0)
            return std::nullopt;

        std::set<std::string> sockets;
        while (std::getline(table, line)) {
            std::istringstream row(line);
            for (int i = 0; row >> word; ++i)
                if (i == column)
                    sockets.insert("socket:[" + word + "]");
        }

        std::error_code ec;
        fs::directory_iterator processes(proc, ec);
        if (ec)
            return std::nullopt;
        bool readable = false;
        for (; processes != fs::directory_iterator(); processes.increment(ec)) {
            if (ec)
                break;
            const std::string pid = processes->path().filename().string();
            if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](unsigned char c) { return std::isdigit(c); }))
                continue;
            const std::string comm = first_line(processes->path() / "comm");
            if (!is_audio_service(comm))
                continue;
            std::error_code fd_error;
            fs::directory_iterator fds(processes->path() / "fd", fd_error);
            if (fd_error)
                continue;
            readable = true;
            for (; fds != fs::directory_iterator(); fds.increment(fd_error)) {
                if (fd_error)
                    break;
                std::error_code link_error;
                if (sockets.contains(fs::read_symlink(fds->path(), link_error).string()))
                    return comm;
            }
        }
        // With no audio service to look into, something else could hold the link.
        if (!readable)
            return std::nullopt;
        return std::string{};
    }

    HandsFreeLink
        detect_hands_free_link(const BluezObjects& objects, const std::string& address, const fs::path& proc) {
        const Device* phone = nullptr;
        bool others = false;
        for (const auto& device : objects.devices) {
            if (iequals(device.address, address))
                phone = &device;
            else if (device.connected && has_headset_profile(device))
                others = true;
        }
        if (!phone || !phone->classic_link_up())
            return {LinkState::NotDetected, {}};

        const auto holder = rfcomm_audio_holder(proc);
        if (!holder)
            return {};
        if (holder->empty())
            return {LinkState::NotDetected, {}};
        if (others)
            return {};
        return {LinkState::Established, *holder};
    }

    HandsFreeLink HandsFreeLinkProbe::look(const BluezObjects& objects,
                                           const std::string& address,
                                           int64_t now,
                                           const fs::path& proc) {
        std::string seen = address;
        for (const auto& device : objects.devices)
            if (device.connected)
                seen += "\n" + device.path + (device.classic_link_up() ? " up" : " down") +
                        (has_headset_profile(device) ? " headset" : "");
        std::ifstream table(proc / "net" / "rfcomm");
        seen.append("\n").append(std::istreambuf_iterator<char>(table), std::istreambuf_iterator<char>());

        // An answer of "cannot tell" is not worth keeping.
        if (seen != seen_ || now >= next_scan_ || link_.state == LinkState::Unknown) {
            seen_ = std::move(seen);
            next_scan_ = now + RESCAN_SECONDS;
            link_ = detect_hands_free_link(objects, address, proc);
        }
        return link_;
    }

} // namespace tether::bluetooth
