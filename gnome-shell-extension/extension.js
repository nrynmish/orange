import Atk from 'gi://Atk';
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import Pango from 'gi://Pango';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';

import {DaemonClient} from './client.js';
import {NotificationModel, PREVIEW_LIMIT, describeUnread, formatAge} from './model.js';

const OPEN_DELAY_MS = 200;
// Long enough to cross the gap between the icon and the preview.
const CLOSE_DELAY_MS = 350;
const COPIED_SHOWN_MS = 1500;
// Between the preview and the side of the screen.
const EDGE_GAP = 8;

// Starts, or raises, the Notifications Centre. tether-gtk keeps to one window by itself.
function openCentre(extension) {
    let command = null;
    try {
        // Left by the installer for a build that is not on the PATH.
        const [, bytes] = extension.dir.get_child('launcher.json').load_contents(null);
        const path = JSON.parse(new TextDecoder().decode(bytes)).tether_gtk;
        if (typeof path === 'string' && GLib.file_test(path, GLib.FileTest.IS_EXECUTABLE))
            command = path;
    } catch {
        // Nothing left there: an installed tether-gtk is found by name.
    }
    command ??= GLib.find_program_in_path('tether-gtk');
    if (!command) {
        Main.notifyError('ORANGE', 'tether-gtk is not installed, so the Notifications Centre cannot be opened.');
        return;
    }
    try {
        const app = Gio.AppInfo.create_from_commandline(
            `${GLib.shell_quote(command)} --notifications`, 'ORANGE',
            Gio.AppInfoCreateFlags.SUPPORTS_STARTUP_NOTIFICATION);
        app.launch([], global.create_app_launch_context(global.get_current_time(), -1));
    } catch (error) {
        Main.notifyError('ORANGE', `The Notifications Centre could not be opened: ${error.message}`);
    }
}

const PreviewRow = GObject.registerClass({
    Signals: {'chosen': {}, 'copied': {}, 'settled': {}},
}, class PreviewRow extends St.Button {
    _init(item, now) {
        super._init({
            style_class: 'orange-row',
            can_focus: true,
            x_expand: true,
            accessible_name: `${item.app}: ${item.title}`,
        });
        this.connect('clicked', () => this.emit('chosen'));

        const content = new St.BoxLayout({vertical: true, x_expand: true});
        const head = new St.BoxLayout({x_expand: true});
        head.add_child(this._label(item.app, 'orange-row-app', true));
        head.add_child(this._label(formatAge(item.timestamp, now), 'orange-row-age', false));
        content.add_child(head);

        const title = this._label(item.title, 'orange-row-title', true);
        if (!item.read)
            title.add_style_class_name('orange-unread');
        content.add_child(title);
        if (item.body)
            content.add_child(this._label(item.body, 'orange-row-body', true));

        if (item.code) {
            this.copyButton = new St.Button({
                style_class: 'orange-copy',
                label: `Copy code ${item.code}`,
                can_focus: true,
                x_align: Clutter.ActorAlign.START,
            });
            this.copyButton.connect('clicked', () => this._copy(item.code));
            content.add_child(this.copyButton);
        }
        this.set_child(content);
        this.connect('destroy', () => this._forgetTimer());
    }

    _label(text, styleClass, expand) {
        // `text`, never markup: what it says comes from the phone.
        const label = new St.Label({
            text,
            style_class: styleClass,
            x_expand: expand,
            y_align: Clutter.ActorAlign.CENTER,
        });
        label.clutter_text.ellipsize = Pango.EllipsizeMode.END;
        return label;
    }

    _copy(code) {
        St.Clipboard.get_default().set_text(St.ClipboardType.CLIPBOARD, code);
        const label = this.copyButton.label;
        this.copyButton.label = 'Copied';
        this._forgetTimer();
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, COPIED_SHOWN_MS, () => {
            this._timer = 0;
            this.copyButton.label = label;
            this.emit('settled');
            return GLib.SOURCE_REMOVE;
        });
        this.emit('copied');
    }

    // Whether "Copied" is still to be read.
    get busy() {
        return Boolean(this._timer);
    }

    _forgetTimer() {
        if (this._timer)
            GLib.source_remove(this._timer);
        this._timer = 0;
    }
});

