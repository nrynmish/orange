#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <gio/gio.h>
#include <gtest/gtest.h>
#include <map>
#include <mutex>
#include <string>
#include <tether/bluetooth/ancs/client.hpp>
#include <tether/bluetooth/monitor.hpp>
#include <tether/paths.hpp>
#include <tether/secret_store.hpp>
#include <thread>
#include <vector>

// The real ANCS client against a stand-in BlueZ on a private bus, driven on a made-up clock. Its own process, because
// GIO connects to the system bus once.
using namespace tether::bluetooth;
using namespace std::chrono_literals;

namespace {

    constexpr const char* DEVICE = "/org/bluez/hci0/dev_00_11_22_33_44_55";
    const std::string SOURCE = std::string(DEVICE) + "/service001d/char001e";
    const std::string CONTROL = std::string(DEVICE) + "/service001d/char0021";
    const std::string DATA = std::string(DEVICE) + "/service001d/char0023";
    const std::string MAKER = std::string(DEVICE) + "/service000a/char000b";

    void put16(std::vector<uint8_t>& out, size_t value) {
        out.push_back(static_cast<uint8_t>(value & 0xff));
        out.push_back(static_cast<uint8_t>(value >> 8));
    }

    // org.bluez with one bonded iPhone whose GATT tree stays cached when the link goes, as BlueZ 5.72 keeps it, and an
    // org.freedesktop.login1 that only sends signals.
    class FakeBluez {
    public:
        // Whether a request to the phone gets there.
        std::atomic<bool> link{true};
        // Whether the tree holds a characteristic any peer may read.
        std::atomic<bool> readable{true};

        FakeBluez() {
            std::promise<void> ready;
            auto started = ready.get_future();
            thread_ = std::thread([this, &ready] { serve(ready); });
            started.wait();
        }

        ~FakeBluez() {
            g_main_loop_quit(loop_);
            thread_.join();
            g_main_loop_unref(loop_);
        }

        int count(const std::string& method) {
            std::lock_guard<std::mutex> lock(mutex_);
            return calls_[method];
        }

        void notify(const std::string& path, const std::vector<uint8_t>& value) {
            GVariantBuilder changed;
            g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(&changed,
                                  "{sv}",
                                  "Value",
                                  g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, value.data(), value.size(), 1));
            emit(path,
                 "org.freedesktop.DBus.Properties",
                 "PropertiesChanged",
                 g_variant_new("(sa{sv}as)", "org.bluez.GattCharacteristic1", &changed, nullptr));
        }

        void sleep_signal(bool going_down) {
            emit("/org/freedesktop/login1",
                 "org.freedesktop.login1.Manager",
                 "PrepareForSleep",
                 g_variant_new("(b)", going_down));
        }

    private:
        void emit(const std::string& path, const char* iface, const char* name, GVariant* args) {
            g_dbus_connection_emit_signal(conn_, nullptr, path.c_str(), iface, name, args, nullptr);
            g_dbus_connection_flush_sync(conn_, nullptr, nullptr);
        }

        static void on_call(GDBusConnection*,
                            const gchar*,
                            const gchar* path,
                            const gchar*,
                            const gchar* method,
                            GVariant* args,
                            GDBusMethodInvocation* call,
                            gpointer self) {
            static_cast<FakeBluez*>(self)->handle(path, method, args, call);
        }

        static GVariant* on_get(GDBusConnection*,
                                const gchar*,
                                const gchar* path,
                                const gchar*,
                                const gchar* property,
                                GError**,
                                gpointer self) {
            if (std::string(property) == "Notifying")
                return g_variant_new_boolean(static_cast<FakeBluez*>(self)->notifying(path));
            return g_variant_new_string("");
        }

        bool notifying(const std::string& path) {
            std::lock_guard<std::mutex> lock(mutex_);
            // BlueZ takes a StartNotify with no link, and clears it again.
            return link && notifying_[path];
        }

