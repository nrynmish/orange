# ORANGE architecture audit

How the inherited system is put together, which parts we can reuse, and where new features should attach.

- **Audited:** `orange/development` at `03a021c`, 25 December 2026, by reading the code
- **Companions:** [capabilities](ORANGE_CAPABILITY_AUDIT.md), [gaps and opportunities](ORANGE_GAPS_AND_OPPORTUNITIES.md)

## 1. Overview

There are two separate paths between the iPhone and the PC. This is the most important fact about the design.

| | Wi-Fi path | Bluetooth path |
|---|---|---|
| Carries | Clipboard, files, links, camera, codes from the share sheet | Messages, contacts, notifications, calls |
| iPhone side | The Tether app | iOS itself |
| Security | TLS with pinned certificates | Bluetooth pairing and encryption |
| Can we extend it? | Yes, with our own app build | Only within what iOS offers |

Bluetooth also supports the Wi-Fi path in two small ways: it can tell the app the PC's address, and it can wake the app (the "doorbell").

```text
 iPhone                                      Ubuntu PC
 ┌───────────────────┐   TLS, TCP 5134   ┌──────────────────────────┐
 │ Tether app        │◄─────────────────►│                          │
 │ Share extension   │──────────────────►│         tetherd          │
 │                   │◄── doorbell (LE) ─│                          │
 ├───────────────────┤                   │  TCP server   BlueZ      │
 │ iOS services      │◄── MAP, PBAP ────►│  clipboard    notifier   │
 │                   │◄── ANCS, HFP ────►│  files        camera     │
 └───────────────────┘                   └────────────┬─────────────┘
                                                      │ local socket, JSON lines
                              ┌──────────┬────────────┼────────────┐
                              │          │            │            │
                            tether   tether-gtk   tether-tui   native host
                            (CLI)                              (browser, mail)
```

## 2. Components

| Component | Location | Role |
|---|---|---|
| Core library | `src/core/` | Protocol, networking, crypto, Bluetooth, clipboard, files |
| Daemon | `src/daemon/` | Starts and connects the core parts; popups; camera |
| CLI | `src/cli/` | Commands, and the browser native-messaging host |
| GTK app | `src/gtk/` | Main window and tray |
| TUI | `src/tui/` | Terminal interface |
| Dialog | `src/dialog/` | Pairing prompt, run as a separate process |
| Extensions | `extension/` | Browser and Thunderbird add-ons |
| Apple code | `apple/` | App, shared framework and share extension |

The Linux C++ code is about 46,000 lines, the C++ tests about 14,000 and the Swift code about 8,400.

## 3. The daemon

### 3.1 Startup and threads

`src/daemon/main.cpp` creates the services and connects them with callbacks. Several are also global pointers, such as `g_wayland`, `g_file_manager`, `g_media` and `bluetooth::g_bt_connections`.

| Thread | Work |
|---|---|
| Main event loop | Local socket, phone connections, clipboard, file writes |
| BlueZ monitor | Bluetooth D-Bus signals |
| Connection supervisor | Bluetooth links, messages, contacts and calls |
| Avahi | Discovery |
| Workers | Sending files, camera and some media operations |

`EpollEventLoop::post()` is the safe way to return work to the main loop from another thread.

**Consequence:** disk writes and network writes to phones happen on the main loop. A stalled phone can hold the loop for about 5 seconds before the write gives up, and other work waits.

### 3.2 Local API

`src/core/src/unix_commands.cpp:596` maps each command name to a handler and its required fields. This is a clean, easily extended table.

- `protocol_info` reports the API version and capabilities.
- `state_snapshot` gives a client the full current state.
- `subscribe` then streams every change.

Any process running as the same user can use the socket. Its runtime directory is private to that user (mode 0700).

### 3.3 Network protocol

`TcpServer::handle_message` (`src/core/src/tcp_server.cpp:781`) handles commands from paired devices:

| Command | Purpose |
|---|---|
| `hello` | Exchange features |
| `clipboard_set`, `clipboard_updated`, `clipboard_get` | Clipboard |
| `file_start`, `file_chunk`, `file_end` | Files and clipboard images |
| `open_url` | Open a web link |
| `new_otp` | Send a one-time code |
| `camera_start` | Turn this connection into a video stream |

Three behaviours matter for extensions:

1. **An unknown command is answered `OK`.** A newer app cannot tell that an older daemon ignored it, so new features must be announced in `hello`.
2. **There is one trust level.** The only check is whether the device is paired.
3. **Bluetooth data is not exposed here.** Keep it that way: a paired phone does not need to read messages back from the PC.

`docs/PROTOCOL.md` documents the protocol and should change with it.

## 4. Main data flows

### Pairing

1. The PC announces its name, port and fingerprint on trusted networks.
2. The app connects. Both sides present certificates.
3. The app sends `pair_request`, and the PC shows a dialog.
4. Accepting stores the fingerprint in `known_hosts.json`; the connection is upgraded in place.

Between two paired computers, only the one with the lower fingerprint dials, which avoids duplicate connections.

### Clipboard, PC to iPhone

1. The X11 backend sees a new clipboard owner and asks which formats it offers.
2. `pick_clipboard_mime()` picks text or PNG, or nothing if the content is marked secret.
3. The daemon sends it to connected devices. If the app is asleep and subscribed, the doorbell rings.

### File, PC to sleeping iPhone

1. The file path is added to the in-memory outbox.
2. The doorbell rings with a file signal naming the target phone.
3. iOS wakes the app, which connects over TLS.
4. `hello` reports how many files are waiting; the daemon reads and sends them.

### Message

1. The supervisor polls MAP and downloads new messages through `obexd`.
2. The message is saved to the encrypted journal and matched to a contact.
3. The daemon shows a popup, looks for a one-time code and tells local clients.

## 5. Bluetooth design

BlueZ and `obexd` are used over D-Bus. The daemon decides what the hardware can support in `resolve_capability` (`src/core/src/bluetooth/objects.cpp`) and reports one of three modes:

| Mode | Meaning |
|---|---|
| Full | Messages, contacts and notifications |
| Compatibility | Messages and contacts; notifications not expected |
| Blocked | Bluetooth features unavailable |

`docs/BLUETOOTH.md` is more than 4,400 lines of dated measurements on real devices. **Search it before changing Bluetooth code.** Many odd-looking timers and retries there have a recorded cause.

## 6. iPhone app design

| File | Role |
|---|---|
| `TetherViewModel.swift` | App state, message handling, files and clipboard |
| `TetherMessage.swift` | Protocol commands |
| `TetherConnection.swift`, `TetherServer.swift` | TLS connections |
| `ShareSender.swift` | Short connections for the share sheet and background fetches |
| `CertificateManager.swift` | Identity and trusted computers |
| `BackgroundDelivery.swift` | Doorbell wake-ups |

On moving to the background the app closes its connections. This matches iOS rules and is not a bug.

`TetherConnection` accepts any certificate at the TLS layer and records its fingerprint; the caller then decides whether to trust it. **Every new caller must make that check**, as the current ones do.

## 7. Security model

Trust starts when the user approves a pairing. After that, a device is identified by its certificate fingerprint.

**Strengths**

- Mutual TLS, and nothing but pairing requests before approval
- Hidden on untrusted networks by default
- Links limited to web addresses
- File names reduced to their last path component, and sizes enforced
- Encrypted message history, and code autofill tied to the website

**Weaknesses found**

| Finding | Location | Risk |
|---|---|---|
| Paired devices have every permission | `tcp_server.cpp:781` | Serious once remote control exists |
| Interrupted transfers are never cleaned up | `file_transfer.cpp`, `tcp_server.cpp:156` | Partial files look complete; the open file leaks until restart |
| No limit on incoming files | `file_transfer.cpp:62` | A paired device can fill the disk |
| Browser host forwards all events and commands | `native_host.cpp` | A compromised extension could read messages and use the full local API |
| Private key is restricted only after it is written | `crypto.cpp:121` | Brief exposure at first run, depending on file permissions |
| Browser host logs to a fixed `/tmp` path | `extension/host/` | Weak on shared computers |
| Pairing relies on a manual fingerprint comparison | `PairingView.swift`, `src/dialog/` | An attacker present during first pairing could be accepted by mistake |