const Preview = GObject.registerClass({
    Signals: {
        'open-centre': {},
        'mark-all-read': {},
        'settled': {},
        'read': {param_types: [GObject.TYPE_STRING]},
    },
}, class Preview extends St.BoxLayout {
    _init() {
        super._init({
            style_class: 'orange-preview',
            vertical: true,
            reactive: true,
            track_hover: true,
            visible: false,
            accessible_role: Atk.Role.PANEL,
        });

        const header = new St.BoxLayout({style_class: 'orange-header'});
        this._title = new St.Label({
            text: 'Notifications', style_class: 'orange-title', x_expand: true, y_align: Clutter.ActorAlign.CENTER,
        });
        this._markAll = new St.Button({label: 'Mark all read', style_class: 'orange-link', can_focus: true});
        this._markAll.connect('clicked', () => this.emit('mark-all-read'));
        header.add_child(this._title);
        header.add_child(this._markAll);
        this.add_child(header);

        this._empty = new St.Label({style_class: 'orange-empty', x_align: Clutter.ActorAlign.CENTER});
        this.add_child(this._empty);
        this._rows = new St.BoxLayout({vertical: true, style_class: 'orange-rows'});
        this.add_child(this._rows);

        const open = new St.Button({
            label: 'Open Notifications Centre', style_class: 'orange-open', can_focus: true, x_expand: true,
        });
        open.connect('clicked', () => this.emit('open-centre'));
        this.add_child(open);
    }

    update(items, unread, problem) {
        this._markAll.visible = unread > 0;
        this._empty.text = problem || 'No notifications';
        this._empty.visible = items.length === 0;

        const drawn = JSON.stringify([items, Math.floor(Date.now() / 60000)]);
        if (drawn === this._drawn)
            return;
        // Not while "Copied" is to be read: the row says when it no longer is.
        if (this.rows.some(row => row.busy))
            return;
        this._drawn = drawn;
        this._rows.destroy_all_children();
        const now = Math.floor(Date.now() / 1000);
        for (const item of items) {
            const row = new PreviewRow(item, now);
            row.connect('chosen', () => {
                this.emit('read', item.id);
                this.emit('open-centre');
            });
            row.connect('copied', () => this.emit('read', item.id));
            row.connect('settled', () => this.emit('settled'));
            this._rows.add_child(row);
        }
    }

    get rows() {
        return this._rows.get_children();
    }
});