        void handle(const std::string& path, const std::string& method, GVariant* args, GDBusMethodInvocation* call) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++calls_[method];
                if (method == "StartNotify" || method == "StopNotify")
                    notifying_[path] = method == "StartNotify";
            }
            if (method == "GetManagedObjects") {
                g_dbus_method_invocation_return_value(call, objects());
                return;
            }
            if ((method == "ReadValue" || method == "WriteValue") && !link) {
                g_dbus_method_invocation_return_dbus_error(call, "org.bluez.Error.Failed", "Not connected");
                return;
            }
            if (method == "ReadValue") {
                g_dbus_method_invocation_return_value(
                    call, g_variant_new("(@ay)", g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, "Apple", 5, 1)));
                return;
            }
            g_dbus_method_invocation_return_value(call, nullptr);
            if (method == "WriteValue" && path == CONTROL)
                answer(args);
        }

        // The phone's side of the control point.
        void answer(GVariant* args) {
            GVariant* value = g_variant_get_child_value(args, 0);
            gsize length = 0;
            const auto* bytes = static_cast<const uint8_t*>(g_variant_get_fixed_array(value, &length, 1));
            std::vector<uint8_t> request(bytes, bytes + length);
            g_variant_unref(value);

            std::vector<uint8_t> reply;
            const auto attribute = [&reply](uint8_t id, const std::string& text) {
                reply.push_back(id);
                put16(reply, text.size());
                reply.insert(reply.end(), text.begin(), text.end());
            };
            if (request.at(0) == 1) {
                // GetAppAttributes: the bundle id and its terminator come back first.
                const auto end = std::find(request.begin() + 1, request.end(), 0);
                reply.assign(request.begin(), end + 1);
                attribute(0, "Chat");
            } else if (request.at(0) == 0) {
                reply.assign(request.begin(), request.begin() + 5);
                for (size_t i = 5; i < request.size(); ++i) {
                    const uint8_t id = request[i];
                    attribute(id, id == 0 ? "com.example.chat" : id == 5 ? "20261226T060000" : "text");
                    if (id >= 1 && id <= 3)
                        i += 2; // the length asked for
                }
            } else {
                return;
            }
            notify(DATA, reply);
        }

        GVariant* objects() {
            GVariantBuilder all;
            g_variant_builder_init(&all, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
            const auto add_object = [&all](const std::string& path, const char* interfaces) {
                g_variant_builder_add(&all, "{o@a{sa{sv}}}", path.c_str(), g_variant_new_parsed(interfaces));
            };
            add_object("/org/bluez/hci0",
                       "{'org.bluez.Adapter1': {'Address': <'AA:BB:CC:DD:EE:FF'>, 'Powered': <true>}}");
            // With the bearer API, so the test never asks this machine's kernel about hci0.
            add_object(
                DEVICE,
                "{'org.bluez.Device1': {'Address': <'00:11:22:33:44:55'>, 'Name': <'iPhone'>, 'Icon': <'phone'>, "
                "'Paired': <true>, 'Bonded': <true>, 'Connected': <true>, 'ServicesResolved': <true>, "
                "'Adapter': <objectpath '/org/bluez/hci0'>}, "
                "'org.bluez.Bearer.LE1': {'Paired': <true>, 'Bonded': <true>, 'Connected': <false>}, "
                "'org.bluez.Bearer.BREDR1': {'Paired': <true>, 'Bonded': <true>, 'Connected': <true>}}");
            add_object(SOURCE, "{'org.bluez.GattCharacteristic1': {'UUID': <'9fbf120d-6301-42d9-8c58-25e699a21dbd'>}}");
            add_object(CONTROL,
                       "{'org.bluez.GattCharacteristic1': {'UUID': <'69d1d8f3-45e1-49a8-9821-9bbdfdaad9d9'>}}");
            add_object(DATA, "{'org.bluez.GattCharacteristic1': {'UUID': <'22eac6e9-24d6-4bb5-be44-b36ace7c7bfb'>}}");
            if (readable)
                add_object(MAKER,
                           "{'org.bluez.GattCharacteristic1': {'UUID': <'00002a29-0000-1000-8000-00805f9b34fb'>}}");
            return g_variant_new("(a{oa{sa{sv}}})", &all);
        }

        void own(const char* name) {
            if (GVariant* owned = g_dbus_connection_call_sync(conn_,
                                                              "org.freedesktop.DBus",
                                                              "/org/freedesktop/DBus",
                                                              "org.freedesktop.DBus",
                                                              "RequestName",
                                                              g_variant_new("(su)", name, 0),
                                                              nullptr,
                                                              G_DBUS_CALL_FLAGS_NONE,
                                                              -1,
                                                              nullptr,
                                                              nullptr))
                g_variant_unref(owned);
        }

        void add(const std::string& path, const char* iface) {
            static const GDBusInterfaceVTable table = {on_call, on_get, nullptr, {nullptr}};
            g_dbus_connection_register_object(
                conn_, path.c_str(), g_dbus_node_info_lookup_interface(info_, iface), &table, this, nullptr, nullptr);
        }

        void serve(std::promise<void>& ready) {
            GMainContext* context = g_main_context_new();
            g_main_context_push_thread_default(context);
            loop_ = g_main_loop_new(context, FALSE);
            conn_ = g_dbus_connection_new_for_address_sync(
                g_getenv("DBUS_SESSION_BUS_ADDRESS"),
                static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                  G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
                nullptr,
                nullptr,
                nullptr);
            info_ = g_dbus_node_info_new_for_xml(
                "<node><interface name='org.freedesktop.DBus.ObjectManager'><method name='GetManagedObjects'>"
                "<arg type='a{oa{sa{sv}}}' direction='out'/></method></interface>"
                "<interface name='org.bluez.GattCharacteristic1'>"
                "<method name='ReadValue'><arg type='a{sv}' direction='in'/><arg type='ay' direction='out'/></method>"
                "<method name='WriteValue'><arg type='ay' direction='in'/><arg type='a{sv}' direction='in'/></method>"
                "<method name='StartNotify'/><method name='StopNotify'/>"
                "<property name='Notifying' type='b' access='read'/></interface></node>",
                nullptr);
            add("/", "org.freedesktop.DBus.ObjectManager");
            for (const auto& path : {SOURCE, CONTROL, DATA, MAKER})
                add(path, "org.bluez.GattCharacteristic1");
            own("org.bluez");
            own("org.freedesktop.login1");
            ready.set_value();
            g_main_loop_run(loop_);
            g_dbus_connection_close_sync(conn_, nullptr, nullptr);
            g_object_unref(conn_);
            g_dbus_node_info_unref(info_);
            g_main_context_pop_thread_default(context);
            g_main_context_unref(context);
        }

        std::mutex mutex_;
        std::map<std::string, int> calls_;
        std::map<std::string, bool> notifying_;
        GDBusConnection* conn_ = nullptr;
        GDBusNodeInfo* info_ = nullptr;
        GMainLoop* loop_ = nullptr;
        std::thread thread_;
    };

    class AncsRecovery : public ::testing::Test {
    protected:
        void SetUp() override {
            if (!g_getenv("DBUS_SESSION_BUS_ADDRESS"))
                GTEST_SKIP() << "dbus-daemon is not installed";
            bluez = std::make_unique<FakeBluez>();
        }

        void TearDown() override {
            client.reset();
            if (monitor)
                monitor->stop();
        }

        void start() {
            monitor = std::make_unique<BluezMonitor>();
            monitor->set_hooks({}, [this] { ++resumes; });
            ASSERT_TRUE(monitor->start());
            client = std::make_unique<ancs::AncsClient>(
                *monitor,
                [this](const ancs::Notification& shown) { titles.push_back(shown.title); },
                [](uint32_t) {},
                [](bool, const std::string&) {});
            client->set_content_enabled(true);
            client->set_inbox_wake([this] {
                std::lock_guard<std::mutex> lock(mutex);
                arrived = true;
                wake.notify_all();
            });
            client->set_device(DEVICE);
        }

        // Ticks through that many seconds, one tick each, giving an answer from the phone the time to arrive.
        void pass(int seconds) {
            for (const int64_t end = now + seconds; now < end; ++now) {
                client->tick(now);
                for (int i = 0; i < 8 && client->busy(); ++i) {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait_for(lock, 200ms, [this] { return arrived; });
                    arrived = false;
                    lock.unlock();
                    client->pump(now);
                }
            }
        }

        std::unique_ptr<FakeBluez> bluez;
        std::unique_ptr<BluezMonitor> monitor;
        std::unique_ptr<ancs::AncsClient> client;
        std::vector<std::string> titles;
        std::atomic<int> resumes{0};
        int64_t now = 1000;
        std::mutex mutex;
        std::condition_variable wake;
        bool arrived = false;
    };

} // namespace

