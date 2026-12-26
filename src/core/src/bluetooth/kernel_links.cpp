#include "tether/bluetooth/kernel_links.hpp"
#include "dbus_util.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace tether::bluetooth {

    namespace {

        // Kernel ABI from net/bluetooth/hci_sock.h and hci.h, which the UAPI headers do not
        // ship. Spelled out so libbluetooth is not a dependency for one ioctl.
        constexpr int PROTO_HCI = 1;
        constexpr unsigned long GET_CONN_LIST = _IOR('H', 212, int);
        constexpr uint8_t LINK_ACL = 0x01;
        constexpr uint8_t LINK_LE = 0x80;
        constexpr uint16_t STATE_CONNECTED = 1;
        constexpr uint32_t MODE_ENCRYPT = 0x0004;

        // struct hci_conn_list_req { u16 dev_id; u16 conn_num; hci_conn_info[] }
        constexpr size_t HEADER_SIZE = 4;
        // struct hci_conn_info { u16 handle; u8 bdaddr[6]; u8 type; u8 out; u16 state; u32 link_mode; }
        constexpr size_t ENTRY_SIZE = 16;
        constexpr uint16_t MAX_LINKS = 32;

        template <typename T> T read_at(std::span<const uint8_t> data, size_t offset) {
            T out{};
            std::memcpy(&out, data.data() + offset, sizeof(out));
            return out;
        }

        // /org/bluez/hci0 -> 0
        bool adapter_index(const std::string& path, uint16_t& index) {
            const auto at = path.rfind("/hci");
            if (at == std::string::npos)
                return false;
            const char* first = path.data() + at + 4;
            const char* last = path.data() + path.size();
            const auto [end, error] = std::from_chars(first, last, index);
            return error == std::errc{} && end == last;
        }

        bool unreported(const Device& device) { return (device.paired || device.bonded) && !device.bearer_reported; }

    } // namespace

    std::vector<KernelLink> decode_kernel_links(std::span<const uint8_t> reply) {
        std::vector<KernelLink> out;
        if (reply.size() < HEADER_SIZE)
            return out;

        const size_t count = std::min<size_t>(read_at<uint16_t>(reply, 2), (reply.size() - HEADER_SIZE) / ENTRY_SIZE);
        for (size_t i = 0; i < count; ++i) {
            const auto entry = reply.subspan(HEADER_SIZE + i * ENTRY_SIZE, ENTRY_SIZE);
            const uint8_t type = entry[8];
            if ((type != LINK_ACL && type != LINK_LE) || read_at<uint16_t>(entry, 10) != STATE_CONNECTED)
                continue;

            KernelLink link;
            char address[18];
            // bdaddr_t is little-endian.
            std::snprintf(address,
                          sizeof(address),
                          "%02X:%02X:%02X:%02X:%02X:%02X",
                          entry[7],
                          entry[6],
                          entry[5],
                          entry[4],
                          entry[3],
                          entry[2]);
            link.address = address;
            link.le = type == LINK_LE;
            link.encrypted = (read_at<uint32_t>(entry, 12) & MODE_ENCRYPT) != 0;
            out.push_back(std::move(link));
        }
        return out;
    }

    KernelLinks read_kernel_links(const std::vector<Adapter>& adapters) {
        KernelLinks out;
        // Refused in a sandbox that filters the address family; the state then stays unknown.
        const int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, PROTO_HCI);
        if (fd < 0)
            return out;

        for (const auto& adapter : adapters) {
            uint16_t index = 0;
            if (!adapter_index(adapter.path, index))
                continue;
            alignas(4) std::array<uint8_t, HEADER_SIZE + MAX_LINKS * ENTRY_SIZE> buffer{};
            std::memcpy(buffer.data(), &index, sizeof(index));
            std::memcpy(buffer.data() + 2, &MAX_LINKS, sizeof(MAX_LINKS));
            if (ioctl(fd, GET_CONN_LIST, buffer.data()) == 0)
                out[adapter.path] = decode_kernel_links(buffer);
        }
        close(fd);
        return out;
    }

    bool needs_kernel_links(const BluezObjects& objects) {
        return std::any_of(objects.devices.begin(), objects.devices.end(), unreported);
    }

    void apply_kernel_links(BluezObjects& objects, const KernelLinks& links, const BluezObjects& previous) {
        for (auto& device : objects.devices) {
            if (!unreported(device))
                continue;

            const Device* before = previous.find_device(device.path);
            if (before && before->bonded && device.bonded && iequals(before->address, device.address))
                device.le_bond_observed = before->le_bond_observed;

            const auto adapter = links.find(device.adapter_path);
            if (adapter == links.end())
                continue;

            bool classic = false;
            bool le = false;
            bool le_encrypted = false;
            for (const auto& link : adapter->second) {
                if (!iequals(link.address, device.address))
                    continue;
                (link.le ? le : classic) = true;
                le_encrypted = le_encrypted || (link.le && link.encrypted);
            }

            // BlueZ drops Connected before the kernel forgets a dying link.
            device.classic_state_known = true;
            device.classic_connected = device.connected && classic;
            device.le_link_observed = device.connected && le;
            // An LE link is encrypted with an LE key, so a bonded phone on one has an LE
            // bond. A link that is merely up proves nothing: anyone may open one.
            if (device.bonded && *device.le_link_observed && le_encrypted)
                device.le_bond_observed = true;
        }
    }

} // namespace tether::bluetooth
