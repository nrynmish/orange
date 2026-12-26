// What the daemon said, and what the indicator shows of it. No GNOME Shell imports, so plain gjs can test it.

// Fetched at once. More than the preview shows, so removing a few does not mean asking again.
export const FETCH_LIMIT = 25;
export const PREVIEW_LIMIT = 5;

const text = value => (typeof value === 'string' ? value : '');

// One line, however the phone wrapped it.
const oneLine = value => text(value).replace(/\s+/g, ' ').trim();

export class NotificationModel {
    constructor() {
        this.clear();
    }

    clear() {
        this._records = new Map();
        this.unread = 0;
        this.loaded = false;
    }

    // Takes one message from the daemon. Returns whether anything shown may have changed, and whether the list has to
    // be fetched again.
    handle(message) {
        if (message.command === 'bt_notification_history') {
            this._records = new Map();
            for (const record of this._valid(message.notifications))
                this._records.set(record.id, record);
            this._total = Number.isInteger(message.total) ? message.total : this._records.size;
            this._setUnread(message.unread);
            this.loaded = true;
            return {changed: true, refetch: false};
        }
        if (message.command !== 'bt_notification_history_changed')
            return {changed: false, refetch: false};

        this._setUnread(message.unread);
        if (message.reset || !this.loaded)
            return {changed: true, refetch: true};
        for (const id of Array.isArray(message.removed) ? message.removed : [])
            this._records.delete(id);
        for (const record of this._valid(message.changed))
            this._records.set(record.id, record);
        this._trim();
        // Short of what the preview shows while the daemon may hold more.
        const refetch = this._records.size < PREVIEW_LIMIT && this._total > FETCH_LIMIT;
        return {changed: true, refetch};
    }

    // Newest first.
    recent(limit = PREVIEW_LIMIT) {
        return this._sorted().slice(0, limit).map(record => this._present(record));
    }

    badge() {
        if (this.unread <= 0)
            return '';
        return this.unread > 99 ? '99+' : String(this.unread);
    }

    _setUnread(value) {
        if (Number.isInteger(value) && value >= 0)
            this.unread = value;
    }

    _valid(records) {
        return Array.isArray(records)
            ? records.filter(record => record && typeof record.id === 'string' && record.id !== '')
            : [];
    }

    _sorted() {
        // The daemon lists equal times in order of arrival, which Array.sort keeps.
        return [...this._records.values()].sort((a, b) => (b.timestamp || 0) - (a.timestamp || 0));
    }

    _trim() {
        if (this._records.size <= FETCH_LIMIT)
            return;
        this._records = new Map(this._sorted().slice(0, FETCH_LIMIT).map(record => [record.id, record]));
    }

    _present(record) {
        const sms = record.kind === 'sms_code';
        const app = sms ? 'SMS code (OTP)' : oneLine(record.app_name) || oneLine(record.app_id) || 'iPhone';
        const title = oneLine(record.title) || oneLine(record.address);
        const body = [record.subtitle, record.body].map(oneLine).filter(part => part).join(' · ');
        return {
            id: record.id,
            app,
            // Contents are off, or the app sent none: the app's name is all there is.
            title: title || body || app,
            body: title ? body : '',
            // Only a text the daemon recognised as carrying a code has one.
            code: sms ? oneLine(record.code) : '',
            read: record.read === true,
            timestamp: record.timestamp || 0,
        };
    }
}

export function formatAge(timestamp, now) {
    if (!timestamp)
        return '';
    const seconds = Math.max(0, now - timestamp);
    if (seconds < 60)
        return 'now';
    if (seconds < 3600)
        return `${Math.floor(seconds / 60)} min`;
    if (seconds < 86400)
        return `${Math.floor(seconds / 3600)} h`;
    return `${Math.floor(seconds / 86400)} d`;
}

export function describeUnread(unread) {
    if (unread === 0)
        return 'No unread iPhone notifications';
    return unread === 1 ? '1 unread iPhone notification' : `${unread} unread iPhone notifications`;
}

// Seconds to wait before each attempt to reach a daemon that is not there.
export class Backoff {
    constructor(first = 1, ceiling = 60) {
        this._first = first;
        this._ceiling = ceiling;
        this.reset();
    }

    next() {
        const wait = this._wait;
        this._wait = Math.min(this._wait * 2, this._ceiling);
        return wait;
    }

    reset() {
        this._wait = this._first;
    }
}
