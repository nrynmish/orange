// gjs -m test/shell_extension_model.js
import System from 'system';

import {Backoff, FETCH_LIMIT, NotificationModel, PREVIEW_LIMIT, describeUnread, formatAge}
    from '../gnome-shell-extension/model.js';

let failures = 0;
function equal(name, got, wanted) {
    const same = JSON.stringify(got) === JSON.stringify(wanted);
    if (!same) {
        failures++;
        print(`FAIL ${name}: got ${JSON.stringify(got)}, wanted ${JSON.stringify(wanted)}`);
    }
}

const record = (id, timestamp, more = {}) => ({id, timestamp, app_name: 'Chat', title: id, body: 'text', ...more});
const history = (notifications, unread, total = notifications.length) =>
    ({command: 'bt_notification_history', notifications, unread, total});
const change = (changed, removed, unread) =>
    ({command: 'bt_notification_history_changed', changed, removed, unread});

{
    const model = new NotificationModel();
    equal('a change before the list asks for it', model.handle(change([record('a', 1)], [], 1)).refetch, true);
    model.handle(history([record('b', 20), record('a', 10)], 2));
    equal('badge', model.badge(), '2');

    model.handle(change([record('c', 30)], [], 3));
    equal('a new one leads', model.recent().map(item => item.id), ['c', 'b', 'a']);
    model.handle(change([record('c', 30, {read: true})], [], 2));
    equal('read is followed', [model.recent()[0].read, model.unread], [true, 2]);
    model.handle(change([], ['b'], 1));
    equal('removal is followed', model.recent().map(item => item.id), ['c', 'a']);
    equal('a reset asks again', model.handle({...change([], [], 0), reset: true}).refetch, true);
    equal('no unread, no badge', model.badge(), '');
    equal('other events change nothing',
        model.handle({command: 'bt_message', body: 'secret'}), {changed: false, refetch: false});
}
{
    const model = new NotificationModel();
    model.handle(history([], 0));
    for (let i = 0; i < 500; i++)
        model.handle(change([record(`n${i}`, i)], [], i + 1));
    equal('memory is bounded', model._records.size, FETCH_LIMIT);
    equal('and holds the newest', model.recent()[0].id, 'n499');
    equal('preview is bounded', model.recent().length, PREVIEW_LIMIT);
    equal('a big count', model.badge(), '99+');
}
{
    const model = new NotificationModel();
    model.handle(history(Array.from({length: FETCH_LIMIT}, (_, i) => record(`n${i}`, i)), 0, 400));
    const gone = Array.from({length: FETCH_LIMIT - 2}, (_, i) => `n${i}`);
    equal('runs low while there are more', model.handle(change([], gone, 0)).refetch, true);
}
{
    const model = new NotificationModel();
    model.handle(history([
        record('sms', 3, {kind: 'sms_code', code: '481516', title: 'BANK'}),
        // Only what the daemon classified carries a code, whatever else is in there.
        record('push', 2, {code: '999999'}),
        {id: 'bare', timestamp: 1, app_name: 'Mail'},
        {timestamp: 1}, null, 'junk',
    ], 3));
    const [sms, push, bare] = model.recent();
    equal('code', [sms.code, sms.app], ['481516', 'SMS code (OTP)']);
    equal('no code', push.code, '');
    equal('contents off', [bare.title, bare.body], ['Mail', '']);
    equal('junk is left out', model.recent().length, 3);
    model.handle(history([record('x', 1, {title: ' two\nlines ', subtitle: 'sub', body: 'a\n\nb'})], 0));
    equal('one line each', [model.recent()[0].title, model.recent()[0].body], ['two lines', 'sub · a b']);
}
equal('ages', [0, 100, 960, 1000].map(at => formatAge(at, 1000)), ['', '15 min', 'now', 'now']);
equal('long ages', [formatAge(1000, 1000 + 7200), formatAge(1000, 1000 + 3 * 86400)], ['2 h', '3 d']);
equal('a phone whose clock is ahead', formatAge(2000, 1000), 'now');
equal('spoken', [0, 1, 2].map(describeUnread),
    ['No unread iPhone notifications', '1 unread iPhone notification', '2 unread iPhone notifications']);
{
    const backoff = new Backoff();
    equal('waits', Array.from({length: 8}, () => backoff.next()), [1, 2, 4, 8, 16, 32, 60, 60]);
    backoff.reset();
    equal('starts over', backoff.next(), 1);
}

print(failures ? `${failures} failed` : 'all passed');
System.exit(failures ? 1 : 0);
