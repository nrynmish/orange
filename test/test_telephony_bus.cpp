#include <gio/gio.h>
#include <gtest/gtest.h>
#include <tether/bluetooth/telephony.hpp>

using namespace tether::bluetooth;

namespace {

    guint32 bus_name(GDBusConnection* conn, const char* method, GVariant* args) {
        guint32 result = 0;
        GVariant* reply = g_dbus_connection_call_sync(conn,
                                                      "org.freedesktop.DBus",
                                                      "/org/freedesktop/DBus",
                                                      "org.freedesktop.DBus",
                                                      method,
                                                      args,
                                                      G_VARIANT_TYPE("(u)"),
                                                      G_DBUS_CALL_FLAGS_NONE,
                                                      -1,
                                                      nullptr,
                                                      nullptr);
        if (reply) {
            g_variant_get(reply, "(u)", &result);
            g_variant_unref(reply);
        }
        return result;
    }

} // namespace

// PipeWire registers the service with or without a phone, so its name on the bus is the whole answer.
TEST(PipewireCallInterface, FollowsTheServiceOnTheBus) {
    const char* name = "org.pipewire.Telephony";
    GDBusConnection* conn = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!conn)
        GTEST_SKIP() << "no session bus";

    EXPECT_EQ(make_pipewire_source("02:00:00:00:00:01")->call_interface(), CallInterface::Unsupported);
    ASSERT_EQ(bus_name(conn, "RequestName", g_variant_new("(su)", name, 4u)), 1u);
    EXPECT_EQ(make_pipewire_source("02:00:00:00:00:01")->call_interface(), CallInterface::Available);
    bus_name(conn, "ReleaseName", g_variant_new("(s)", name));
    EXPECT_EQ(make_pipewire_source("02:00:00:00:00:01")->call_interface(), CallInterface::Unsupported);
    g_object_unref(conn);
}
