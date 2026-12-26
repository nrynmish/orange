# ORANGE gaps and opportunities

What is missing, which of our ideas are feasible on iOS, and what to build first.

- **Audited:** `orange/development` at `03a021c`, 25 December 2026
- **Companions:** [capabilities](ORANGE_CAPABILITY_AUDIT.md), [architecture](ORANGE_ARCHITECTURE_AUDIT.md)
- Nothing here has been implemented. Size is relative: **S** is one small area, **M** is several areas, **L** crosses the app, protocol and daemon or needs new infrastructure.

## 1. Verdict on our ideas

| Idea | Feasible? | Needs our iOS build | Size |
|---|---|---|---|
| Scan documents to Linux | **Yes** | Yes; a workaround exists today | M |
| Remote lock and media controls | **Yes**, while the PC is awake | Yes | M |
| Remote sleep | **Yes**, but waking it again is separate | Yes | M |
| Linux alerts on the iPhone | **Partly**; delivery cannot be guaranteed | Yes | L |
| Better file workflows | **Yes** | Mostly no | S–M |
| Automatic two-way clipboard | **No**; iOS blocks it | n/a | n/a |
| Better notification management on the PC | **Yes** | No | S–M |
| Typed replies to any app's notification | **No**; iOS does not offer it | n/a | n/a |

**The main dependency is our own iOS build.** Most new continuity features need it, and it cannot be produced on Linux.

## 2. Gaps to close first

### 2.1 Proof on real devices

