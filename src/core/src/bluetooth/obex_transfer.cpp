#include "tether/bluetooth/obex_transfer.hpp"
#include "dbus_util.hpp"
#include "tether/net.hpp"

#include <algorithm>
#include <chrono>

namespace tether::bluetooth {

    namespace {

        constexpr const char* IFACE_TRANSFER = "org.bluez.obex.Transfer1";
        // How long to go without asking again when obexd says nothing.
        constexpr int POLL_MIN_MS = 50;
        constexpr int POLL_MAX_MS = 400;

        // Wakes when obexd reports a change on one transfer. Its signals are delivered to a context of its own, which
        // only this thread runs.
        class TransferSignals {
        public:
            TransferSignals(GDBusConnection* bus, const std::string& path) : bus_(bus) {
                context_ = g_main_context_new();
                g_main_context_push_thread_default(context_);
                subscription_ = g_dbus_connection_signal_subscribe(
                    bus_,
                    OBEX_NAME,
                    IFACE_PROPS,
                    "PropertiesChanged",
                    path.c_str(),
                    IFACE_TRANSFER,
                    G_DBUS_SIGNAL_FLAGS_NONE,
                    +[](GDBusConnection*,
                        const gchar*,
                        const gchar*,
                        const gchar*,
                        const gchar*,
                        GVariant* parameters,
                        gpointer user_data) { static_cast<TransferSignals*>(user_data)->on_changed(parameters); },
                    this,
                    nullptr);
            }

            ~TransferSignals() {
                g_dbus_connection_signal_unsubscribe(bus_, subscription_);
                // GDBus drops its reference to the context from a source it leaves on it.
                while (g_main_context_iteration(context_, FALSE)) {
                }
                g_main_context_pop_thread_default(context_);
                g_main_context_unref(context_);
            }

            TransferSignals(const TransferSignals&) = delete;
            TransferSignals& operator=(const TransferSignals&) = delete;

            // Returns once the status changed or `ms` have passed. Progress alone does not count.
            void wait(int ms) {
                changed_ = false;
                bool expired = false;
                GSource* timer = g_timeout_source_new(static_cast<guint>(ms));
                g_source_set_callback(
                    timer,
                    +[](gpointer user_data) -> gboolean {
                        *static_cast<bool*>(user_data) = true;
                        return G_SOURCE_REMOVE;
                    },
                    &expired,
                    nullptr);
                g_source_attach(timer, context_);
                while (!changed_ && !expired)
                    g_main_context_iteration(context_, TRUE);
                g_source_destroy(timer);
                g_source_unref(timer);
            }

        private:
            void on_changed(GVariant* parameters) {
                if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(sa{sv}as)")))
                    return;
                GVariant* changed = g_variant_get_child_value(parameters, 1);
                if (GVariant* status = g_variant_lookup_value(changed, "Status", nullptr)) {
                    changed_ = true;
                    g_variant_unref(status);
                }
                g_variant_unref(changed);
            }

            GDBusConnection* bus_;
            GMainContext* context_ = nullptr;
            guint subscription_ = 0;
            bool changed_ = false;
        };

        TransferState poll_once(GDBusConnection* bus, const std::string& path) {
            GError* error = nullptr;
            GVariant* reply = g_dbus_connection_call_sync(bus,
                                                          OBEX_NAME,
                                                          path.c_str(),
                                                          IFACE_PROPS,
                                                          "Get",
                                                          g_variant_new("(ss)", IFACE_TRANSFER, "Status"),
                                                          G_VARIANT_TYPE("(v)"),
                                                          G_DBUS_CALL_FLAGS_NONE,
                                                          5000,
                                                          nullptr,
                                                          &error);
            if (!reply) {
                g_clear_error(&error);
                return TransferState::Gone;
            }

            GVariant* boxed = nullptr;
            g_variant_get(reply, "(v)", &boxed);
            std::string status;
            if (boxed && g_variant_is_of_type(boxed, G_VARIANT_TYPE_STRING))
                status = g_variant_get_string(boxed, nullptr);
            if (boxed)
                g_variant_unref(boxed);
            g_variant_unref(reply);

            if (status == "complete")
                return TransferState::Complete;
            if (status == "error")
                return TransferState::Error;
            return TransferState::Active;
        }

    } // namespace

    TransferState wait_for_transfer(GDBusConnection* bus, const std::string& path, int timeout_seconds) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
        TransferState state = TransferState::Active;
        TransferSignals signals(bus, path);
        int pause_ms = POLL_MIN_MS;
        while (std::chrono::steady_clock::now() < deadline) {
            state = poll_once(bus, path);
            if (state == TransferState::Complete || state == TransferState::Error)
                return state;
            // obexd drops the transfer object as soon as it settles, on success and
            // on failure alike, so polling loses the final status more often than it
            // catches it. Reporting the disappearance as a failure strands a message
            // the phone did deliver: no local copy, nothing in the conversation, and
            // the composer still holding text that was already sent.
            // ponytail: an object vanishing is read as success; subscribe to
            // PropertiesChanged on the transfer path before pushing if telling a
            // rejected send apart from an accepted one starts to matter.
            if (state == TransferState::Gone)
                return TransferState::Complete;
            signals.wait(pause_ms);
            pause_ms = std::min(pause_ms * 2, POLL_MAX_MS);
        }
        return state;
    }

    uint64_t transfer_progress(GDBusConnection* bus, const std::string& path) {
        GVariant* reply = g_dbus_connection_call_sync(bus,
                                                      OBEX_NAME,
                                                      path.c_str(),
                                                      IFACE_PROPS,
                                                      "Get",
                                                      g_variant_new("(ss)", IFACE_TRANSFER, "Transferred"),
                                                      G_VARIANT_TYPE("(v)"),
                                                      G_DBUS_CALL_FLAGS_NONE,
                                                      5000,
                                                      nullptr,
                                                      nullptr);
        if (!reply)
            return 0;
        GVariant* boxed = nullptr;
        g_variant_get(reply, "(v)", &boxed);
        const uint64_t bytes = g_variant_is_of_type(boxed, G_VARIANT_TYPE_UINT64) ? g_variant_get_uint64(boxed) : 0;
        g_variant_unref(boxed);
        g_variant_unref(reply);
        return bytes;
    }

    void cancel_transfer(GDBusConnection* bus, const std::string& path) {
        call_void(bus, OBEX_NAME, path, IFACE_TRANSFER, "Cancel", nullptr, 5000);
    }

    std::filesystem::path obex_staging_path(const std::string& name) {
        try {
            return std::filesystem::path(get_runtime_dir()) / name;
        } catch (const std::exception&) {
            return {};
        }
    }

} // namespace tether::bluetooth