const Indicator = GObject.registerClass(
class Indicator extends PanelMenu.Button {
    _init(extension) {
        // The preview is not a menu: a menu grabs the keyboard and pointer, which hovering must never do.
        super._init(0.5, 'ORANGE Notifications', true);
        this._extension = extension;
        this._model = new NotificationModel();
        this._timers = {open: 0, close: 0};
        this._phoneReason = '';

        const box = new St.BoxLayout({style_class: 'panel-status-indicators-box'});
        this._icon = new St.Icon({
            gicon: Gio.icon_new_for_string(extension.dir.get_child('icons/orange-symbolic.svg').get_path()),
            style_class: 'system-status-icon',
        });
        this._badge = new St.Label({
            style_class: 'orange-badge', y_align: Clutter.ActorAlign.CENTER, visible: false,
        });
        box.add_child(this._icon);
        box.add_child(this._badge);
        this.add_child(box);

        this._preview = new Preview();
        Main.layoutManager.addTopChrome(this._preview);
        this._preview.connect('open-centre', () => this.openCentre());
        this._preview.connect('mark-all-read', () => this._client.markAllRead());
        this._preview.connect('settled', () => this._update());
        this._preview.connect('read', (_preview, id) => this._client.markRead(id));

        this.connect('notify::hover', () => this._onHover());
        this._preview.connect('notify::hover', () => this._onHover());
        this.connect('key-focus-in', () => this._schedule('open', OPEN_DELAY_MS, () => this.showPreview()));
        this.connect('key-focus-out', () => this._onHover());
        // Another menu, the overview or a full-screen window takes the place the preview is in.
        this._overviewId = Main.overview.connect('showing', () => this.hidePreview());

        this._client = new DaemonClient(message => this._onMessage(message), up => this._onConnected(up));
        this._client.start();
        this._update();
    }

    // PanelMenu.Button hands every event on it to the menu, of which there is none.
    vfunc_event(event) {
        const type = event.type();
        if (type === Clutter.EventType.TOUCH_END ||
            (type === Clutter.EventType.BUTTON_RELEASE && event.get_button() === Clutter.BUTTON_PRIMARY)) {
            this.openCentre();
            return Clutter.EVENT_STOP;
        }
        return Clutter.EVENT_PROPAGATE;
    }

    vfunc_key_press_event(event) {
        const symbol = event.get_key_symbol();
        if ([Clutter.KEY_Return, Clutter.KEY_KP_Enter, Clutter.KEY_space].includes(symbol)) {
            this.openCentre();
            return Clutter.EVENT_STOP;
        }
        return super.vfunc_key_press_event(event);
    }

    openCentre() {
        this.hidePreview();
        openCentre(this._extension);
    }

    showPreview() {
        this._cancel('close');
        this._update(true);
        this._preview.show();
        this._place();
    }

    hidePreview() {
        this._cancel('open');
        this._cancel('close');
        this._preview.hide();
    }

    _place() {
        const monitor = Main.layoutManager.findMonitorForActor(this) ?? Main.layoutManager.primaryMonitor;
        const [x, y] = this.get_transformed_position();
        const [, width] = this._preview.get_preferred_width(-1);
        const wanted = Math.round(x + this.width / 2 - width / 2);
        const first = monitor.x + EDGE_GAP;
        const left = Math.clamp(wanted, first, Math.max(first, monitor.x + monitor.width - width - EDGE_GAP));
        this._preview.set_position(left, Math.round(y + this.height));
    }

    _onHover() {
        if (this.hover || this._preview.hover) {
            this._cancel('close');
            // Not over an open menu: moving along the panel then switches between menus.
            if (!this._preview.visible && this.hover && !Main.panel.menuManager.activeMenu)
                this._schedule('open', OPEN_DELAY_MS, () => this.showPreview());
            return;
        }
        this._cancel('open');
        if (this._preview.visible)
            this._schedule('close', CLOSE_DELAY_MS, () => this.hidePreview());
    }

    _onMessage(message) {
        if (message.command === 'bt_connection_changed') {
            this._phoneReason = message.ancs_ready ? '' : String(message.ancs_reason ?? '');
            this._update();
            return;
        }
        const {changed, refetch} = this._model.handle(message);
        if (refetch)
            this._client.fetch();
        if (changed)
            this._update();
    }

    _onConnected(up) {
        if (!up)
            this._model.clear();
        this._update();
    }

    // The preview is built when it is looked at. The badge always tells the truth.
    _update(opening = false) {
        const badge = this._model.badge();
        this._badge.text = badge;
        this._badge.visible = badge !== '';
        this._icon.opacity = this._client.connected ? 255 : 110;
        this.accessible_name = this._client.connected
            ? describeUnread(this._model.unread) : 'ORANGE is not running';

        if (!opening && !this._preview.visible)
            return;
        const problem = this._client.connected
            ? this._phoneReason : 'The ORANGE daemon is not running.';
        this._preview.update(this._model.recent(PREVIEW_LIMIT), this._model.unread, problem);
    }

    _schedule(name, delay, run) {
        this._cancel(name);
        this._timers[name] = GLib.timeout_add(GLib.PRIORITY_DEFAULT, delay, () => {
            this._timers[name] = 0;
            run();
            return GLib.SOURCE_REMOVE;
        });
    }

    _cancel(name) {
        if (this._timers[name])
            GLib.source_remove(this._timers[name]);
        this._timers[name] = 0;
    }

    destroy() {
        this._cancel('open');
        this._cancel('close');
        if (this._overviewId)
            Main.overview.disconnect(this._overviewId);
        this._overviewId = 0;
        this._client.stop();
        Main.layoutManager.removeChrome(this._preview);
        this._preview.destroy();
        super.destroy();
    }
});

// Runs in the user's session only. On the lock screen GNOME Shell disables it, and the preview goes with it.
export default class OrangeNotifications extends Extension {
    enable() {
        this._indicator = new Indicator(this);
        Main.panel.addToStatusArea(this.uuid, this._indicator);
    }

    disable() {
        this._indicator?.destroy();
        this._indicator = null;
    }
}
