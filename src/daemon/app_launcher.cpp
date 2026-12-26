#include "app_launcher.hpp"

#include <filesystem>
#include <fstream>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <string>
#include <tether/bluetooth/ancs/notifications.hpp>
#include <tether/log.hpp>

namespace tether {

    bool sandboxed() {
        static const bool yes = std::filesystem::exists("/.flatpak-info");
        return yes;
    }

    namespace {

        // Whether systemd runs this daemon as a service of its own.
        bool in_own_service() {
            std::ifstream cgroup("/proc/self/cgroup");
            std::string line;
            while (std::getline(cgroup, line))
                if (line.ends_with("/tetherd.service"))
                    return true;
            return false;
        }

        // An app started from here lands in the daemon's cgroup, and systemd ends everything in it when the service
        // stops or restarts. Moves the app to a scope of its own, the way a desktop starts one.
        void move_to_own_scope(gint pid) {
            GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
            if (!bus)
                return;
            GVariantBuilder properties;
            g_variant_builder_init(&properties, G_VARIANT_TYPE("a(sv)"));
            const guint32 pids[] = {static_cast<guint32>(pid)};
            g_variant_builder_add(&properties,
                                  "(sv)",
                                  "PIDs",
                                  g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32, pids, 1, sizeof(pids[0])));
            g_variant_builder_add(&properties, "(sv)", "CollectMode", g_variant_new_string("inactive-or-failed"));
            const std::string name = "app-tether-opened-" + std::to_string(pid) + ".scope";
            GError* error = nullptr;
            GVariant* reply = g_dbus_connection_call_sync(
                bus,
                "org.freedesktop.systemd1",
                "/org/freedesktop/systemd1",
                "org.freedesktop.systemd1.Manager",
                "StartTransientUnit",
                g_variant_new("(ssa(sv)a(sa(sv)))", name.c_str(), "fail", &properties, nullptr),
                nullptr,
                G_DBUS_CALL_FLAGS_NO_AUTO_START,
                2000,
                nullptr,
                &error);
            if (reply)
                g_variant_unref(reply);
            else
                debug::log(WARN, "An opened app stays in the daemon's service: {}", error ? error->message : "unknown");
            g_clear_error(&error);
            g_object_unref(bus);
        }

        void on_launched(GAppLaunchContext*, GAppInfo*, GVariant* platform_data, gpointer) {
            gint pid = 0;
            if (platform_data && g_variant_lookup(platform_data, "pid", "i", &pid) && pid > 0)
                move_to_own_scope(pid);
        }

        // Null when what is launched can stay where it lands. The caller unrefs it.
        GAppLaunchContext* launch_context() {
            static const bool needed = in_own_service();
            if (!needed)
                return nullptr;
            GAppLaunchContext* context = g_app_launch_context_new();
            g_signal_connect(context, "launched", G_CALLBACK(on_launched), nullptr);
            return context;
        }

    } // namespace

    bool launch_uri(const std::string& uri) {
        GError* error = nullptr;
        GAppLaunchContext* context = launch_context();
        gboolean ok = g_app_info_launch_default_for_uri(uri.c_str(), context, &error);
        g_clear_object(&context);
        if (!ok) {
            debug::log(ERR,
                       "Failed to open a URI ({} {})",
                       error ? g_quark_to_string(error->domain) : "unknown",
                       error ? error->code : 0);
            g_clear_error(&error);
            return false;
        }

        return true;
    }

    AppLauncher resolve_launcher(const std::string& app_id) {
        const auto target = bluetooth::ancs::launch_target(app_id);

        if (!target.uri_scheme.empty()) {
            if (GAppInfo* info = g_app_info_get_default_for_uri_scheme(target.uri_scheme.c_str())) {
                // Launch the handler itself rather than a bare "scheme://" the app
                // would have to make sense of.
                const char* id = g_app_info_get_id(info);
                const char* name = g_app_info_get_display_name(info);
                AppLauncher launcher{id ? id : target.uri_scheme + "://", name ? name : ""};
                g_object_unref(info);
                return launcher;
            }
            if (sandboxed())
                return {target.uri_scheme + "://", ""};
        }

        for (const auto& id : target.desktop_ids) {
            const std::string entry = id + ".desktop";
            if (GDesktopAppInfo* info = g_desktop_app_info_new(entry.c_str())) {
                const char* name = g_app_info_get_display_name(G_APP_INFO(info));
                AppLauncher launcher{entry, name ? name : ""};
                g_object_unref(info);
                return launcher;
            }
        }
        return {};
    }

    bool launch_app(const std::string& payload) {
        if (payload.empty())
            return false;
        if (!payload.ends_with(".desktop"))
            return launch_uri(payload);

        GDesktopAppInfo* info = g_desktop_app_info_new(payload.c_str());
        if (!info) {
            debug::log(ERR, "No desktop entry '{}' to open", payload);
            return false;
        }
        GError* error = nullptr;
        GAppLaunchContext* context = launch_context();
        const bool ok = g_app_info_launch(G_APP_INFO(info), nullptr, context, &error);
        g_clear_object(&context);
        if (!ok) {
            debug::log(ERR, "Failed to launch {}: {}", payload, error ? error->message : "unknown");
            g_clear_error(&error);
        }
        g_object_unref(info);
        return ok;
    }

} // namespace tether
