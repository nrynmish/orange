#pragma once

#include <cstdint>
#include <filesystem>
#include <gio/gio.h>
#include <string>

namespace tether::bluetooth {

    // obexd removes a transfer object as soon as it finishes, so an object that
    // has disappeared is a normal terminal state rather than a failure.
    enum class TransferState { Active, Complete, Error, Gone };

    // Polls a transfer to completion. Returns Active only when the timeout ran
    // out with the transfer still in progress.
    TransferState wait_for_transfer(GDBusConnection* bus, const std::string& path, int timeout_seconds);

    // Bytes the transfer has moved so far, or 0 when it has moved none or is gone.
    uint64_t transfer_progress(GDBusConnection* bus, const std::string& path);

    // Aborts a transfer. Best effort: one that already settled is gone.
    void cancel_transfer(GDBusConnection* bus, const std::string& path);

    // Where to stage a file obexd reads or writes.
    std::filesystem::path obex_staging_path(const std::string& name);

} // namespace tether::bluetooth
