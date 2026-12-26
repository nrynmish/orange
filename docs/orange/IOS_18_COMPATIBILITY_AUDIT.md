# iOS 18 compatibility audit

What it would take to run the Tether iPhone app on our iPhone, which has iOS 18.1.1.

- **Audited:** `orange/development` at `03a021c`, 25 December 2026
- **Method:** read all app, framework and extension Swift code and the Xcode project on Ubuntu, and checked the newest-looking APIs against Apple's documentation data
- **Not done:** no build and no device test. Neither is possible on Ubuntu, so **iOS 18 compatibility is not proven**
- Nothing except this document was changed

## 1. Conclusion

1. **The app looks portable with very few changes.** I found no API that needs anything newer than iOS 18.0.
2. **The 26.x requirement looks accidental.** It dates from the project's first commit, and the history gives no technical reason for it.
3. **Expected minimum change:** lower six deployment-target values. I found no Swift change that is required. A compiler may still find one.
4. **iPhone notifications on the PC are the main risk, and the app is not the cause.** Upstream's README says notification mirroring does not work on iOS 18 and earlier. That feature uses iOS itself, so porting the app cannot fix it.
5. **We cannot use the App Store app.** Apple's listing data gives version 1.6.1 a minimum of iOS 26.1. We need our own build, and therefore a Mac.

> **This corrects our earlier audits.** They suggested testing Wi-Fi features first with the App Store app. That will not work on this iPhone. Until we have our own build, we can test only the features that do not use the app: messages, contacts, notifications and calls over Bluetooth.

## 2. Targets

### Current values

Debug and Release are the same for every target.

| Target | Type | iOS target | Lines in `project.pbxproj` | Other platforms |
|---|---|---|---|---|
| `Tether` | App | **26.1** | 548, 622 | macOS 15.0, visionOS 26.4 |
| `TetherTests` | Unit tests | **26.4** | 659, 686 | macOS 15.0, visionOS 26.4 |
| `TetherUITests` | UI tests | **26.4** | 712, 738 | macOS 15.0, visionOS 26.4 |
| `TetherShareExtension` | Share extension | 17.0 | 765, 790 | iOS only |
| `TetherFramework` | Local Swift package | 17.0 | `Package.swift` | macOS 14 |
| `TetherFrameworkTests` | Package tests | 17.0, from the package | `Package.swift` | macOS 14 |

The project itself sets no default, so each target must be changed separately.

### Why 26.x?

| Date | Commit | iOS values |
|---|---|---|
| 12 Apr 2026 | `4802b9d` "stub out swift app" | App 26.2, tests 26.4 |
| 13 Apr 2026 | `6fb2603` "prepare to submit to appstore" | App 26.1 |
| 2 May 2026 | `9786984` "update project" | Extension added at 17.0 |

The targets were created with Xcode 26.4, which matches the untouched 26.4 values. The most likely explanation is that these are Xcode's defaults. No commit raises them for a feature.

**Supporting evidence:** the same app code also targets macOS 15.0, the release that matches iOS 18.0. If it used newer APIs without a check, the Mac build should fail. I have no record of that Mac build passing, so this is strong evidence, not proof. It also does not cover code used only on iOS, which I read separately.

### Recommended values

| Target | Recommended | Reason |
|---|---|---|
| `Tether` | **18.0** | The tab bar code needs exactly 18.0 |
| `TetherTests` | **18.0** | Must not be higher than the app, or tests will not run on iOS 18 |
| `TetherUITests` | **18.0** | Same |
| `TetherShareExtension` | **17.0**, unchanged | Already low enough, and has its own iOS 18 check |
| `TetherFramework` and its tests | **17.0**, unchanged | Already low enough |

We can only test 18.1.1 on our phone. Treat 18.0 as the build setting and **18.1.1 as the supported version**. Going down to 17.0 would mean rewriting the tab bar, with no benefit to us.

Leave the macOS and visionOS values alone.

## 3. API review

### Highest requirements found

| API | Where | Needs | On 18.1.1 |
|---|---|---|---|
| `Tab(_:systemImage:value:)` | `ContentView.swift:18` | iOS 18.0 | Available |
| `.tabViewStyle(.sidebarAdaptable)` | `ContentView.swift:40` | iOS 18.0 | Available |
| Repeating `.bounce` symbol effect | `ShareViewController.swift:787` | iOS 18.0, per the code's own comment | Available, already checked |
| `@Observable`, `Bindable` | Throughout | iOS 17.0 | Available |
| `.animation(_:body:)`, `onChange(of:initial:)` | `ConnectionStatusView.swift` | iOS 17.0 | Available |
| `RotationCoordinator`, `videoRotationAngle` | `CameraView.swift`, `CameraStreamer.swift` | iOS 17.0 | Available |
| `AccessibilityNotification.Announcement` | `ShareViewController.swift` | iOS 17.0 | Available |
| `PhotosPicker`, `ShareLink`, `AnyLayout`, `presentationDetents` | Views | iOS 16.0 | Available |
| `SecTrustCopyCertificateChain` | Connection and server | iOS 15.0 | Available |

