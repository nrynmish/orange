#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <tether/bluetooth/hands_free.hpp>
#include <tether/bluetooth/objects.hpp>
#include <tether/bluetooth/telephony.hpp>
#include <unistd.h>

using namespace tether::bluetooth;
namespace fs = std::filesystem;

namespace {

    constexpr const char* PHONE = "02:00:00:00:00:01";

    HandsFree with(CallInterface call_interface, LinkState link = LinkState::NotDetected) {
        HandsFree out;
        out.enabled = true;
        out.call_interface = call_interface;
        out.link = {link, link == LinkState::Established ? "wireplumber" : ""};
        return out;
    }

    // A /proc with one RFCOMM socket and one process.
    class Proc {
    public:
        Proc() {
            char dir[] = "/tmp/tether-proc-XXXXXX";
            root = mkdtemp(dir);
            fs::create_directories(root / "net");
            table("sk               RefCnt Rmem   Wmem   User   Inode  Parent\n"
                  "0000000000000000 2      0      0      0      670547 0     \n");
        }
        ~Proc() { fs::remove_all(root); }

        void table(const std::string& text) { std::ofstream(root / "net/rfcomm") << text; }
        void process(const std::string& pid, const std::string& comm, const std::string& inode) {
            fs::create_directories(root / pid / "fd");
            std::ofstream(root / pid / "comm") << comm << "\n";
            fs::create_symlink("socket:[" + inode + "]", root / pid / "fd/38");
        }

        fs::path root;
    };

    BluezObjects connected_phone() {
        BluezObjects objects;
        Device phone;
        phone.path = "/org/bluez/hci0/dev_02_00_00_00_00_01";
        phone.address = PHONE;
        phone.connected = true;
        phone.uuids = {UUID_HFP_AG};
        objects.devices.push_back(phone);
        return objects;
    }

    BluezObjects adapter_with(const std::string& modalias) {
        BluezObjects objects;
        Adapter adapter;
        adapter.modalias = modalias;
        objects.adapters.push_back(adapter);
        return objects;
    }

    class StackSource : public TelephonySource {
    public:
        CallInterface offers = CallInterface::Unsupported;
        TelephonySnapshot snap;
        TelephonyIds ids() const override { return {"pipewire", "b", "g", "t", "c", false, false}; }
        GDBusConnection* connection() const override { return nullptr; }
        TelephonySnapshot snapshot() const override { return snap; }
        CallInterface call_interface() const override { return offers; }
    };

    std::unique_ptr<TelephonyClient> client(CallInterface offers, const std::string& gateway_state = {}) {
        auto source = std::make_unique<StackSource>();
        source->offers = offers;
        if (!gateway_state.empty()) {
            source->snap.gateway.path = "/ag1";
            source->snap.gateway.state = gateway_state;
        }
        std::vector<std::unique_ptr<TelephonySource>> sources;
        sources.push_back(std::move(source));
        return std::make_unique<TelephonyClient>(std::move(sources), PHONE);
    }

} // namespace

TEST(HandsFree, OffWhateverElseHolds) {
    HandsFree status = with(CallInterface::Available, LinkState::Established);
    status.enabled = false;
    EXPECT_EQ(status.state(), HfpState::Off);
    status.call_interface = CallInterface::Unsupported;
    EXPECT_EQ(status.state(), HfpState::Off);
    EXPECT_FALSE(status.supported()) << "off must not hide that turning it on would not help";
}

TEST(HandsFree, UnsupportedIsNotAFailedConnection) {
    const HandsFree status = with(CallInterface::Unsupported, LinkState::Established);
    EXPECT_EQ(status.state(), HfpState::Unsupported);

    const auto j = to_json(status);
    EXPECT_EQ(j["state"], "unsupported");
    EXPECT_EQ(j["link"], "established");
    EXPECT_EQ(j["link_holder"], "WirePlumber");
    EXPECT_EQ(j["interface"], "unsupported");
    EXPECT_FALSE(j["ready"]);
    const std::string reason = j["reason"];
    EXPECT_NE(reason.find("link is up"), std::string::npos);
    EXPECT_EQ(reason.find("has not connected"), std::string::npos) << "blamed the phone for this computer's gap";
}

TEST(HandsFree, WaitingWhileThePhoneHasNoGateway) {
    EXPECT_EQ(with(CallInterface::Available).state(), HfpState::Waiting);
    EXPECT_EQ(with(CallInterface::Available, LinkState::Established).state(), HfpState::Waiting);
}

