# remmina-usb-picker

A fork of [Remmina](https://remmina.org/) where I added the USB redirection picker I kept wishing existed, plus a pile of smaller UI fixes I made while I was already in the code.

I started this on a free weekend because I was bored and because I was tired of hand-writing `usb=id:054c:0268` into `.remmina` files every time I wanted to pass a USB key through to a Windows VM. One thing led to another and the diff got a bit bigger than planned.

The screenshots below are from my test VM (Ubuntu 24.04, headless Xvfb), which is why they're cropped to the windows. On a normal desktop it looks the same, just with nicer shadows.

![Remmina main window](docs/screenshots/01-main-window.png)

## The USB picker

This is the part I actually wanted.

Remmina already supported USB redirection for RDP — it passes a value to FreeRDP's `urbdrc` channel — but there was no UI for it, so you had to know the syntax. Now the **Advanced** tab of an RDP profile has a "USB device redirection" row:

- It scans USB devices with libusb and lists them in a dropdown.
- Devices that Windows blocks from redirection by default (hubs, keyboards/mice, audio devices) are still listed, greyed out, with the reason in the tooltip.
- You can tick individual devices or choose **All USB devices (auto)**, which redirects everything and keeps working when you plug something in later.
- The pencil button lets you type the raw value by hand if you prefer.

![USB picker menu](docs/screenshots/04-usb-picker-menu.png)

In my VM the picker can see the USB hubs but can't open them, so it shows the "udev rule" message. On a normal desktop with the right permissions you get the real device list with names and IDs. If you've ever fought with USB permissions on Linux, you know the drill.

Behind the UI, the value is saved in the profile as `usb=...` and handed to FreeRDP exactly like its own `/usb:` option. The formats are:

| Value | Meaning |
| --- | --- |
| `auto` | redirect everything that can be redirected |
| `id:054c:0268` | redirect by vendor/product ID |
| `id:054c:0268#0469:6e6b` | several devices in one group |
| `addr:04:0c` | redirect a specific bus address |
| `id:054c:0268,addr:04:0c` | mix both groups |
| `dbg,id:054c:0268` | same, with FreeRDP channel debugging |

If two connected devices share the same VID:PID, the picker automatically switches those devices to `addr:` so it doesn't redirect the wrong one. It also leaves a manual `dbg` flag alone when you tick or untick devices, because silently dropping someone's options is rude.

![Auto selection](docs/screenshots/05-usb-auto.png)

If you build with `-DWITH_LIBUSB=OFF` (or libusb isn't installed), the picker falls back to a plain text field so the feature still works — you just type the value yourself.

## Quick connect

The search bar doubles as quick connect. Type a hostname or IP, hit **Enter** or the **Connect** button and it opens an ad-hoc RDP/VNC/SSH session without creating a profile.

I got annoyed that typing garbage did nothing, so now it validates the input and shows an error icon with a tooltip. It also remembers recently used hosts and suggests them as you type.

![Quick connect validation](docs/screenshots/02-quick-connect-validation.png)

## Connection editor

The editor was usable but a bit of a wall of settings, so:

- There's a **Filter settings** box on the Advanced tab that hides everything that doesn't match.
- Settings changed from their default get a `*` next to the label, so you can see at a glance what you've touched.
- Numeric settings are validated per field (with the allowed range in the message). Hitting Save with a bad value now tells you what's wrong instead of quietly storing nonsense.

![USB settings row](docs/screenshots/03-editor-usb.png)

![Validation message](docs/screenshots/06-editor-validation.png)

I also fixed the password reveal icon getting replaced by the validation error icon — small thing, but it made the password field look broken.

## Multi-select, groups and other cleanups

- `Ctrl`/`Shift`-select several profiles, then use the right-click menu to connect, move them all to a group, or delete.
- Profiles can be dropped onto a group row to move them there.
- Added a **Favorite** action to the single-profile menu (the ★ in the name was already there, but you had to edit the file to set it).
- Profile search is now Unicode case-insensitive (`g_utf8_casefold`), so non-ASCII names behave.
- Drag-and-dropping a `.remmina` file onto the window works with spaces and special characters in the filename.
- Fixed a use-after-free when moving several profiles at once, and a few leaks and teardown-order issues in the editor and message panel.

## Accessibility pass

A lot of Remmina's dialogs are built from `.glade` files, and many controls had no accessible names or keyboard mnemonics. I added accessible names and automatic mnemonics for builder-loaded UI, and fixed the Preferences interactions that came up along the way (Cancel actually restores the backup, changing the colour scheme no longer resets other unsaved preferences).

One side effect I had to fix: the keyboard shortcut buttons in Preferences were showing `ControlR` and `PageUp` instead of `Control_R` and `Page_Up`, because the mnemonic pass ate the underscore. That's fixed too.

![Preferences, General](docs/screenshots/07-preferences-general.png)

![Preferences, Keyboard](docs/screenshots/08-preferences-keyboard.png)

## Building it

Ubuntu 24.04 is what I used. Something like:

```sh
sudo apt install build-essential cmake git pkg-config gettext intltool \
  libgtk-3-dev libglib-2.0-dev libsodium-dev libpcre2-dev libssl-dev libcurl4-openssl-dev \
  freerdp2-dev libusb-1.0-0-dev libssh-dev libvncserver-dev libvte-2.91-dev \
  libspice-client-gtk-3.0-dev libspice-protocol-dev libjson-glib-dev libgcrypt20-dev libgnutls28-dev \
  libsecret-1-dev libcups2-dev libpulse-dev libavcodec-dev libavutil-dev python3-dev \
  libavahi-ui-gtk3-dev libayatana-appindicator3-dev \
  libx11-dev libxext-dev libxi-dev libxcursor-dev libxdamage-dev libxinerama-dev \
  libxrandr-dev libxkbfile-dev libxtst-dev libxv-dev

cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DWITH_FREERDP3=OFF -DWITH_WWW=OFF
cmake --build build -j"$(nproc)"
```

If you don't want to install it system-wide, copy the plugins somewhere Remmina looks:

```sh
mkdir -p ~/.config/remmina/plugins
cp build/plugins/*/*.so ~/.config/remmina/plugins/
./build/src/remmina
```

I build with FreeRDP 2 and without the www plugin (WebKit headers are heavy and I didn't touch that plugin). Use `-DWITH_FREERDP3=ON` if your distro ships FreeRDP 3, and `-DWITH_LIBUSB=OFF` if you don't want the picker.

If you'd rather not build anything, there are prebuilt Ubuntu `.deb` packages on the GitHub **Releases** page: the release workflow builds one per Ubuntu series (amd64 and arm64) from each `v*` tag, along with a source tarball and `SHA256SUMS`. Install with `sudo apt install ./remmina-usbpicker_*.deb`.

## What I tested, and what I didn't

Tested in a VM on Ubuntu 24.04 with FreeRDP 2.11.5 and libusb 1.0.27:

- Building with libusb on and off (the stub path keeps the text field usable).
- The picker's scan, permission-denied message, auto mode, manual values, and saving the `usb=` value into a profile.
- Quick-connect validation and its error icon/tooltip.
- Editor filtering, changed-from-default markers, range validation (Save refuses the bad value).
- Preferences Cancel restoring the previous value, and the keyboard labels.
- Normal-mode profile editing/deleting, and kiosk mode refusing both.

Not tested, because my VM can't do it:

- Actually redirecting a USB device into a live RDP session. The picker side and the FreeRDP argument format are tested; the remote side is FreeRDP's standard `urbdrc` behaviour.
- FreeRDP 3 builds.
- Flatpak, Snap, macOS, FreeBSD.
- Protocol-specific editor dialogs (SFTP, SPICE, etc.) for the accessibility changes.

So if you hit something weird, it's probably in one of those corners.

## License

Same as Remmina: GPL-2.0-or-later. The new USB picker files are © 2026 Younes Daoudi; the rest of the project stays with the Remmina authors.