I also searched for features introduced with iOS 26, including Liquid Glass, the new Network framework types, Foundation Models, SwiftUI `WebView` and `Observations`. **There were no matches.**

### Needed changes by type

| Question | Answer |
|---|---|
| APIs to replace | None found |
| New `if #available` checks | None found |
| Existing checks | One, correct, in the share extension |
| APIs that cannot run on 18.1.1 | None found |

### Deprecated, but still usable

With a current SDK, these may give warnings. Apple's data marks them deprecated from 27.3, which does not affect iOS 18:

- `NetService` and `NetServiceBrowser`, used for discovery
- `dropDestination(for:action:isTargeted:)`, used in the Files tab

Do not combine replacing them with this port.

### Dependencies

There are **no third-party Swift packages**. The only package is the local `TetherFramework`. Everything else comes from Apple's frameworks.

### Build settings

- `SWIFT_DEFAULT_ACTOR_ISOLATION` and `SWIFT_APPROACHABLE_CONCURRENCY` need Xcode 26 or later. They affect the compiler, not the minimum iOS version.
- The project uses Swift 5 language mode. Keep it that way for the port.
- `apple/tether.icon` is an iOS 26-style icon, but no target refers to it. The app uses the ordinary `AppIcon` image set, which is fine for iOS 18.
- SF Symbol names are plain text, so the compiler cannot check them. I saw none that is obviously new, but a missing one shows as blank. Check every screen on iOS 18.

## 4. Feature by feature

"Expected" means the APIs exist on iOS 18.1.1. It does not mean tested.

### Features that use the app

| Feature | Expected on 18.1.1 | What to check |
|---|---|---|
| Pairing and TLS | Preserved | Key creation, Keychain sharing with the extension, reinstalling |
| Bonjour discovery | Preserved | Local Network permission prompt, including after refusing it |
| Connection by typed address | Preserved | Use this if discovery fails |
| Clipboard, app open | Preserved | iOS paste prompt, text and images |
| Files, app open | Preserved | Large files; whole files are held in memory |
| Received files in the Files app | Preserved | The Open Received Files button uses the `shareddocuments:` link |
| Share extension | Preserved | Photos, several items, links, large files |
| Camera | Preserved | Rotation, front camera, heat |
| Finding the PC over Bluetooth | **Uncertain** | Needs a low-energy Bluetooth link |
| Background delivery | **Uncertain** | Needs the same link, and iOS waking the app |

**The two uncertain features:** the app code uses Bluetooth APIs dating back to iOS 7. It does not create the link itself, though. It looks for a PC that is already connected to the phone. Upstream's recorded tests with a known version are on iOS 26 and 27, and I found none on iOS 18.

**If background delivery fails**, files wait on the PC until the app is opened. They wait at most 24 hours and are lost if the daemon restarts.

### Features that do not use the app

These depend on iOS and our Linux Bluetooth setup. The deployment target has no effect on them.

| Feature | iOS 18.1.1 outlook |
|---|---|
| Messages and contacts | No version limit stated upstream; untested on iOS 18 |
| **Notifications on the PC** | **Upstream says it does not work** |
| Call control | No version limit stated upstream; already doubtful on our Linux setup |

**About the notification claim:** it is in `README.md:465` and arrived with the first Bluetooth work in August 2026. I found no test record or explanation for it in the repository. Apple's notification service itself is much older than iOS 18, so the claim is worth testing, but **plan as though notifications will not work**.