// Not knowing is not evidence of a gap, until something holds the link without publishing calls for it.
TEST(HandsFree, UnknownInterfaceIsSupportedUntilTheLinkIsTaken) {
    EXPECT_EQ(with(CallInterface::Unknown).state(), HfpState::Waiting);
    EXPECT_EQ(with(CallInterface::Unknown, LinkState::Unknown).state(), HfpState::Waiting);
    EXPECT_EQ(with(CallInterface::Unknown, LinkState::Established).state(), HfpState::Unsupported);
}

TEST(HandsFree, FollowsTheGateway) {
    EXPECT_EQ(client(CallInterface::Unsupported)->describe().state(), HfpState::Unsupported);
    EXPECT_EQ(client(CallInterface::Available)->describe().state(), HfpState::Waiting);
    EXPECT_EQ(client(CallInterface::Available, "slc_connecting")->describe().state(), HfpState::Connecting);

    const HandsFree ready = client(CallInterface::Available, "connected")->describe();
    EXPECT_EQ(ready.state(), HfpState::Ready);
    EXPECT_EQ(ready.link.state, LinkState::Established);
    EXPECT_EQ(ready.backend, "pipewire");
}

TEST(HandsFree, StatusReasonNamesTheMissingInterface) {
    const auto status = client(CallInterface::Unsupported)->status({LinkState::Established, "wireplumber"});
    EXPECT_FALSE(status.value("available", true));
    EXPECT_NE(status.value("reason", "").find("no call control"), std::string::npos);
    EXPECT_NE(client(CallInterface::Available)->status().value("reason", "").find("has not connected"),
              std::string::npos);
}

TEST(HandsFree, LabelsKeepTheThreeQuestionsApart) {
    const auto j = to_json(with(CallInterface::Unsupported, LinkState::Established));
    EXPECT_EQ(hfp_state_label(j), "Not supported on this computer");
    EXPECT_EQ(hands_free_link_label(j), "Connected (WirePlumber)");
    EXPECT_EQ(call_interface_label(j), "None");
    const std::string details = hands_free_details({{"hands_free", j}});
    EXPECT_NE(details.find("Hands-free link: Connected (WirePlumber)"), std::string::npos);
    EXPECT_NE(details.find("Call interface: None"), std::string::npos);

    EXPECT_EQ(hands_free_details({{"command", "bt_connection_changed"}}), "") << "an older tetherd";
    EXPECT_EQ(hands_free_details(nlohmann::json()), "");
    EXPECT_EQ(hands_free_details({{"hands_free", 3}}), "");
    EXPECT_EQ(hfp_state_label({{"state", 3}}), "");
}

TEST(BluezVersion, ReadsTheDeviceId) {
    EXPECT_EQ(bluez_version_from_modalias("usb:v1D6Bp0246d0548"), 572);
    EXPECT_EQ(bluez_version_from_modalias("usb:v1D6Bp0246d0557"), 587);
    EXPECT_EQ(bluez_version_from_modalias("bluetooth:v004Cp200Ed0100"), std::nullopt) << "main.conf's DeviceID";
    EXPECT_EQ(bluez_version_from_modalias("usb:v1D6Bp0246dZZZZ"), std::nullopt);
    EXPECT_EQ(bluez_version_from_modalias("usb:v1D6Bp0246d0000"), std::nullopt);
    EXPECT_EQ(bluez_version_from_modalias(""), std::nullopt);
    EXPECT_EQ(parse_bluez_version("5.72"), 572);
    EXPECT_EQ(parse_bluez_version("5.9"), 509);
    EXPECT_EQ(parse_bluez_version("six"), std::nullopt);
    EXPECT_EQ(parse_bluez_version("5"), std::nullopt);
}

TEST(BluezCallInterface, FollowsTheVersion) {
    EXPECT_EQ(bluez_call_interface(adapter_with("usb:v1D6Bp0246d0548"), ""), CallInterface::Unsupported);
    EXPECT_EQ(bluez_call_interface(adapter_with("usb:v1D6Bp0246d0556"), ""), CallInterface::Unsupported);
    EXPECT_EQ(bluez_call_interface(adapter_with("usb:v1D6Bp0246d0557"), ""), CallInterface::Available);
    // The running daemon outranks the installed tools.
    EXPECT_EQ(bluez_call_interface(adapter_with("usb:v1D6Bp0246d0548"), "5.87"), CallInterface::Unsupported);
    EXPECT_EQ(bluez_call_interface(adapter_with("bluetooth:v004Cp200Ed0100"), "5.72"), CallInterface::Unsupported);
    EXPECT_EQ(bluez_call_interface(adapter_with("bluetooth:v004Cp200Ed0100"), ""), CallInterface::Unknown);
}

