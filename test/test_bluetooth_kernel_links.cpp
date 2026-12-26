#include <gtest/gtest.h>
#include <tether/bluetooth/kernel_links.hpp>

#include <array>
#include <cstring>
#include <string>
#include <vector>

using namespace tether::bluetooth;

// BlueZ 5.72 reports one Paired, Bonded and Connected for both transports. These
// keep four facts apart there: what the adapter can do, whether the phone is
// paired, whether the bond has an LE half, and whether an LE link is up.
namespace {

    constexpr const char* ADAPTER = "/org/bluez/hci0";
    constexpr const char* PHONE = "02:00:00:00:00:01";

    BluezObjects bluez_572(bool connected = true) {
        BluezObjects objects;
        objects.experimental_api = true;

        Adapter adapter;
        adapter.path = ADAPTER;
        adapter.powered = true;
        adapter.device_class = COD_TARGET;
        adapter.roles = {"central", "peripheral"};
        adapter.has_advertising_manager = adapter.has_adv_monitor_manager = true;
        adapter.advertising_instances = 15;
        objects.adapters.push_back(adapter);

        Device phone;
        phone.path = "/org/bluez/hci0/dev_02_00_00_00_00_01";
        phone.adapter_path = ADAPTER;
        phone.address = PHONE;
        phone.paired = phone.bonded = true;
        phone.connected = connected;
        phone.uuids = {UUID_MAP_MAS, UUID_PBAP_PSE, UUID_ANCS};
        objects.devices.push_back(phone);
        return objects;
    }

    KernelLinks links(std::vector<KernelLink> list) { return {{ADAPTER, std::move(list)}}; }

    const KernelLink CLASSIC{PHONE, false, true};
    const KernelLink LE_ENCRYPTED{PHONE, true, true};
    const KernelLink LE_PLAIN{PHONE, true, false};

    bool mentions(const Capability& cap, const char* text) {
        for (const auto& reason : cap.reasons)
            if (reason.find(text) != std::string::npos)
                return true;
        return false;
    }

    void put_link(std::vector<uint8_t>& out, uint8_t type, uint16_t state, uint32_t mode) {
        std::array<uint8_t, 16> entry{0x33, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, type, 0};
        std::memcpy(entry.data() + 10, &state, 2);
        std::memcpy(entry.data() + 12, &mode, 4);
        out.insert(out.end(), entry.begin(), entry.end());
    }

    std::vector<uint8_t> reply_header(uint16_t count) {
        std::vector<uint8_t> out(4);
        std::memcpy(out.data() + 2, &count, 2);
        return out;
    }

} // namespace

TEST(KernelLinks, DecodesTransportAndEncryption) {
    auto reply = reply_header(5);
    put_link(reply, 0x01, 1, 0x46);
    put_link(reply, 0x80, 1, 0x04);
    put_link(reply, 0x80, 1, 0x00);
    put_link(reply, 0x80, 5, 0x04); // still connecting
    put_link(reply, 0x02, 1, 0x04); // eSCO

    EXPECT_EQ(decode_kernel_links(reply), (std::vector<KernelLink>{CLASSIC, LE_ENCRYPTED, LE_PLAIN}));
}

TEST(KernelLinks, ShortOrOverstatedRepliesAreNotReadPast) {
    EXPECT_TRUE(decode_kernel_links({}).empty());
    auto reply = reply_header(9);
    EXPECT_TRUE(decode_kernel_links(reply).empty());
    put_link(reply, 0x01, 1, 0);
    reply.resize(reply.size() + 7);
    EXPECT_EQ(decode_kernel_links(reply).size(), 1u);
}

// A BR/EDR-only bond cannot be told from an idle dual one, so neither is claimed.
TEST(Bluez572, ClassicLinkAloneLeavesTheLeBondUnknown) {
    auto objects = bluez_572();
    apply_kernel_links(objects, links({CLASSIC}), {});
    const auto& phone = objects.devices[0];
    EXPECT_TRUE(phone.classic_link_up());
    EXPECT_FALSE(phone.le_link_up());
    EXPECT_EQ(phone.le_bond(), LeBond::Unknown);

    const auto cap = resolve_capability(objects, true);
    EXPECT_TRUE(cap.le_central && cap.le_peripheral && cap.advertising && cap.secure_connections);
    EXPECT_TRUE(cap.bonded_device_present);
    EXPECT_FALSE(cap.bond_has_le) << "an LE-capable adapter is not an LE bond";
    EXPECT_TRUE(cap.bond_le_unknown);
    EXPECT_FALSE(mentions(cap, "BR/EDR only"));
    EXPECT_FALSE(mentions(cap, "Forget This Device"));
    EXPECT_TRUE(mentions(cap, "does not report"));
}

