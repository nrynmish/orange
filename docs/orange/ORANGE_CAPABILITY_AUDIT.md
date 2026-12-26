# ORANGE capability audit

What the code we inherited can do today, how it does it, and what we still have to prove on our own devices.

- **Audited:** `orange/development` at `03a021c` (`v0.3.12-13-g03a021c`), 25 December 2026
- **Method:** reading the source and upstream notes, the saved logs in `reports/`, and read-only checks of this PC. No builds or tests were run for this audit.
- **Companions:** [architecture](ORANGE_ARCHITECTURE_AUDIT.md), [gaps and opportunities](ORANGE_GAPS_AND_OPPORTUNITIES.md)

## 1. The short version

- The inherited product is broad: clipboard, files, links, camera, messages, notifications, contacts, calls, AirPods, one-time codes, a GUI, a TUI and a CLI all exist in code.
- **Nothing has been proven between our iPhone and our PC.** Tether is not installed, no device is paired and Bluetooth is switched off.
- Wi-Fi features can be tried first. They need the upstream App Store app and our Linux build, and no Bluetooth changes.
- Bluetooth features need system changes. This PC has BlueZ 5.72; upstream asks for 5.86 or later with the experimental API on.
- Call control is the least likely feature to work on stock Ubuntu 24.04.

## 2. How features are classified

| Label | Meaning here |
|---|---|
| **IMPLEMENTED AND TESTED** | Works without a phone, and automated tests cover it. Does not mean proven with an iPhone. |
| **IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE** | The code is complete, but we have not seen it work on our iPhone and PC. |
| **PARTIALLY IMPLEMENTED** | Some of the feature exists, with a known missing piece. |
| **NOT IMPLEMENTED** | No code for it was found. |
| **REQUIRES APPLE/IOS PLATFORM LIMITATION** | iOS does not let a normal app do it. We can only work around it. |

### Test evidence

| Suite | Result | Source |
|---|---|---|
| CTest, original run | 773 of 777 did not fail; 4 failed, and 4 X11 clipboard tests skipped | `reports/orange-baseline-test-20261225-214555.log` |
| Headless tests under isolation | 24/24 | Reported in the task brief |
| Browser/mail extension | 99/99 | Reported in the task brief |
| iOS (Swift) | Tests exist; no run is recorded | Needs a Mac |

