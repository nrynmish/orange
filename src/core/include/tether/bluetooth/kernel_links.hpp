#pragma once

#include "tether/bluetooth/objects.hpp"

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

// Live links as the kernel reports them. BlueZ before the bearer API (5.72 among
// them) merges both transports into one Device1.Connected and one Device1.Bonded,
// so this is the only unprivileged way to tell an LE link from a BR/EDR one there.
// The reply carries addresses, link types and security flags, never keys.
namespace tether::bluetooth {

    struct KernelLink {
        std::string address;
        // LE rather than BR/EDR. SCO and isochronous links are not listed.
        bool le = false;
        bool encrypted = false;

        bool operator==(const KernelLink&) const = default;
    };

    // Adapter object path to its links. An adapter that could not be read has no entry,
    // which is not the same as an entry with no links.
    using KernelLinks = std::map<std::string, std::vector<KernelLink>>;

    // Decodes the hci_conn_list_req buffer HCIGETCONNLIST fills in. Tolerates a short buffer.
    std::vector<KernelLink> decode_kernel_links(std::span<const uint8_t> reply);

    // Asks the kernel for every adapter's links. Sends nothing to a controller.
    KernelLinks read_kernel_links(const std::vector<Adapter>& adapters);

    // Whether any paired device is on a BlueZ that does not report bearers.
    bool needs_kernel_links(const BluezObjects& objects);

    // Fills in the link state, and any LE bond it proves, of paired devices whose
    // bearers BlueZ does not report. Every other device is left alone. `previous` is
    // the last snapshot: a bond outlives the link that proved it.
    void apply_kernel_links(BluezObjects& objects, const KernelLinks& links, const BluezObjects& previous);

} // namespace tether::bluetooth
