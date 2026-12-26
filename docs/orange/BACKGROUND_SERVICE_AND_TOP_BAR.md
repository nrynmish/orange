# Background service and GNOME top bar

Nothing here needs sudo. Commands are run from the source tree after `make`.

## The daemon as a user service

```bash
build/debug/tether --install-service          # writes ~/.config/systemd/user/tetherd.service
systemctl --user daemon-reload
systemctl --user enable --now tetherd.service # now, and at every desktop login
```

| To | Run |
| --- | --- |
| See whether it runs | `systemctl --user status tetherd.service` |
| Restart it | `systemctl --user restart tetherd.service` |
| Read systemd's log | `journalctl --user -u tetherd.service` |
| Follow the daemon's own log | `tail -f ~/.local/state/tether/tetherd.log` |
| Remove it | `systemctl --user stop tetherd.service`, `build/debug/tether --uninstall-service`, `systemctl --user daemon-reload` |

The unit runs the binary in the tree that installed it, so moving or deleting the build directory breaks it.

- It starts with `graphical-session.target`, once the display and session bus are known, and stops at logout.
- After a crash it restarts in 2 s, then at growing intervals up to 30 s. Six starts within five minutes end the
  attempts; `systemctl --user reset-failed tetherd.service` clears that.
- A lock in the runtime directory allows one daemon. A second one exits with status 3, which is not retried. The unit
  first ends a daemon that a client had started.
- Applications opened from a notification run in a scope of their own, so restarting the daemon leaves them open.

## The top-bar extension

For GNOME Shell 46.

```bash
scripts/orange-shell-extension.sh install     # or: make shell-extension
scripts/orange-shell-extension.sh status
scripts/orange-shell-extension.sh uninstall   # or: make shell-extension-uninstall
```

GNOME Shell loads a new or updated extension when it starts: log out and in, or on X11 press Alt+F2, type `r`, Enter.

The icon shows the unread count and dims while the daemon is away. Hovering previews the latest five notifications.
Clicking the icon or a notification opens the Notifications Centre; a chosen notification is marked read. SMS codes
have a Copy code button, which also marks them read.

### How it talks to the daemon

Over the daemon's existing Unix socket, `$XDG_RUNTIME_DIR/tether/tetherd.sock`, in a directory only the user can enter.
The extension also checks that the other end runs as the same user. It asks for two events only, notification history
and connection state, so message threads and the clipboard are never sent to it. Nothing goes over D-Bus, where any
program in the session could listen in, and it neither logs nor stores what it receives.

A copied code goes on the ordinary desktop clipboard, where other programs and clipboard managers can read it.

## What the daemon does when idle

- ANCS subscribes only while the LE link is up. Failed attempts back off up to 60 s, and start afresh when the link or
  the phone changes.
- The Bluetooth supervisor runs once a second while something is happening and every five seconds after 20 quiet ones.
  A change reported by BlueZ wakes it at once.
- Resuming from suspend rechecks the link and sessions immediately.
- Incoming ANCS packets are bounded. History stays on disk, under the existing retention setting.