// A distribution can carry the interface in an older version.
TEST(BluezCallInterface, AnExportedObjectOutranksTheVersion) {
    BluezObjects objects = adapter_with("usb:v1D6Bp0246d0548");
    Telephony gateway;
    gateway.path = "/telephony0";
    objects.telephony.push_back(gateway);
    EXPECT_EQ(bluez_call_interface(objects, ""), CallInterface::Available);
}

// Bearer.LE1 says nothing about telephony, in either direction.
TEST(BluezCallInterface, IgnoresTheBearerApi) {
    for (const bool reported : {false, true}) {
        BluezObjects objects = adapter_with("usb:v1D6Bp0246d0548");
        Device device;
        device.bearer_reported = device.has_le_bearer = reported;
        objects.devices.push_back(device);
        EXPECT_EQ(bluez_call_interface(objects, ""), CallInterface::Unsupported);
        objects.adapters.front().modalias = "usb:v1D6Bp0246d0557";
        EXPECT_EQ(bluez_call_interface(objects, ""), CallInterface::Available);
    }
}

TEST(HandsFreeLinkProbe, FindsTheAudioServiceHoldingTheSocket) {
    Proc proc;
    proc.process("2255", "wireplumber", "670547");
    const HandsFreeLink link = detect_hands_free_link(connected_phone(), PHONE, proc.root);
    EXPECT_EQ(link.state, LinkState::Established);
    EXPECT_EQ(link.holder, "wireplumber");
}

TEST(HandsFreeLinkProbe, IgnoresOtherSocketsAndPrograms) {
    Proc proc;
    proc.process("2255", "wireplumber", "999");
    proc.process("300", "somebody", "670547");
    EXPECT_EQ(detect_hands_free_link(connected_phone(), PHONE, proc.root).state, LinkState::NotDetected);
}

TEST(HandsFreeLinkProbe, SaysUnknownWhenItCannotLook) {
    Proc proc;
    EXPECT_EQ(detect_hands_free_link(connected_phone(), PHONE, proc.root).state, LinkState::Unknown)
        << "no audio service was there to look into";
    EXPECT_EQ(detect_hands_free_link(connected_phone(), PHONE, proc.root / "none").state, LinkState::Unknown);
    proc.table("");
    EXPECT_EQ(detect_hands_free_link(connected_phone(), PHONE, proc.root).state, LinkState::Unknown);
}

// The socket does not say whose it is.
TEST(HandsFreeLinkProbe, AConnectedHeadsetMakesItAmbiguous) {
    Proc proc;
    proc.process("2255", "wireplumber", "670547");
    BluezObjects objects = connected_phone();
    Device headset;
    headset.address = "02:00:00:00:00:02";
    headset.connected = true;
    headset.uuids = {"0000111e-0000-1000-8000-00805f9b34fb"};
    objects.devices.push_back(headset);
    EXPECT_EQ(detect_hands_free_link(objects, PHONE, proc.root).state, LinkState::Unknown);
    objects.devices.back().connected = false;
    EXPECT_EQ(detect_hands_free_link(objects, PHONE, proc.root).state, LinkState::Established);
}

// Every process is walked only when something it could turn on has changed.
TEST(HandsFreeLinkProbe, LooksAgainOnlyWhenSomethingChanged) {
    Proc proc;
    proc.process("2255", "wireplumber", "670547");
    tether::bluetooth::HandsFreeLinkProbe probe;
    BluezObjects objects = connected_phone();
    EXPECT_EQ(probe.look(objects, PHONE, 0, proc.root).state, LinkState::Established);

    std::filesystem::remove_all(proc.root / "2255");
    proc.process("300", "bash", "1");
    proc.process("301", "pipewire", "1");
    EXPECT_EQ(probe.look(objects, PHONE, 5, proc.root).state, LinkState::Established) << "walked the processes again";
    EXPECT_EQ(probe.look(objects, PHONE, 60, proc.root).state, LinkState::NotDetected) << "never looks again";

    proc.process("2255", "wireplumber", "670547");
    objects.devices.front().connected = false;
    EXPECT_EQ(probe.look(objects, PHONE, 61, proc.root).state, LinkState::NotDetected);
    objects.devices.front().connected = true;
    EXPECT_EQ(probe.look(objects, PHONE, 62, proc.root).state, LinkState::Established)
        << "the link came back and was not looked at";
}

TEST(HandsFreeLinkProbe, NoLinkWithoutBredr) {
    Proc proc;
    proc.process("2255", "wireplumber", "670547");
    BluezObjects objects = connected_phone();
    objects.devices.front().connected = false;
    EXPECT_EQ(detect_hands_free_link(objects, PHONE, proc.root).state, LinkState::NotDetected);
    EXPECT_EQ(detect_hands_free_link({}, PHONE, proc.root).state, LinkState::NotDetected);
}