// BlueZ 5.72 keeps the characteristics of a phone whose LE link is gone and accepts StartNotify on them.
TEST_F(AncsRecovery, NeverSubscribesWhileTheLinkIsDown) {
    bluez->link = false;
    start();
    pass(600);
    EXPECT_FALSE(client->subscribed());
    EXPECT_EQ(bluez->count("StartNotify"), 0);
    EXPECT_EQ(bluez->count("WriteValue"), 0);
    // 5, 10, 20, 40, then once a minute.
    EXPECT_GE(bluez->count("ReadValue"), 10);
    EXPECT_LE(bluez->count("ReadValue"), 14);
}

// With nothing to read, a dead link shows only once the phone is written to.
TEST_F(AncsRecovery, BacksOffWhenOnlyAWriteShowsTheLinkIsDown) {
    bluez->link = false;
    bluez->readable = false;
    start();
    pass(600);
    EXPECT_FALSE(client->ready());
    EXPECT_GE(bluez->count("StartNotify"), 2);
    EXPECT_LE(bluez->count("StartNotify"), 2 * 14) << "two characteristics, at most 14 rounds";
}

TEST_F(AncsRecovery, ALinkComingUpIsUsedAtOnceAndDeliversNotifications) {
    bluez->link = false;
    start();
    pass(300);
    ASSERT_FALSE(client->subscribed());

    bluez->link = true;
    client->link_changed();
    pass(2);
    ASSERT_TRUE(client->ready()) << "waited out the backoff though the link came up";

    // A new one, not from the replay a session opens with.
    std::this_thread::sleep_for(50ms);
    bluez->notify(SOURCE, {0, 0, 4, 1, 7, 0, 0, 0});
    std::this_thread::sleep_for(100ms);
    pass(4);
    ASSERT_EQ(titles.size(), 1u);
    EXPECT_EQ(titles[0], "text");
}

