#pragma once

#include "tether/bluetooth/messages.hpp"

#include <functional>
#include <gio/gio.h>
#include <memory>
#include <string>
#include <vector>

namespace tether::bluetooth {

    // One entry from MessageAccess1.ListMessages.
    //
    // Both ends are recorded: a message the phone sent names the user as its
    // sender, so only the recipient identifies the conversation it belongs to.
    struct MapListing {
        std::string handle;
        std::string subject;
        std::string sender_address;
        std::string sender_name;
        std::string recipient_address;
        std::string recipient_name;
        std::string timestamp;
        std::string type;
        std::string folder;
        bool read = false;
        bool sent = false;
    };

    // Converts a listing into a Message without a bMessage round trip.
    Message message_from_listing(const MapListing& listing);

    // Extracts the stable message id from an obexd object path. The path's
    // session number changes on every reconnect, so only the id can be used to
    // recognize a message we already have.
    std::string map_handle_from_path(const std::string& object_path);

    // How long each MAP operation may go unanswered.
    struct MapTimeouts {
        // obexd gives up on an unanswered transfer after 60 seconds. Outlasting it means the error is obexd's
        // own, with nothing left pending on the session.
        int call_ms = 65000;
        int push_call_ms = 15000;
        int push_seconds = 30;
        int get_seconds = 15;
    };

    struct MapSessionState;

    // Drives org.bluez.obex.MessageAccess1 for one open OBEX session.
    //
    // OBEX answers one request at a time, so operations run one at a time whichever thread they come from. A
    // request the phone never answers ends the session: a late answer would be taken for the next request's,
    // so every later operation fails at once without sending anything.
    class MapSession {
    public:
        // Called for each new or updated message.
        using MessageFn = std::function<void(const Message&)>;

        MapSession(GDBusConnection* session_bus, std::string session_path, MapTimeouts timeouts = {});
        ~MapSession();

        MapSession(const MapSession&) = delete;
        MapSession& operator=(const MapSession&) = delete;

        // Selects a MAP folder. SetFolder walks the hierarchy from the session
        // root, so this takes a path like "telecom/msg/inbox"
        bool set_folder(const std::string& folder, std::string& err);

        // Lists the current folder. `max` bounds the transfer
        std::vector<MapListing> list_messages(const std::string& folder, int max, std::string& err);

        // Fetches and parses the full bMessage for one handle
        bool fetch_bmessage(const std::string& message_path, BMessage& out, std::string& err);

        // Writes Message1.Read, which is reflected on the phone.
        bool set_read(const std::string& message_path, bool read, std::string& err);

        // Hands a built bMessage to the phone for delivery. `folder` is a MAP
        // path such as "telecom/msg/outbox".
        //
        // Success means the phone accepted the message, not that it was delivered.
        bool push_message(const std::string& folder, const std::string& bmessage, std::string& err);

        const std::string& path() const;

        // Whether the phone left a request unanswered.
        bool timed_out() const;
        // Refuses every later operation, for a session whose owner is dropping it.
        void close();
        bool usable() const;

    private:
        // False with err set once the session has ended.
        bool begin(std::string& err) const;
        // Moves the message out of a failed call, noting whether it went unanswered. Always false.
        bool fail(GError*& error, std::string& err);

        std::unique_ptr<MapSessionState> state_;
    };

    // The session object is gone, or its transport died under it.
    bool map_session_gone(const std::string& err);

    // Lists the inbox and the sent folder, remembering which of them this session's phone will serve.
    class MapFolders {
    public:
        // False with err set when the inbox could not be listed. The sent folder failing is not an error.
        bool list(MapSession& session, int max, std::vector<MapListing>& out, std::string& err);

    private:
        // Whether the phone answers a listing for a child of the message root.
        bool subfolders_ = true;
        bool sent_ = true;
    };

} // namespace tether::bluetooth
