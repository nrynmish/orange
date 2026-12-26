// gjs -m test/shell_extension_client.js
// The extension's client against a stand-in daemon on a socket of its own.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import System from 'system';

import {DaemonClient} from '../gnome-shell-extension/client.js';

const directory = GLib.dir_make_tmp('orange-client-XXXXXX');
const path = GLib.build_filenamev([directory, 'tetherd.sock']);
const loop = new GLib.MainLoop(null, false);
let failures = 0;
function check(name, passed) {
    if (!passed) {
        failures++;
        print(`FAIL ${name}`);
    }
}
const sleep = ms => new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
    resolve();
    return GLib.SOURCE_REMOVE;
}));
async function until(condition, ms = 5000) {
    for (let waited = 0; waited < ms && !condition(); waited += 20)
        await sleep(20);
    return condition();
}

class StandIn {
    constructor() {
        this.requests = [];
        this.connections = [];
        this._service = new Gio.SocketService();
        this._service.add_address(Gio.UnixSocketAddress.new(path),
            Gio.SocketType.STREAM, Gio.SocketProtocol.DEFAULT, null);
        this._service.connect('incoming', (_service, connection) => {
            this.connections.push(connection);
            this._read(new Gio.DataInputStream({base_stream: connection.get_input_stream()}));
            return true;
        });
    }

    _read(input) {
        input.read_line_async(0, null, (stream, result) => {
            let line = null;
            try {
                [line] = stream.read_line_finish_utf8(result);
            } catch {
                // Closed.
            }
            if (line === null)
                return;
            this.requests.push(JSON.parse(line));
            this._read(stream);
        });
    }

    send(text) {
        this.connections.at(-1).get_output_stream().write_all(new TextEncoder().encode(text), null);
    }

    quit() {
        this._service.stop();
        this._service.close();
        for (const connection of this.connections)
            connection.close(null);
        GLib.unlink(path);
    }
}

async function run() {
    const messages = [];
    const states = [];
    const client = new DaemonClient(message => messages.push(message), up => states.push(up), path);
    client.start();
    await sleep(100);
    check('no daemon, no connection', !client.connected && states.length === 0);

    let daemon = new StandIn();
    check('connects once the socket appears', await until(() => client.connected, 3000));
    check('subscribes and asks for the list', await until(() => daemon.requests.length === 2));
    const [subscribe, history] = daemon.requests;
    check('to nothing that carries messages or the clipboard', subscribe?.command === 'subscribe' &&
        JSON.stringify(subscribe.events) === '["bt_notification_history_changed","bt_connection_changed"]');
    check('of bounded length', history?.command === 'bt_notification_history' && history.limit > 0);

    // Split in the middle of a character and of a line, and with what is not JSON in between.
    const bytes = new TextEncoder().encode('OK\n{"command":"a","text":"é"}\n{broken\n{"command":"b"}\n');
    const output = daemon.connections[0].get_output_stream();
    const cut = bytes.indexOf(0xc3) + 1;
    output.write_all(bytes.slice(0, cut), null);
    await sleep(50);
    output.write_all(bytes.slice(cut), null);
    await until(() => messages.length === 2);
    check('puts the stream together', JSON.stringify(messages) === '[{"command":"a","text":"é"},{"command":"b"}]');

    for (let i = 0; i < 50; i++)
        client.markRead(`id${i}`);
    check('sends in order', await until(() => daemon.requests.length === 52) &&
        daemon.requests.slice(2).every((request, i) => request.ids[0] === `id${i}`));

    daemon.quit();
    check('notices the daemon going', await until(() => states.at(-1) === false));
    client.markAllRead();
    daemon = new StandIn();
    check('comes back', await until(() => client.connected && daemon.requests.length === 2, 4000));
    check('sends nothing left over', daemon.requests.every(request => request.command !== 'bt_notification_mark_read'));

    const before = states.length;
    client.stop();
    await sleep(100);
    daemon.quit();
    await sleep(1500);
    check('stays stopped', !client.connected && states.length === before && client._retryId === 0);
}

run().catch(error => {
    failures++;
    print(`FAIL ${error}\n${error.stack}`);
}).finally(() => {
    GLib.unlink(path);
    GLib.rmdir(directory);
    print(failures ? `${failures} failed` : 'all passed');
    loop.quit();
});
loop.run();
System.exit(failures ? 1 : 0);