// Nothing reports the change here: the backoff alone has to find it, and soon enough.
TEST_F(AncsRecovery, ALinkNobodyReportedIsFoundWithinTheCeiling) {
    bluez->link = false;
    start();
    pass(300);
    bluez->link = true;
    pass(ancs::ANCS_RETRY_MAX_SECONDS + 1);
    EXPECT_TRUE(client->ready());
}

TEST_F(AncsRecovery, ALostSessionIsNoticedAndPickedUpAgain) {
    start();
    pass(3);
    ASSERT_TRUE(client->ready());
    const int before = bluez->count("StartNotify");

    bluez->link = false;
    pass(ancs::ANCS_VERIFY_SECONDS + 5);
    EXPECT_FALSE(client->subscribed());
    EXPECT_EQ(bluez->count("StartNotify"), before) << "subscribed again over a link that is gone";

    bluez->link = true;
    client->link_changed();
    pass(2);
    EXPECT_TRUE(client->ready());
}

TEST_F(AncsRecovery, TheMonitorReportsTheEndOfSuspendOnly) {
    start();
    bluez->sleep_signal(true);
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(resumes, 0);
    bluez->sleep_signal(false);
    for (int i = 0; i < 100 && resumes == 0; ++i)
        std::this_thread::sleep_for(20ms);
    EXPECT_EQ(resumes, 1);
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    gchar* root = g_dir_make_tmp("tether-ancs-XXXXXX", nullptr);
    for (const char* name : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"})
        g_setenv(name, root, TRUE);
    tether::secret::set_retention(tether::Retention::None);

    GTestDBus* bus = nullptr;
    g_unsetenv("DBUS_SESSION_BUS_ADDRESS");
    if (gchar* daemon = g_find_program_in_path("dbus-daemon")) {
        g_free(daemon);
        bus = g_test_dbus_new(G_TEST_DBUS_NONE);
        g_test_dbus_up(bus);
        // The real adapter must be out of reach.
        g_setenv("DBUS_SYSTEM_BUS_ADDRESS", g_getenv("DBUS_SESSION_BUS_ADDRESS"), TRUE);
        g_setenv("PATH", root, TRUE);
    }

    const int result = RUN_ALL_TESTS();
    if (bus) {
        g_test_dbus_stop(bus);
        g_object_unref(bus);
    }
    std::filesystem::remove_all(root);
    g_free(root);
    return result;
}