TEST(Bluez572, AnEncryptedLeLinkProvesADualBond) {
    auto objects = bluez_572();
    apply_kernel_links(objects, links({CLASSIC, LE_ENCRYPTED}), {});
    const auto& phone = objects.devices[0];
    EXPECT_TRUE(phone.classic_link_up());
    EXPECT_TRUE(phone.le_link_up());
    EXPECT_EQ(phone.le_bond(), LeBond::Bonded);
    EXPECT_FALSE(phone.has_le_bearer) << "invented a Bearer.LE1";

    const auto cap = resolve_capability(objects);
    EXPECT_TRUE(cap.bond_has_le);
    EXPECT_FALSE(cap.bond_le_unknown);
    EXPECT_NE(cap.bearer_api, BearerApi::Confirmed);
    EXPECT_FALSE(mentions(cap, "does not report"));
}

TEST(Bluez572, AnUnencryptedOrUnbondedLeLinkProvesNoBond) {
    auto objects = bluez_572();
    apply_kernel_links(objects, links({LE_PLAIN}), {});
    EXPECT_TRUE(objects.devices[0].le_link_up());
    EXPECT_EQ(objects.devices[0].le_bond(), LeBond::Unknown);

    auto paired_only = bluez_572();
    paired_only.devices[0].bonded = false;
    apply_kernel_links(paired_only, links({LE_ENCRYPTED}), {});
    EXPECT_EQ(paired_only.devices[0].le_bond(), LeBond::Unknown);

    auto other = bluez_572();
    apply_kernel_links(other, links({{"02:00:00:00:00:09", true, true}}), {});
    EXPECT_FALSE(other.devices[0].le_link_up());
    EXPECT_EQ(other.devices[0].le_bond(), LeBond::Unknown);
}

// Device1.Connected is true for either transport there.
TEST(Bluez572, LeAloneIsNotAClassicLink) {
    auto objects = bluez_572();
    apply_kernel_links(objects, links({LE_ENCRYPTED}), {});
    EXPECT_TRUE(objects.devices[0].connected);
    EXPECT_FALSE(objects.devices[0].classic_link_up());
}

// #303: ANCS can run over BR/EDR ATT, which must not read as an LE link.
TEST(Bluez572, AncsOverClassicIsNotAnLeLink) {
    auto objects = bluez_572();
    objects.devices[0].ancs_notifying = objects.devices[0].services_resolved = true;
    apply_kernel_links(objects, links({CLASSIC}), {});
    EXPECT_FALSE(objects.devices[0].le_link_up());

    const auto cap = resolve_capability(objects);
    EXPECT_TRUE(cap.bond_carries_ancs);
    EXPECT_FALSE(cap.bond_has_le);
    EXPECT_FALSE(mentions(cap, "does not report")) << "notifications are already arriving";
}

TEST(Bluez572, TheProvenBondOutlivesTheLinkButNotThePairing) {
    auto up = bluez_572();
    apply_kernel_links(up, links({CLASSIC, LE_ENCRYPTED}), {});

    auto away = bluez_572(false);
    apply_kernel_links(away, links({}), up);
    EXPECT_FALSE(away.devices[0].le_link_up());
    EXPECT_FALSE(away.devices[0].classic_link_up());
    EXPECT_EQ(away.devices[0].le_bond(), LeBond::Bonded);

    auto back = bluez_572();
    apply_kernel_links(back, links({CLASSIC}), away);
    EXPECT_TRUE(back.devices[0].classic_link_up());
    EXPECT_FALSE(back.devices[0].le_link_up());
    EXPECT_EQ(back.devices[0].le_bond(), LeBond::Bonded);

    auto forgotten = bluez_572(false);
    forgotten.devices[0].paired = forgotten.devices[0].bonded = false;
    apply_kernel_links(forgotten, links({}), back);
    auto repaired = bluez_572();
    apply_kernel_links(repaired, links({CLASSIC}), forgotten);
    EXPECT_EQ(repaired.devices[0].le_bond(), LeBond::Unknown) << "a new bond has to prove itself";
}

