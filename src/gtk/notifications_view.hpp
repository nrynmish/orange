#pragma once

#include <functional>
#include <gtk/gtk.h>
#include <nlohmann/json.hpp>

namespace tether::ui {

    // Mirrored iPhone notifications, delivered over ANCS.
    GtkWidget* notifications_view_new();

    bool notifications_view_handle_event(const nlohmann::json& event);

    // Tells the view that it came on screen, or left it.
    void notifications_view_set_visible(bool visible);

    // Hears how many notifications are unread whenever that may have changed.
    void notifications_view_on_unread(std::function<void(size_t)> on_unread);

    void notifications_view_focus_search();

    // Muted apps from bt_status, for the mute toggle's state.
    void notifications_view_set_muted(const nlohmann::json& muted_apps);

} // namespace tether::ui
