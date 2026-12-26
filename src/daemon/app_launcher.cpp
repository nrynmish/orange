#include "app_launcher.hpp"

#include <filesystem>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <tether/bluetooth/ancs/notifications.hpp>
#include <tether/log.hpp>

namespace tether {

    bool sandboxed() {
        static const bool yes = std::filesystem::exists("/.flatpak-info");
        return yes;
    }

    bool launch_uri(const std::string& uri) {
        GError* error = nullptr;
        gboolean ok = g_app_info_launch_default_for_uri(uri.c_str(), nullptr, &error);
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
        const bool ok = g_app_info_launch(G_APP_INFO(info), nullptr, nullptr, &error);
        if (!ok) {
            debug::log(ERR, "Failed to launch {}: {}", payload, error ? error->message : "unknown");
            g_clear_error(&error);
        }
        g_object_unref(info);
        return ok;
    }

} // namespace tether
