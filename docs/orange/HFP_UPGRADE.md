# Call control on Ubuntu 24.04: upgrade options

Research only, checked 2026-12-26. Nothing here has been installed or tried on this computer.

## What is missing

The iPhone's hands-free link works and WirePlumber holds it. Call control needs a D-Bus interface on top of
it, and neither installed stack has one.

| Component | Installed | Has call control from |
| --- | --- | --- |
| PipeWire | 1.0.5 | 1.4.0 (`org.pipewire.Telephony`, in the Bluetooth plugin) |
| WirePlumber | 0.4.17 | None of its own; it loads PipeWire's plugin |
| BlueZ | 5.72 | 5.87 (`org.bluez.Telephony1`) |

One of PipeWire or BlueZ is enough. Tether supports both.

## Options

| Option | Versions | Assessment |
| --- | --- | --- |
| Official 24.04 updates | PipeWire 1.0.5, WirePlumber 0.4.17, BlueZ 5.72 | No newer versions, no backports |
| **PPA `savoury1/pipewire`** | PipeWire 1.6.10, WirePlumber 0.5.18 | Built for 24.04 and current. Its dependencies resolve on paper against the packages installed here. Third-party, one maintainer |
| PPA `pipewire-debian/*` | PipeWire 1.0.7, WirePlumber 0.5.2 (May 2024) | Too old |
| Ubuntu 26.04.1 LTS | PipeWire 1.6.2, WirePlumber 0.5.13, BlueZ 5.85 | Officially offered. Here it conflicts with ROS 2 Jazzy, and `/` has 6.6 GB free |
| BlueZ 5.87 from source | - | Replaces the daemon that holds the pairing. 5.88 is known to break hands-free (see `BLUETOOTH.md`). Not advised |

About 26.04: this computer has 448 `ros-jazzy-*` packages. ROS 2 Jazzy is packaged for 24.04; the ROS 2
release for 26.04 is Lyrical. Upgrading Ubuntu means migrating that work first.

## Recommendation

1. If calls can wait, stay as is. Everything else works, and Tether now leaves the hands-free link alone.
2. If call control is wanted now, use the `savoury1/pipewire` PPA, pinned to the PipeWire packages. BlueZ and
   the pairing stay untouched, and it can be undone.
3. Move to 26.04 when the ROS 2 work can move to Lyrical, not for this feature.

## Procedure for option 2 (needs approval first)

WirePlumber 0.5 ignores 0.4's Lua configuration. There is none in `~/.config/wireplumber` or
`/etc/wireplumber` on this computer, so nothing needs converting.

1. Take a system snapshot (for example Timeshift) and record the current state:

   ```sh
   dpkg -l | grep -E 'pipewire|libspa|wireplumber|gstreamer' > ~/pipewire-before.txt
   ```

2. Add the PPA, and pin it so that it only supplies PipeWire and what PipeWire needs:

   ```sh
   sudo add-apt-repository ppa:savoury1/pipewire
   sudo tee /etc/apt/preferences.d/savoury1-pipewire <<'PIN'
   Package: *
   Pin: release o=LP-PPA-savoury1-pipewire
   Pin-Priority: 100

   Package: pipewire* libpipewire-* libspa-* wireplumber libwireplumber-* gstreamer1.0-pipewire
   Pin: release o=LP-PPA-savoury1-pipewire
   Pin-Priority: 600
   PIN
   sudo apt update
   ```

3. Simulate. **Stop if it wants to remove anything** other than `libwireplumber-0.4-0`:

   ```sh
   apt -s install pipewire pipewire-bin pipewire-pulse pipewire-alsa wireplumber \
       libspa-0.2-bluetooth libspa-0.2-modules gstreamer1.0-pipewire
   ```

   An unmet dependency on a newer library from the PPA means adding that one package to the second pin.

4. Run the same command with `sudo apt install`, then log out and in.
5. Check audio first, then the interface:

   ```sh
   wpctl status
   busctl --user status org.pipewire.Telephony
   ```

6. Turn call control on: `tether --bt-calls-enable on`, then `tether --bt-connection`.

Do not re-pair the iPhone at any point.

### Undo

```sh
sudo apt install ppa-purge
sudo ppa-purge ppa:savoury1/pipewire
sudo rm /etc/apt/preferences.d/savoury1-pipewire
```

Log out and in, and compare with `~/pipewire-before.txt`.
