#pragma once

#include <string>

namespace tether {

    // Whether this process can see the host's installed applications. A flatpak sandbox cannot.
    bool sandboxed();

    // How to open the Linux counterpart of an iPhone app.
    struct AppLauncher {
        // "scheme://" URI, a "<id>.desktop" entry, or empty when there is none.
        std::string payload;
        std::string name;
    };

    AppLauncher resolve_launcher(const std::string& app_id);

    // Opens a payload from resolve_launcher().
    bool launch_app(const std::string& payload);

    bool launch_uri(const std::string& uri);

} // namespace tether