TEST(Bluez572, AnUnreadableKernelLeavesEverythingUnknown) {
    auto objects = bluez_572();
    apply_kernel_links(objects, {}, {});
    EXPECT_FALSE(objects.devices[0].le_link_observed.has_value());
    EXPECT_FALSE(objects.devices[0].classic_state_known);
    EXPECT_TRUE(objects.devices[0].classic_link_up()) << "falls back to Device1.Connected";
    EXPECT_EQ(objects.devices[0].le_bond(), LeBond::Unknown);
}

TEST(Bluez572, MissingMetadataIsNotAPairedPhone) {
    BluezObjects objects;
    objects.adapters = bluez_572().adapters;
    Device bare;
    bare.path = "/org/bluez/hci0/dev_02_00_00_00_00_01";
    bare.adapter_path = ADAPTER;
    objects.devices.push_back(bare);
    EXPECT_FALSE(needs_kernel_links(objects));
    apply_kernel_links(objects, links({LE_ENCRYPTED}), {});
    EXPECT_FALSE(objects.devices[0].le_link_observed.has_value());

    // Paired, with no address to match a link against.
    objects.devices[0].paired = objects.devices[0].bonded = true;
    apply_kernel_links(objects, links({LE_ENCRYPTED}), {});
    EXPECT_FALSE(objects.devices[0].le_link_up());
    EXPECT_EQ(objects.devices[0].le_bond(), LeBond::Unknown);
}

TEST(Bluez572, SecureConnectionsOffIsReportedApartFromTheBond) {
    auto objects = bluez_572();
    apply_kernel_links(objects, links({CLASSIC}), {});
    const auto cap = resolve_capability(objects, false);
    EXPECT_TRUE(cap.secure_connections_known);
    EXPECT_FALSE(cap.secure_connections);
    EXPECT_FALSE(cap.bond_has_le);
    EXPECT_TRUE(cap.bond_le_unknown) << "legacy LE pairing also makes LE keys, so this proves nothing";
}

// With the bearer API, BlueZ's word is final and the kernel is never consulted.
TEST(NewerBluez, KernelLinksChangeNothing) {
    for (const bool le_bonded : {true, false}) {
        auto objects = bluez_572();
        auto& phone = objects.devices[0];
        phone.bearer_reported = phone.has_le_bearer = phone.has_classic_bearer = true;
        phone.le_bonded = le_bonded;
        phone.classic_state_known = phone.classic_connected = true;
        const auto untouched = objects;

        EXPECT_FALSE(needs_kernel_links(objects));
        apply_kernel_links(objects, links({LE_ENCRYPTED}), {});
        EXPECT_EQ(objects, untouched);

        const auto cap = resolve_capability(objects);
        EXPECT_EQ(cap.bearer_api, BearerApi::Confirmed);
        EXPECT_EQ(cap.bond_has_le, le_bonded);
        EXPECT_FALSE(cap.bond_le_unknown);
        EXPECT_EQ(mentions(cap, "BR/EDR only"), !le_bonded);
    }
}

// Newer BlueZ puts Bearer.BREDR1 on a BR/EDR-only device, and 5.72 puts nothing there.
TEST(NewerBluez, AClassicBearerAloneIsAnAnswer) {
    const auto parse = [](const std::string& bearer) {
        const std::string text = "{'/org/bluez/hci0/dev_02_00_00_00_00_01': {'org.bluez.Device1': "
                                 "{'Paired': <true>, 'Bonded': <true>}" +
                                 bearer + "}}";
        GVariant* v = g_variant_parse(G_VARIANT_TYPE("a{oa{sa{sv}}}"), text.c_str(), nullptr, nullptr, nullptr);
        auto objects = parse_managed_objects(v);
        if (v)
            g_variant_unref(v);
        return objects;
    };
    const auto newer = parse(", 'org.bluez.Bearer.BREDR1': {'Bonded': <true>}");
    ASSERT_EQ(newer.devices.size(), 1u);
    EXPECT_EQ(newer.devices[0].le_bond(), LeBond::None);
    EXPECT_FALSE(needs_kernel_links(newer));

    const auto older = parse("");
    ASSERT_EQ(older.devices.size(), 1u);
    EXPECT_EQ(older.devices[0].le_bond(), LeBond::Unknown);
    EXPECT_TRUE(needs_kernel_links(older));
}
