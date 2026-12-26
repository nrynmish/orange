#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <gio/gio.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tether::testing {

    // obexd's own words for a request the phone never answered.
    inline constexpr const char* OBEX_TIMEOUT = "Timed out waiting for response";

    struct FakeText {
        std::string handle;
        std::string sender;
        std::string address;
        std::string subject;
        std::string timestamp;
    };

    // org.bluez.obex with MAP sessions, and optionally an org.bluez with one connected iPhone, on the session bus.
    class FakeMapObexd {
    public:
        static constexpr const char* PHONE = "00:11:22:33:44:55";

        struct Call {
            std::string session;
            std::string method;
            std::string folder;
            std::chrono::steady_clock::time_point at;
        };
        struct Answer {
            enum Kind { Ok, Error, Never } kind = Ok;
            std::string error = {};
            std::vector<FakeText> texts = {};
        };
        // Decides each call to a MAP session or to one of its messages. Runs on the bus thread.
        using Script = std::function<Answer(const Call&)>;

        explicit FakeMapObexd(Script script, bool with_bluez = false) : script_(std::move(script)) {
            std::promise<void> ready;
            auto started = ready.get_future();
            thread_ = std::thread([this, &ready, with_bluez] { serve(ready, with_bluez); });
            started.wait();
        }

        ~FakeMapObexd() {
            g_main_loop_quit(loop_);
            thread_.join();
            g_main_loop_unref(loop_);
        }

        std::vector<Call> calls() {
            std::lock_guard<std::mutex> lock(mutex_);
            return calls_;
        }

        // "session1 ListMessages inbox", in the order they arrived.
        std::vector<std::string> log() {
            std::vector<std::string> out;
            for (const auto& call : calls())
                out.push_back(call.session + " " + call.method + (call.folder.empty() ? "" : " " + call.folder));
            return out;
        }

        bool wait_for(const std::string& entry, std::chrono::seconds limit) {
            const auto deadline = std::chrono::steady_clock::now() + limit;
            std::unique_lock<std::mutex> lock(mutex_);
            return changed_.wait_until(lock, deadline, [&] {
                for (const auto& call : calls_)
                    if (call.session + " " + call.method + (call.folder.empty() ? "" : " " + call.folder) == entry)
                        return true;
                return false;
            });
        }

        // How far a message transfer that never finishes has come.
        std::atomic<uint64_t> transferred{0};

        static GDBusConnection* connect() {
            return g_dbus_connection_new_for_address_sync(
                g_getenv("DBUS_SESSION_BUS_ADDRESS"),
                static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                  G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
                nullptr,
                nullptr,
                nullptr);
        }

    private:
        static constexpr const char* ROOT = "/org/bluez/obex/client/";
        static constexpr const char* TRANSFER = "/org/bluez/obex/client/transfer";

        static void on_call(GDBusConnection*,
                            const gchar*,
                            const gchar* path,
                            const gchar*,
                            const gchar* method,
                            GVariant* args,
                            GDBusMethodInvocation* call,
                            gpointer self) {
            static_cast<FakeMapObexd*>(self)->handle(path, method, args, call);
        }

        static GVariant* on_get(GDBusConnection*,
                                const gchar*,
                                const gchar*,
                                const gchar*,
                                const gchar* property,
                                GError**,
                                gpointer self) {
            const std::string name = property;
            if (name == "Transferred")
                return g_variant_new_uint64(static_cast<FakeMapObexd*>(self)->transferred);
            return g_variant_new_string(name == "Status" ? "active" : PHONE);
        }

        void add(const std::string& path, const char* iface) {
            static const GDBusInterfaceVTable table = {on_call, on_get, nullptr, {nullptr}};
            g_dbus_connection_register_object(
                conn_, path.c_str(), g_dbus_node_info_lookup_interface(info_, iface), &table, this, nullptr, nullptr);
        }

        void handle(const std::string& path, const std::string& method, GVariant* args, GDBusMethodInvocation* call) {
            Call seen{.method = method, .at = std::chrono::steady_clock::now()};
            if (method == "GetManagedObjects") {
                g_dbus_method_invocation_return_value(call, phone());
                return;
            }
            if (method == "CreateSession") {
                GVariant* options = g_variant_get_child_value(args, 1);
                const gchar* target = "";
                g_variant_lookup(options, "Target", "&s", &target);
                const bool map = std::string(target) == "map";
                g_variant_unref(options);
                if (!map) {
                    g_dbus_method_invocation_return_dbus_error(call, "org.bluez.obex.Error.Failed", "Forbidden");
                    return;
                }
                seen.session = "session" + std::to_string(++sessions_);
                const std::string session = ROOT + seen.session;
                add(session, "org.bluez.obex.Session1");
                add(session, "org.bluez.obex.MessageAccess1");
                add(session + "/message1", "org.bluez.obex.Message1");
                add(session + "/message2", "org.bluez.obex.Message1");
                note(seen);
                g_dbus_method_invocation_return_value(call, g_variant_new("(o)", session.c_str()));
                return;
            }
            if (method == "RemoveSession" || method == "Cancel") {
                if (method == "RemoveSession") {
                    const gchar* removed = "";
                    g_variant_get(args, "(&o)", &removed);
                    seen.session = std::string(removed).substr(std::string(ROOT).size());
                }
                note(seen);
                g_dbus_method_invocation_return_value(call, nullptr);
                return;
            }

            seen.session = path.substr(std::string(ROOT).size());
            seen.session = seen.session.substr(0, seen.session.find('/'));
            if (method == "ListMessages" || method == "SetFolder") {
                GVariant* folder = g_variant_get_child_value(args, 0);
                seen.folder = g_variant_get_string(folder, nullptr);
                g_variant_unref(folder);
            }
            note(seen);
            const Answer answer = script_(seen);
            if (answer.kind == Answer::Never) {
                unanswered_.push_back(call);
            } else if (answer.kind == Answer::Error) {
                g_dbus_method_invocation_return_dbus_error(call, "org.bluez.obex.Error.Failed", answer.error.c_str());
            } else if (method == "ListMessages") {
                g_dbus_method_invocation_return_value(call, listing(path, answer.texts));
            } else if (method == "Get") {
                g_dbus_method_invocation_return_value(call, g_variant_new("(oa{sv})", TRANSFER, nullptr));
            } else {
                g_dbus_method_invocation_return_value(call, nullptr);
            }
        }

        void note(const Call& call) {
            std::lock_guard<std::mutex> lock(mutex_);
            calls_.push_back(call);
            changed_.notify_all();
        }

        static GVariant* listing(const std::string& session, const std::vector<FakeText>& texts) {
            GVariantBuilder all;
            g_variant_builder_init(&all, G_VARIANT_TYPE("a{oa{sv}}"));
            for (const auto& text : texts) {
                GVariantBuilder one;
                g_variant_builder_init(&one, G_VARIANT_TYPE("a{sv}"));
                g_variant_builder_add(&one, "{sv}", "Subject", g_variant_new_string(text.subject.c_str()));
                g_variant_builder_add(&one, "{sv}", "Sender", g_variant_new_string(text.sender.c_str()));
                g_variant_builder_add(&one, "{sv}", "SenderAddress", g_variant_new_string(text.address.c_str()));
                g_variant_builder_add(&one, "{sv}", "Timestamp", g_variant_new_string(text.timestamp.c_str()));
                g_variant_builder_add(&all, "{oa{sv}}", (session + "/" + text.handle).c_str(), &one);
            }
            return g_variant_new("(a{oa{sv}})", &all);
        }

        // One paired iPhone with its BR/EDR link up, on a BlueZ without the bearer interfaces.
        static GVariant* phone() {
            GVariant* objects = g_variant_new_parsed(
                "({objectpath '/org/bluez/hci0': {'org.bluez.Adapter1': {'Address': <'AA:BB:CC:DD:EE:FF'>, "
                "'Powered': <true>}}, objectpath '/org/bluez/hci0/dev_00_11_22_33_44_55': {'org.bluez.Device1': "
                "{'Address': <'00:11:22:33:44:55'>, 'Name': <'iPhone'>, 'Icon': <'phone'>, 'Paired': <true>, "
                "'Bonded': <true>, 'Trusted': <true>, 'Connected': <true>, 'ServicesResolved': <true>, "
                "'Adapter': <objectpath '/org/bluez/hci0'>}}},)");
            return objects;
        }

        void own(const char* name) {
            GVariant* owned = g_dbus_connection_call_sync(conn_,
                                                          "org.freedesktop.DBus",
                                                          "/org/freedesktop/DBus",
                                                          "org.freedesktop.DBus",
                                                          "RequestName",
                                                          g_variant_new("(su)", name, 0),
                                                          nullptr,
                                                          G_DBUS_CALL_FLAGS_NONE,
                                                          -1,
                                                          nullptr,
                                                          nullptr);
            if (owned)
                g_variant_unref(owned);
        }

        void serve(std::promise<void>& ready, bool with_bluez) {
            GMainContext* context = g_main_context_new();
            g_main_context_push_thread_default(context);
            loop_ = g_main_loop_new(context, FALSE);
            conn_ = connect();
            info_ = g_dbus_node_info_new_for_xml(
                "<node>"
                "<interface name='org.freedesktop.DBus.ObjectManager'><method name='GetManagedObjects'>"
                "<arg type='a{oa{sa{sv}}}' direction='out'/></method></interface>"
                "<interface name='org.bluez.obex.Client1'>"
                "<method name='CreateSession'><arg type='s' direction='in'/><arg type='a{sv}' direction='in'/>"
                "<arg type='o' direction='out'/></method>"
                "<method name='RemoveSession'><arg type='o' direction='in'/></method></interface>"
                "<interface name='org.bluez.obex.Session1'><property name='Destination' type='s' access='read'/>"
                "</interface>"
                "<interface name='org.bluez.obex.MessageAccess1'>"
                "<method name='SetFolder'><arg type='s' direction='in'/></method>"
                "<method name='ListMessages'><arg type='s' direction='in'/><arg type='a{sv}' direction='in'/>"
                "<arg type='a{oa{sv}}' direction='out'/></method></interface>"
                "<interface name='org.bluez.obex.Message1'>"
                "<method name='Get'><arg type='s' direction='in'/><arg type='b' direction='in'/>"
                "<arg type='o' direction='out'/><arg type='a{sv}' direction='out'/></method></interface>"
                "<interface name='org.bluez.obex.Transfer1'><method name='Cancel'/>"
                "<property name='Status' type='s' access='read'/>"
                "<property name='Transferred' type='t' access='read'/></interface>"
                "</node>",
                nullptr);
            add("/org/bluez/obex", "org.bluez.obex.Client1");
            add(TRANSFER, "org.bluez.obex.Transfer1");
            own("org.bluez.obex");
            if (with_bluez) {
                add("/", "org.freedesktop.DBus.ObjectManager");
                own("org.bluez");
            }
            ready.set_value();
            g_main_loop_run(loop_);

            for (auto* call : unanswered_)
                g_dbus_method_invocation_return_dbus_error(call, "org.bluez.obex.Error.Failed", "gone");
            g_dbus_connection_close_sync(conn_, nullptr, nullptr);
            g_object_unref(conn_);
            g_dbus_node_info_unref(info_);
            g_main_context_pop_thread_default(context);
            g_main_context_unref(context);
        }

        Script script_;
        std::mutex mutex_;
        std::condition_variable changed_;
        std::vector<Call> calls_;
        std::vector<GDBusMethodInvocation*> unanswered_;
        int sessions_ = 0;
        GDBusConnection* conn_ = nullptr;
        GDBusNodeInfo* info_ = nullptr;
        GMainLoop* loop_ = nullptr;
        std::thread thread_;
    };

} // namespace tether::testing
