// The daemon's Unix socket, the one its own windows use. It lives in the user's private runtime directory, so nobody
// else on the machine can reach what goes over it; nothing here is put on D-Bus or written to the journal.

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import {Backoff, FETCH_LIMIT} from './model.js';

const EVENTS = ['bt_notification_history_changed', 'bt_connection_changed'];

export function socketPath() {
    return GLib.build_filenamev([GLib.get_user_runtime_dir(), 'tether', 'tetherd.sock']);
}

export class DaemonClient {
    // onMessage(object) for each message, onConnected(bool) when the daemon comes or goes.
    constructor(onMessage, onConnected, path = socketPath()) {
        this._onMessage = onMessage;
        this._onConnected = onConnected;
        this._path = path;
        this._backoff = new Backoff();
        this._decoder = new TextDecoder();
        this._retryId = 0;
        this._connection = null;
        this._cancellable = null;
        this._watch = null;
    }

    start() {
        this._stopped = false;
        this._watchSocket();
        this._connect();
    }

    stop() {
        this._stopped = true;
        this._clearRetry();
        this._watch?.cancel();
        this._watch = null;
        this._close();
    }

    get connected() {
        return this._connection !== null;
    }

    fetch() {
        this._send({command: 'bt_notification_history', limit: FETCH_LIMIT});
    }

    markRead(id) {
        this._send({command: 'bt_notification_mark_read', ids: [id]});
    }

    markAllRead() {
        this._send({command: 'bt_notification_mark_read', all: true});
    }

    // A daemon that starts creates its socket, so there is no need to keep knocking for that.
    _watchSocket() {
        const directory = GLib.path_get_dirname(this._path);
        try {
            this._watch = Gio.File.new_for_path(directory).monitor_directory(Gio.FileMonitorFlags.NONE, null);
        } catch {
            return;
        }
        this._watch.connect('changed', (_monitor, file, _other, event) => {
            if (event !== Gio.FileMonitorEvent.CREATED || file.get_path() !== this._path || this.connected)
                return;
            this._backoff.reset();
            this._scheduleRetry();
        });
    }

    async _connect() {
        this._clearRetry();
        this._close();
        const cancellable = new Gio.Cancellable();
        this._cancellable = cancellable;
        let connection = null;
        try {
            connection = await new Promise((resolve, reject) => {
                new Gio.SocketClient().connect_async(
                    Gio.UnixSocketAddress.new(this._path), cancellable, (client, result) => {
                        try {
                            resolve(client.connect_finish(result));
                        } catch (error) {
                            reject(error);
                        }
                    });
            });
            // The directory is private already. This also refuses a socket someone else managed to put there.
            if (connection.get_socket().get_credentials().get_unix_user() !== new Gio.Credentials().get_unix_user())
                throw new Error('the socket belongs to another user');
        } catch {
            connection?.close(null);
            if (this._cancellable === cancellable)
                this._scheduleRetry();
            return;
        }
        if (this._cancellable !== cancellable) {
            connection.close(null);
            return;
        }

        this._connection = connection;
        this._queue = [];
        this._writing = false;
        this._input = new Gio.DataInputStream({base_stream: connection.get_input_stream()});
        this._input.set_newline_type(Gio.DataStreamNewlineType.LF);
        this._readNext(cancellable);
        this._send({command: 'subscribe', events: EVENTS});
        this.fetch();
        this._onConnected(true);
    }

    _readNext(cancellable) {
        this._input.read_line_async(GLib.PRIORITY_DEFAULT, cancellable, (stream, result) => {
            let line = null;
            try {
                [line] = stream.read_line_finish(result);
            } catch {
                // Cancelled or hung up on, told apart below.
            }
            if (this._cancellable !== cancellable)
                return;
            if (line === null) {
                this._lost();
                return;
            }
            this._receive(this._decoder.decode(line));
            if (this._cancellable === cancellable)
                this._readNext(cancellable);
        });
    }

    _receive(line) {
        // "OK" is how the daemon acknowledges what has no other answer.
        if (!line.startsWith('{'))
            return;
        let message;
        try {
            message = JSON.parse(line);
        } catch {
            return;
        }
        // It answers, so the next loss starts from a short wait.
        this._backoff.reset();
        this._onMessage(message);
    }

    _send(message) {
        if (!this._connection)
            return;
        this._queue.push(`${JSON.stringify(message)}\n`);
        this._flush();
    }

    _flush() {
        if (this._writing || this._queue.length === 0)
            return;
        this._writing = true;
        const cancellable = this._cancellable;
        const bytes = new TextEncoder().encode(this._queue.shift());
        this._connection.get_output_stream().write_all_async(
            bytes, GLib.PRIORITY_DEFAULT, cancellable, (stream, result) => {
                let written = false;
                try {
                    [written] = stream.write_all_finish(result);
                } catch {
                    // The read side notices a lost connection as well, and only one of them may act on it.
                }
                if (this._cancellable !== cancellable)
                    return;
                this._writing = false;
                if (written)
                    this._flush();
                else
                    this._lost();
            });
    }

    _lost() {
        this._close();
        this._onConnected(false);
        this._scheduleRetry();
    }

    _close() {
        this._cancellable?.cancel();
        this._cancellable = null;
        this._connection?.close_async(GLib.PRIORITY_DEFAULT, null, null);
        this._connection = null;
        this._input = null;
        this._queue = [];
    }

    _scheduleRetry() {
        if (this._stopped)
            return;
        this._clearRetry();
        this._retryId = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, this._backoff.next(), () => {
            this._retryId = 0;
            this._connect();
            return GLib.SOURCE_REMOVE;
        });
    }

    _clearRetry() {
        if (this._retryId) {
            GLib.source_remove(this._retryId);
            this._retryId = 0;
        }
    }
}