The four failures (#769, #770, #772, #773) were `bt_status` replies that were late or missing. The four skips are the live X11 clipboard tests, which matter to us because **X11 is what our desktop uses**.

## 3. Summary table

"App state" says what the iPhone app must be doing.

| # | Feature | Status | App state |
|---|---|---|---|
| 1 | Daemon, local socket and CLI | IMPLEMENTED AND TESTED | Not needed |
| 2 | GTK window, tray and TUI | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 3 | Finding the PC over Wi-Fi | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground |
| 4 | Finding the PC over Bluetooth | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground, or woken |
| 5 | Wi-Fi pairing | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground |
| 6 | Trusted networks | IMPLEMENTED AND TESTED | Not needed |
| 7 | Clipboard, PC to iPhone | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground |
| 8 | Clipboard, iPhone to PC | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground or share sheet |
| 9 | Automatic clipboard in the background | REQUIRES APPLE/IOS PLATFORM LIMITATION | Not possible |
| 10 | Files, iPhone to PC | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground or share sheet |
| 11 | Files, PC to iPhone | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground |
| 12 | Files, PC to iPhone in the background | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Background, not force-quit |
| 13 | Resumable or verified transfers | NOT IMPLEMENTED | n/a |
| 14 | Open a link on the PC | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Share sheet |
| 15 | iPhone as webcam | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Foreground |
| 16 | SMS and iMessage | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 17 | Group messages | PARTIALLY IMPLEMENTED | Not needed |
| 18 | Attachments, reactions, sent history | REQUIRES APPLE/IOS PLATFORM LIMITATION | Not possible |
| 19 | Contacts | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 20 | iPhone notifications on the PC | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 21 | Typed reply to any notification | REQUIRES APPLE/IOS PLATFORM LIMITATION | Not possible |
| 22 | PC notifications on the iPhone | NOT IMPLEMENTED | n/a |
| 23 | Call control | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 24 | Call audio on the PC | PARTIALLY IMPLEMENTED | Not needed |
| 25 | AirPods | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 26 | Lock when the iPhone leaves | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 27 | Remote control from the iPhone | NOT IMPLEMENTED | n/a |
| 28 | One-time codes in the browser | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed over Bluetooth |
| 29 | Codes from email | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | Not needed |
| 30 | Encryption and pinned identities | IMPLEMENTED AND TESTED | n/a |
| 31 | Encrypted message history | IMPLEMENTED AND TESTED | Not needed |
| 32 | Per-device permissions | NOT IMPLEMENTED | n/a |
| 33 | Document scanning | NOT IMPLEMENTED | n/a |
| 34 | Shortcuts, widgets, Live Activities | NOT IMPLEMENTED | n/a |
| 35 | Linux build and packages | IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE | n/a |
| 36 | Our own iOS build | NOT IMPLEMENTED | n/a |

## 4. Linux daemon and desktop

### 4.1 Daemon, local socket and CLI

- **What it does:** a background program, `tetherd`, does the work. The `tether` command, the windows and the browser extension all talk to it.
- **How it works:** an epoll event loop. Local programs send one JSON object per line to `$XDG_RUNTIME_DIR/tether/tetherd.sock`. Bluetooth work has its own threads.
- **Source:** `src/daemon/main.cpp`, `src/core/src/unix_server.cpp`, `src/core/src/unix_commands.cpp:596`, `src/cli/options.cpp`, `src/cli/verbs.cpp`
- **Depends on:** GLib, OpenSSL, D-Bus, Avahi. No iOS restriction.
- **Test on hardware:** start it in our GNOME session, run `tether status` and `tether devices`, log out and in, and suspend and resume. Rerun #769, #770, #772 and #773 with Bluetooth on.

Main CLI groups:

| Area | Examples |
|---|---|
| General | `tether status`, `devices`, `pair`, `accept`, `forget`, `service`, `version` |
| Sharing | `tether send`, `copy`, `paste`, `share` |
| Networks | `tether --networks`, `--trust-network`, `--lan-scope` |
| Bluetooth | `tether --bt-setup`, `--bt-status`, `--bt-connection`, `--bt-diagnostics` |

Settings are in `~/.config/tether/bluetooth.json`, which also holds the network settings despite its name. Logs are in `$XDG_STATE_HOME/tether/tetherd.log`.

### 4.2 GTK window, tray and TUI

- **What it does:** a GTK 3 app with Devices, Messages, Notifications, Contacts, Calls and Settings pages and a tray icon, plus a terminal interface.
- **How it works:** both are clients of the local socket. The tray uses the StatusNotifier D-Bus protocol.
- **Source:** `src/gtk/`, `src/tui/`, `src/dialog/`
- **Depends on:** a tray host. Ubuntu's AppIndicator extension is enabled here. The pairing prompt is an ordinary always-on-top window on X11.
- **Test on hardware:** the tray icon and menu, autostart, the pairing prompt's position and focus, and high-DPI display.

### 4.3 Lock when the iPhone leaves

- **What it does:** locks the PC when the iPhone goes out of Bluetooth range. Off by default.
- **How it works:** after a grace period (30 s by default) with no link, it asks logind to lock, or runs a configured command.
- **Source:** `src/core/src/session_lock.cpp:117`, `ConnectionState::supervise_away_lock` in `src/core/src/bluetooth/connection.cpp`
- **Restrictions:** in range or not is all it knows; there is no distance. Turning Bluetooth off on the phone deliberately does not lock the PC. **It is a convenience, not a security control.**
- **Test on hardware:** walk away and return, brief dropouts, airplane mode, a flat phone battery.

## 5. iPhone app

- **What it does:** pairing, clipboard history, file sending and receiving, camera, settings, and a share-sheet extension.
- **How it works:** SwiftUI, with a shared `TetherFramework` for the protocol, identity and connections. The share extension makes its own connection, so the main app need not be open.
- **Source:** `apple/Tether/`, `apple/TetherFramework/`, `apple/TetherShareExtension/`
- **Restrictions:** the app target requires iOS 26.1. Messages, notifications, contacts and calls do **not** go through this app; the PC gets them from iOS over Bluetooth.
- **Status:** IMPLEMENTED BUT NOT VERIFIED ON OUR HARDWARE

| App state | What works |
|---|---|
| Open | Live connection, clipboard, files, camera |
| In the background | The network connection closes. With Background Delivery on, a Bluetooth signal can wake the app to fetch files |
| Force-quit | Background Delivery stops until the app is opened again |
| Share sheet | Sends text, links, codes and files on its own |

## 6. Wi-Fi discovery and pairing

### 6.1 Finding the PC

- **What it does:** the app lists nearby computers.
- **How it works:** the PC announces `_tether._tcp` through Avahi, with its certificate fingerprint. If that fails, the app can read the PC's address from a small Bluetooth service.
- **Source:** `src/core/src/discovery.cpp`, `src/core/src/bluetooth/lan_info.cpp`, `apple/TetherFramework/Sources/TetherFramework/BluetoothDiscovery.swift`
- **Restrictions:** needs inbound 5134/tcp and 5353/udp. ufw is currently disabled in its config file, so it should not block these. Bluetooth discovery needs an active low-energy link.
- **App:** open.
- **Test on hardware:** home Wi-Fi, router client isolation, and Personal Hotspot. The environment report shows an address typical of an iPhone hotspot, where local discovery may behave differently.

> **Expect this on first run:** a new install trusts no network, so the iPhone will not find the PC. Run `tether --networks`, then `tether --trust-network`.

### 6.2 Trusted networks

- **What it does:** hides the PC on networks you have not approved.
- **How it works:** networks are identified by NetworkManager connection, not just by name. Elsewhere there is no announcement and connections close before TLS. Scope can be `trusted`, `all` or `off`.
- **Source:** `src/core/src/net_trust.cpp`
- **Test on hardware:** switch between trusted and untrusted Wi-Fi. This PC also has a VPN tunnel and several Docker bridges, so confirm that only the intended interface is announced.

### 6.3 Pairing

- **What it does:** both sides approve each other once, then reconnect automatically.
- **How it works:** each device has its own certificate, and approval stores its SHA-256 fingerprint. Until approved, a device can only ask to pair.
- **Source:** `src/core/src/tcp_server.cpp:636` and `:913`, `src/core/src/crypto.cpp`, `apple/Tether/Views/PairingView.swift`
- **Restriction:** the first contact relies on the user comparing fingerprints. The Linux prompt shows only the first 16 hex characters, and there is no matching short code as in Bluetooth pairing.
- **App:** open.
- **Test on hardware:** accept, reject, ignore, forget on each side, and reinstall the app.

## 7. Clipboard

- **What it does:** shares text and PNG images between the PC and the iPhone.
- **How it works on our PC:** the X11 backend watches the clipboard and sends changes to connected, paired devices.
- **Source:** `src/core/src/x11_clipboard.cpp`, `src/core/src/wayland.cpp`, `src/core/include/tether/clipboard.hpp`, `apple/Tether/ViewModels/TetherViewModel.swift`
- **Depends on:** X11 here. `docs/HEADLESS.md` says Wayland is required, which is out of date. Images are capped at 32 MB.

| Direction | What happens |
|---|---|
| PC to iPhone, app open | Arrives automatically, if enabled in the app |
| PC to iPhone, app in background | With Background Delivery, a notification says "Tap to copy" |
| iPhone to PC | Press Send in the app, or use the share sheet |
| Fully automatic both ways | Not possible: iOS blocks background clipboard access |

**Passwords:** text marked as secret by a password manager (`x-kde-passwordManagerHint`) is skipped on both Wayland and X11. A password manager that does not set the mark is not protected, and automatic sharing is on by default.

**Test on hardware:** text, emoji, long text, a screenshot, copying from Chrome, Firefox and the terminal, and **our own password manager**. Also run the four skipped X11 tests on a test display.

## 8. Files, links and camera

### 8.1 File transfer

- **What it does:** sends files both ways. Files reach the PC in Downloads without a prompt; on the iPhone they appear in the Files app.
- **How it works:** base64 chunks inside JSON messages over TLS. Both sides check the final size.
- **Source:** `src/core/src/file_transfer.cpp`, `src/core/src/tcp_server.cpp:746`, `src/core/src/client.cpp`, `apple/TetherFramework/Sources/TetherFramework/ShareSender.swift`, `ReceivedFiles.swift`
- **App:** open or share sheet for sending. For receiving, open or woken by Background Delivery.

Limits found in the code:

- The iPhone app loads whole files into memory, and pauses 10 ms after every 48 KB. That alone caps app uploads at roughly 4.7 MB/s.
- There is no resume, checksum, free-space check or total size limit.
- If the connection drops mid-transfer, nothing cleans up. The partial file stays in Downloads under its final name.
- Files waiting for a sleeping iPhone are remembered only in memory, for up to 24 hours. A daemon restart loses the queue, and the original file must still exist at delivery.

**Test on hardware:** 1 KB, 10 MB, 500 MB and 2 GB; several files; duplicate and non-English names; Wi-Fi lost mid-transfer; a full disk.

### 8.2 Background delivery

- **What it does:** wakes the closed app to fetch files.
- **How it works:** the app keeps a low-energy Bluetooth subscription, the "doorbell". The PC rings it, iOS wakes the app and the app connects over Wi-Fi.
- **Source:** `src/core/src/outbox.cpp`, `src/core/src/bluetooth/lan_info.cpp`, `apple/Tether/Background/BackgroundDelivery.swift`
- **Restrictions:** needs a low-energy link, the same Wi-Fi network, and the app not force-quit. iOS decides how long it may run.
- **Test on hardware:** phone locked for 5 minutes, 1 hour and overnight; Low Power Mode; after a phone restart.

### 8.3 Open a link on the PC

- **What it does:** share a page from the iPhone and it opens in the PC's browser.
- **How it works:** accepts only `http` and `https` addresses with a host. It opens without asking.
- **Source:** `src/core/src/tcp_server.cpp:412`
- **App:** share sheet.
- **Test on hardware:** Safari and another app; the PC locked; no browser running.

### 8.4 iPhone as webcam

- **What it does:** the iPhone camera appears as a camera on the PC.
- **How it works:** H.264 video over a paired connection, published through PipeWire. An optional `v4l2loopback` device serves older apps.
- **Source:** `src/daemon/camera.cpp`, `src/daemon/camera_v4l2.cpp`, `apple/TetherFramework/Sources/TetherFramework/CameraStreamer.swift`
- **Restrictions:** the app must stay **open**; iOS takes the camera away in the background. I did not see `v4l2loopback` installed.
- **Test on hardware:** Chrome, Firefox and OBS; delay; heat and battery after 30 minutes; rotation.

## 9. Messages, contacts and notifications

These use Bluetooth services built into iOS, so our iPhone app is not involved.

### 9.1 SMS and iMessage

- **What it does:** shows incoming messages, sends replies, marks messages read and keeps history on the PC.
- **How it works:** the Bluetooth Message Access Profile (MAP), through BlueZ's `obexd`.
- **Source:** `src/core/src/bluetooth/map_session.cpp`, `messages.cpp`, `journal.cpp`, `connection.cpp`
- **Depends on:** Bluetooth range, "Show Notifications" enabled for the PC on the iPhone, and an adapter that presents itself as a hands-free device.
- **iOS limits:** no attachments, reactions, typing indicators or read receipts. SMS and iMessage look the same. Messages sent from the phone do not appear. One computer at a time can use the service.
- **History:** at most 10,000 messages or 90 days, encrypted by default.
- **Test on hardware:** receive, reply, mark read, reconnect after leaving, restart the daemon, two-SIM behaviour.

### 9.2 Group messages

- **Status:** PARTIALLY IMPLEMENTED
- **How it works:** iOS does not supply group membership, so the code infers it by matching messages with notifications. Replies are off by default and refused when the recipients are unclear.
- **Source:** `src/core/src/bluetooth/groups.cpp`
- **Test on hardware:** named and unnamed groups, and members with similar names. **Use a test group first, because a wrong guess sends to the wrong people.**

### 9.3 Contacts

- **What it does:** shows names instead of numbers, with search, favourites and recent calls.
- **How it works:** the Phone Book Access Profile (PBAP), read only.
- **Source:** `src/core/src/bluetooth/pbap_session.cpp`, `src/gtk/contacts_view.cpp`
- **Test on hardware:** contact count, non-English names, and the separate iPhone permission switches.

### 9.4 iPhone notifications on the PC

- **What it does:** shows iPhone notifications as desktop popups. You can dismiss them, use an offered action, copy a code, open a matching Linux app or mute an app.
- **How it works:** the Apple Notification Center Service (ANCS).
- **Source:** `src/core/src/bluetooth/ancs/`, `src/daemon/notification.cpp`, `src/daemon/message_popups.cpp`
- **Depends on:** officially BlueZ 5.86+ with the experimental API, enabled **before** pairing.
- **iOS limits:** only the one or two actions iOS offers. No typed reply and no link to the exact item. Message replies use MAP instead.
- **Test on hardware:** popups, dismissal in both directions, muting, a locked phone, reconnecting, and whether GNOME shows the inline reply field.

> Upstream recorded notifications working on some setups without the bearer API, including a 5.72 report (#226). It may work here before a BlueZ upgrade, but we should not count on it.

## 10. Calls, phone audio and AirPods

### 10.1 Call control

- **What it does:** shows calls and lets you answer, hang up, dial and send tones. Off by default.
- **How it works:** the Hands-Free Profile, through either BlueZ's telephony interface or PipeWire's.
- **Source:** `src/core/src/bluetooth/telephony.cpp`, `src/gtk/calls_view.cpp`
- **Our PC:** **not expected to work as installed.** PipeWire is 1.0.5 and upstream says its call interface needs 1.4 or later. The BlueZ route needs a much newer BlueZ. Upstream reports 5.87 works and **5.88 breaks calls**.
- **Test on hardware:** only after the Bluetooth stack is upgraded.

### 10.2 Call audio on the PC

- **Status:** PARTIALLY IMPLEMENTED
- **How it works:** the recommended BlueZ setup controls the call but leaves audio on the phone. PC audio needs newer PipeWire and different audio settings, which also bring the phone's music to the PC.
- **Recommendation:** leave call audio on the phone.

### 10.3 AirPods

- **What it does:** battery, listening mode, pause when removed, and handoff between PC and iPhone. Off by default.
- **How it works:** Apple's accessory protocol directly over Bluetooth, plus PulseAudio-compatible tools and media-player control.
- **Source:** `src/core/src/bluetooth/airpods.cpp`, `src/core/src/audio.cpp`, `src/core/src/mpris.cpp`
- **Restrictions:** unofficial protocol, so Apple firmware can break it. Full handoff needs the PC to identify itself as Apple hardware.
- **Test on hardware:** only if we own AirPods; start with battery and pause.

## 11. Browser and mail extensions

- **What it does:** fills one-time codes received by message or notification into web pages. The Thunderbird add-on finds codes in email.
- **How it works:** the extension starts `tether --native-host`, which connects it to the daemon. Codes last 5 minutes. When a code names a website, it is matched to that site.
- **Source:** `extension/`, `src/cli/native_host.cpp`, `src/core/src/otp.cpp`
- **App:** not needed for codes arriving over Bluetooth; the share sheet can also send one.
- **Our PC:** a self-loaded Chrome extension gets a different ID and must be registered. Firefox and Thunderbird are snap packages, so their link to the daemon needs a specific test.
- **Privacy:** the host passes every daemon event to the extension, including messages, not only codes.
- **Test on hardware:** a real login in Chrome, then Firefox; a code that belongs to another site; a Thunderbird message.

## 12. Security

| Control | State |
|---|---|
| Encryption | TLS 1.2 with certificates on both sides |
| Identity | Pinned SHA-256 fingerprints, no central authority |
| Unpaired devices | Can only request pairing |
| Message history | AES-256-GCM; key kept in GNOME Keyring, or a private file if there is no keyring |
| Bluetooth data | Commands for messages, calls and contacts are accepted only from local programs |
| Device permissions | **None.** Every paired device can use every network command |
| File acceptance | Paired devices write to Downloads without a prompt |

**Test on hardware:** a second phone before and after pairing, a forgotten phone, a changed certificate, and history after a restart with the keyring locked.

## 13. Build, test and deployment

- **What exists:** CMake presets, Debian, RPM, Arch, Nix, AppImage, Flatpak and container packaging, and GitHub Actions workflows.
- **Source:** `CMakeLists.txt`, `CMakePresets.json`, `Makefile`, `packaging/`, `.github/workflows/`, `test/`, `extension/test/`
- **Our state:** debug binaries exist in `build/debug`; nothing is installed. Packages still carry upstream names, contacts and publishing targets.
- **iOS:** needs a Mac, Xcode, and our own team, bundle and app-group IDs. The Linux workflows do not build the app.
- **Test on hardware:** install and remove our own `.deb`, check the user service, and confirm that upgrades keep the pairing.

## 14. Our PC

| Item | Found | Effect |
|---|---|---|
| Session | GNOME 46 on X11 | Uses the X11 clipboard backend |
| BlueZ | 5.72; apt offers nothing newer | Below upstream's 5.86 |
| Experimental API | Off | Needed for full notification support |
| Bluetooth radio | Soft-blocked | Must be unblocked |
| Adapter | MediaTek; supports low-energy central, peripheral and advertising | Suitable on paper |
| PipeWire / WirePlumber | 1.0.5 / 0.4.17 | Too old for PipeWire call control; upstream's 0.5-style config will not apply |
| GNOME Keyring | Running | Can hold the history key |
| ufw | Disabled in its config file | Ports should be open; check again if enabled |

## 15. Hardware test order

1. Install our build, start the daemon and trust the home network.
2. Pair the App Store app over Wi-Fi.
3. Test clipboard, files, links and camera.
4. Unblock Bluetooth and run `tether --bt-setup` and `tether --bt-status`.
5. Decide on the BlueZ version, enable the experimental API and set the device class. **Do this before Bluetooth pairing.**
6. Pair over Bluetooth, then test contacts, messages and notifications.
7. Test background delivery and lock-on-away.
8. Test the browser extension with a real code.
9. Test AirPods and calls last.

For each test, record the date, commit, iOS version, BlueZ version, result and log excerpt. Only then should a row in section 3 be described as verified on our hardware.