One encouraging report, [upstream issue #226](https://github.com/zackb/tether/issues/226), describes notifications working on BlueZ 5.72 and an Ubuntu 24.04 base, close to our PC. The reporter left the iOS version blank, so it does not settle the question.

If notifications fail, one-time codes from messages may still work, because messages use a different service. Codes that arrive only as app notifications would be lost.

### Same limits on iOS 18 and iOS 26

- No clipboard access in the background
- No camera streaming in the background
- No background delivery after force-quitting the app

### Appearance

iOS 18 will draw standard tab bars and controls instead of the iOS 26 design. No feature depends on this.

## 5. What genuinely cannot work

| Item | Status |
|---|---|
| The App Store build on 18.1.1 | **Cannot install.** It requires iOS 26.1 |
| Notification mirroring | **Reported not to work** by upstream; untested by us |
| Any app feature because of a missing API | None found |

## 6. Required changes

None has been made.

### To support iOS 18

In `apple/Tether.xcodeproj/project.pbxproj`, set `IPHONEOS_DEPLOYMENT_TARGET = 18.0` on lines 548, 622, 659, 686, 712 and 738.

### To install our own build

| Change | Where |
|---|---|
| Development team | All targets in `project.pbxproj` |
| Bundle IDs in place of `net.jeedup.Tether…` | `project.pbxproj` |
| App group | Both `.entitlements` files and `CertificateManager.swift:32` |
| Keychain group | Both `.entitlements` files |
| Our app's ID on Linux | `APP_ID_TETHER` in `src/core/include/tether/bluetooth/ancs/protocol.hpp:20` |

The app group must match in all three places. If it does not, the share extension will not see the paired computers. Keep the extension's bundle ID as a child of the app's.

### Do not change yet

`NetService`, Swift 6 mode, the app's design, and any ORANGE features. Get the unmodified app working first, so that any fault has one likely cause.

## 7. What can be checked where

| Check | Ubuntu | Mac with Xcode | iPhone on 18.1.1 |
|---|---|---|---|
| Read targets, settings and history | Done | | |
| Search for new APIs | Done | | |
| Compare APIs with Apple's documentation | Done for the newest-looking ones | | |
| Edit project files | Possible | Possible | |
| Compile, with full API availability checks | No | **Required** | |
| Unit and UI tests | No | **Required** | |
| Screens and symbols | No | iOS 18 simulator | Confirm |
| Signing and installing | No | **Required** | |
| Camera and Bluetooth | No | No | **Required** |
| Background waking and memory limits | No | Not reliably | **Required** |
| Linux side of each feature | **Required** | | With the phone |

A Swift toolchain for Linux would not help much: it has no SwiftUI, UIKit or Core Bluetooth.

### Which Mac and Xcode

From [Apple's Xcode support table](https://developer.apple.com/support/xcode/):

| Xcode | Mac needed | Can target | Can debug on |
|---|---|---|---|
| **27.3** | macOS 26.6 or later | iOS 15–27 | iOS 17 or later |
| 26.6 | macOS 26.2 or later | iOS 15–26.5 | iOS 15 or later |

Both can support an iOS 18.1.1 phone. **Prefer 27.3**, the version last used to update the project. Secondary sources say Xcode 27 requires an Apple silicon Mac, so check before buying or borrowing one.

A hosted Mac service can compile and run simulator tests. Installing on our iPhone also needs signing, and debugging Bluetooth is much easier with a Mac beside the phone.

### Pass criteria

1. Debug and Release builds succeed with no availability errors.
2. Existing unit, UI and package tests pass. The UI tests run on an iOS 18 simulator.
3. The built app and extension both report the intended minimum version.
4. The app installs and opens on the 18.1.1 iPhone.
5. Every row in section 4 has a recorded result.

Pay particular attention to crashes in the share extension and in Bluetooth or notification callbacks. This project runs code on the main thread by default, and callback handling is where an older iOS version could behave differently. That is a precaution, not a fault I found.

## 8. Recommended sequence

| Step | Work | Where | Continue when |
|---|---|---|---|
| **0** | Test Bluetooth messages, contacts and notifications with the 18.1.1 phone | Ubuntu and iPhone | Results recorded |
| **1** | Get a Mac or build service, and an Apple developer account | — | Xcode opens the project |
| **2** | Build the project **unchanged** | Mac | Baseline works, or its faults are known |
| **3** | Set the six targets to 18.0 | Mac | Compiles; list any errors |
| **4** | Fix only what the compiler reports, with a replacement or `if #available` | Mac | All tests pass |
| **5** | Test on an iOS 18 simulator | Mac | Screens and symbols are correct |
| **6** | Change signing and IDs | Mac | App and extension share the pairing |
| **7** | Test pairing, clipboard, files, sharing and camera | iPhone and PC | Results recorded |
| **8** | Test Bluetooth discovery and background delivery | iPhone and PC | Decide whether to keep them |
| **9** | Record 18.1.1 as supported | — | Every result is documented |

**Step 0 needs no Mac and no app**, and it answers the largest open question. It does need the Bluetooth setup from the capability audit: unblock the radio, enable the experimental option and set the device class before pairing.

Keep steps 3 and 6 as separate commits. The first could be useful to merge or share; the second is only for us.

### Alternative: update the iPhone

If the phone can run iOS 26.1 or later, updating it would allow the App Store app and remove the upstream notification limit. We would not need a Mac until we add our own app features. The drawback is that an iPhone usually cannot return to an older iOS version. Check what Software Update offers before investing in the port.

## 9. Confidence

| Finding | Confidence | What would settle it |
|---|---|---|
| Current target values | High | Read directly |
| App Store minimum is iOS 26.1 | High | Read from Apple's listing data |
| No API newer than iOS 18.0 | High, not certain | A compile on a Mac |
| 26.x is an Xcode default | Medium to high | Asking upstream |
| Wi-Fi features will work | Medium to high | Device test |
| Background delivery will work | Low to medium | Device test |
| Notifications will not work | Medium | Step 0 |