No feature has been tried between our iPhone and PC. Building on unproven parts would make every later bug harder to locate. The test order is in the [capability audit](ORANGE_CAPABILITY_AUDIT.md#15-hardware-test-order).

### 2.2 Bluetooth stack

BlueZ 5.72 is below upstream's stated 5.86, and Ubuntu 24.04 offers nothing newer.

| Option | For | Against |
|---|---|---|
| Try 5.72 first | No system change; messages and contacts may work | Notifications and background delivery uncertain |
| Build BlueZ 5.87 | Upstream has recorded success with it | We maintain a core system package ourselves |
| Move to a newer Ubuntu | Cleaner in the long run | Bigger change; check its BlueZ version first |

**Recommendation:** finish Wi-Fi testing, then try 5.72 and record the result. If notifications fail, move to 5.87 with a written way back. Avoid 5.88 while its call problem is open. Changing the stack may mean pairing again.

### 2.3 Security and reliability

| Gap | Fix | Size |
|---|---|---|
| Interrupted transfers leave partial files | Write to a temporary name, rename when complete, delete on disconnect | S |
| No free-space check or size limit | Check when a transfer starts | S |
| No device permissions | Permission list per fingerprint | M |
| Browser host sees and can send everything | Allow only one-time-code events and commands | S |
| Private key permissions set after writing | Create the file with private permissions | S |
| Unknown commands answered `OK` | Return an error to clients that announce support for it | S |
| Outbox lost on restart | Save the queue to disk | M |

Fix the first four before adding remote control.

### 2.4 iOS build

We need:

- A Mac with Xcode, or a hosted macOS build service
- Our own bundle IDs, app group and keychain group in place of `net.jeedup.Tether`
- An iPhone on iOS 26.1 or later, unless we lower the target and test it

Secondary sources say a free Apple account supports app groups, keychain sharing and background modes, but that installs expire after 7 days ([Expo](https://expo.dev/blog/apple-developer-program-explained-free-vs-paid), [Flavio Copes](https://flaviocopes.com/apple-developer-free-vs-paid/)). Paid profiles last up to a year. That makes the paid programme the practical choice for daily use. Confirm on [Apple's membership comparison](https://developer.apple.com/support/compare-memberships) before deciding.

Our app will have a separate identity from the App Store app, so the PC must be paired with it again.

## 3. Our ideas in detail

### 3.1 Scan documents to Linux

**Today:** not implemented. **Workaround:** scan in the Files or Notes app, then share the PDF to Tether. This needs no code.

**Proposed**

1. Add a Scan button that opens [Apple's document camera](https://developer.apple.com/documentation/visionkit/vndocumentcameraviewcontroller).
2. Turn the pages into one PDF, with a suggested name.
3. Send it with the existing file transfer.

- **App state:** open, because it uses the camera.
- **Linux work:** none for the first version. Later, a Scans folder and a popup with Open.
- **Risks:** developers have [reported layout problems and a crash](https://developer.apple.com/forums/thread/802992) with this screen on iOS 26. Large scans also meet the app's habit of loading whole files into memory.
- **Later:** searchable text, using Apple's on-device recognition or OCR on Linux.

### 3.2 Linux alerts on the iPhone

**Today:** not implemented. The PC can wake the app only for clipboard and files.

| Route | How | Trade-off |
|---|---|---|
| **A. Bluetooth doorbell** | New alert type; the app wakes and posts a local notification | Private and local. Needs Bluetooth range and an app that was not force-quit |
| **B. Apple push** | A server sends through Apple | Works anywhere. Needs a paid account, internet access and a server or stored push key |
| **C. Existing push service** | A script calls a service such as ntfy | Quickest. A separate app and possibly a third party |

**Recommendation:** route A for our product, with C for anything that must arrive. A Bluetooth-only alert must never be the sole warning for something important.

On Linux, add `tether notify --title … --body …` so scripts and services can use it. Include rate limits and a per-app switch. Never put secrets in the Bluetooth signal; the app should fetch the text over TLS.

**First experiment:** measure how reliably background file delivery works with the phone locked. That tells us whether route A is good enough before we build it.

### 3.3 Remote Linux controls

**Today:** not implemented. Lock-on-away and media control already contain useful code.

| Control | Linux side | Risk | Order |
|---|---|---|---|
| Lock | `lock_session()` exists | Low | 1 |
| Play, pause | `MediaControl` exists | Low | 1 |
| Mute, volume | New PipeWire code | Low | 2 |
| Sleep | New logind request | Medium: loses unsaved remote work and disconnects | 3 |
| Restart, shut down | New logind request | High | Later, with confirmation on the PC |
| Unlock | Do not build | Very high | Never by this route |
| Run any command | Do not build | Very high | Offer named actions chosen on the PC instead |

- **App state:** open in the first version. Shortcuts or a Control Center button may be possible with Apple's App Intents, but I have not confirmed how long iOS allows such an action to run.
- **Requires:** device permissions, trusted networks only, a clear result for each request, and a popup or log entry on the PC.
- **Sleep:** a sleeping PC cannot answer. Waking it needs Wake-on-LAN, which does not exist here and is often unreliable over Wi-Fi.

### 3.4 Clipboard and files

iOS will not let any app read or write the clipboard in the background. The goal is therefore **one tap**, not zero.

| Improvement | iOS build | Size |
|---|---|---|
| "Send to iPhone" in the GNOME file manager | No | S |
| Keyboard shortcut to send the clipboard | No; `tether share` is a starting point | S |
| Safe temporary names for incoming files | No | S |
| Transfer progress and cancel on the PC | No | M |
| Sort by type, such as Scans or Photos | No | S |
| Clipboard history on the PC, excluding secrets | No | M |
| Shortcut for "Send clipboard to PC" | Yes | M |
| Stream large files instead of loading them whole | Yes | M |
| Resume and checksums | Yes | L |

Clipboard history stores sensitive text. Make it optional, short-lived and encrypted.

### 3.5 Notifications and messages

**Can do on Linux alone**

- Quiet hours, and following GNOME's Do Not Disturb
- Rules by app, person or keyword
- Search across message and notification history
- Grouping of repeated popups
- Export of our own message history

**Cannot do, because iOS does not provide it**

- Typed replies to WhatsApp, Mail or other app notifications
- Attachments, reactions, typing indicators or read receipts
- Messages sent from the iPhone
- Certain identification of group members
- Opening the exact conversation in another app

Keep group replies off until we have tested them carefully with a safe group.

### 3.6 Other useful ideas

| Idea | Feasible? | Notes | Size |
|---|---|---|---|
| PC screenshot to iPhone | Yes | Uses file transfer | S |
| iPhone battery on the desktop | Partly | Arrives with call support, so depends on the Bluetooth stack | S |
| Browser button: send this page to iPhone | Partly | Can use the clipboard now; opening it needs a tap | M |
| Dictate or type on the iPhone into the PC | Yes, app open | X11 can inject text; Wayland needs another method | M |
| iPhone as trackpad | Yes, app open | Needs strict permission; same Wayland caveat | L |
| Automatic Personal Hotspot | No | iOS has no public way for an app to switch it on | n/a |
| Mirroring the iPhone screen | Partly | A separate AirPlay receiver is the better route | L |
| Use away from home | Partly | A private VPN such as Tailscale would need testing with our network trust rules | M |

## 4. Suggested order

Move to the next stage only when its check passes.

| Stage | Work | Check |
|---|---|---|
| **0. Prove** | Install, pair, test Wi-Fi features, then Bluetooth | Every row in the capability audit has a dated result |
| **1. Harden** | Partial files, disk limits, browser host filter, device permissions | New tests pass; existing tests stay green |
| **2. Quick wins** | File-manager send, clipboard shortcut, screenshot send | Used daily for a week without a fault |
| **3. Own the app** | Our iOS identity and repeatable builds | Our unmodified build passes the stage 0 Wi-Fi tests |
| **4. Continuity** | Document scan, then lock and media, then sleep | Tested on our devices, including refused permissions |
| **5. Alerts** | Alert command and background signal | Delivery measured with the phone locked overnight |

## 5. Five priorities

### 1. Prove the existing features on our hardware
Start with Wi-Fi because it needs no system change, then settle the BlueZ question. *Why first:* it may reveal that some planned work is unnecessary or impossible.

### 2. Close the safety and reliability gaps
Clean up interrupted transfers, limit incoming files, filter the browser host and add device permissions. *Why second:* a small amount of work, and remote control is not safe without it.

### 3. Set up our own iOS build
Get a Mac or hosted build, choose our IDs and install an unmodified copy. *Why third:* scanning, remote controls and alerts all wait for it.

### 4. Add document scanning
Camera to PDF to the PC. *Why fourth:* high daily value, and it needs no protocol change.

### 5. Add permissioned remote control, then alerts
Begin with lock and play/pause. Build alerts on the same rules once background delivery has been measured. *Why fifth:* this is where ORANGE becomes more than Tether, and it depends on priorities 1 to 3.

File-manager and shortcut improvements are small and need no iOS work, so they can fill gaps at any point after priority 2.

## 6. Decisions we need to make

1. Do we have a Mac, or will we use a hosted build service?
2. Will we pay for Apple's developer programme?
3. Are we willing to run a self-built BlueZ on this PC, or would we rather move to a newer Ubuntu?
4. Must alerts reach the iPhone away from home? If so, we need a push service.
5. How closely do we want to follow upstream updates?