These come from reading the code. None was exploited or reproduced.

## 8. Reusable components

| Component | Reuse for | Fit |
|---|---|---|
| `lock_session()` in `session_lock.cpp` | Remote lock | Ready |
| `MediaControl` in `mpris.cpp` | Remote play and pause | Nearly ready |
| `DesktopNotifier` in `notification.cpp` | ORANGE popups and confirmations | Ready |
| File transfer | Scans, photos, screenshots | Ready for basic use |
| `hello` features | Safe rollout of new commands | Ready |
| Doorbell in `lan_info.cpp` | Waking the app for alerts | Needs a new signal type on both sides |
| Outbox | Queued alerts and files | Needs storage on disk |
| Local command table | New CLI and desktop features | Ready |
| Network trust | Limiting remote control to known networks | Ready |
| `secret_store.cpp` | Encrypting other local data | Reusable with work |

`audio.cpp` handles Bluetooth sinks and profiles. I did not find a general mute or volume function, so those need new code.

## 9. Proposed extension points

### 9.1 A rule for new network commands

Every new command from the iPhone should have:

1. A named feature in `hello`, such as `orange.remote`
2. A permission checked against the device's fingerprint
3. An explicit success or error reply with a request ID
4. Tests for unpaired, unpermitted and malformed requests
5. An entry in the protocol document

### 9.2 Device permissions

Store permissions beside each trusted device and check them in one place, before command handling.

| Permission | Suggested default for an existing device |
|---|---|
| `clipboard`, `files`, `links`, `camera`, `otp` | Allowed, so nothing breaks |
| `remote.lock`, `remote.media` | Off until enabled on the PC |
| `remote.power` | Off, and separate from the others |

### 9.3 Where each feature attaches

| Feature | iPhone | Protocol | Linux |
|---|---|---|---|
| Document scan | New scan screen, creates a PDF | Existing file commands | None for the first version |
| Remote control | New screen; later Shortcuts | New command | New handler using `lock_session()` and `MediaControl` |
| Alerts to iPhone | New signal type and local notification | New alert command and doorbell type | New `notify` command and queue |
| Send a file from the file manager | None | None | Calls `tether send` |
| Clipboard history | Already keeps up to 50 entries | None | New local store and page |

An older app rejects doorbell types it does not know, so adding one is safe.

### 9.4 Keeping our code separate

- Put ORANGE features in new files and keep edits to upstream files small. Upstream releases often, and this keeps merges manageable.
- Keep the `tetherd` and `tether` names for now. A full rename touches service files, extension IDs, translations and stored settings.
- If we change the iOS bundle ID, also change `APP_ID_TETHER` in `src/core/include/tether/bluetooth/ancs/protocol.hpp`. It stops the PC from mirroring our own app's notifications.
- Upstream uses the MIT licence. Keep its copyright notice.

## 10. Build and release

- C++20 with CMake and Ninja; `nlohmann_json` and GoogleTest are downloaded at configure time, so a clean build needs the internet.
- Extensions use npm, esbuild and Vitest.
- `make test` runs CTest and then the extension tests. A CTest failure stops it before the extension tests, as happened in our baseline.
- I found no workflow that runs the extension or Swift tests.
- `packaging/systemd/tetherd.service.in` stops any process matching `^tetherd` before starting. Take care when running a development daemon beside an installed one.
- Release workflows target upstream's repositories. **Do not run them unchanged.**

## 11. Not examined in depth

I only skimmed these areas: the internals of `camera.cpp`, `airpods.cpp` and `mpris.cpp`, most GTK and TUI pages, several SwiftUI screens, and much of `docs/DESIGN.md`. Read them properly before changing them.
