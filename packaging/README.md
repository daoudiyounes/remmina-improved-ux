# Building installable release packages

This directory produces a Debian/Ubuntu `.deb` so users do not have to compile
Remmina themselves. No root privileges are required to build.

## Local build

```bash
# One-time build dependencies (Ubuntu 24.04; adapt package names per release):
sudo apt-get install -y build-essential cmake pkg-config gettext intltool python3-dev \
  libglib2.0-dev libgtk-3-dev libsodium-dev libpcre2-dev libssl-dev \
  libgcrypt20-dev libgnutls28-dev libsecret-1-dev libjson-glib-dev \
  libcurl4-openssl-dev freerdp2-dev libusb-1.0-0-dev libssh-dev \
  libvncserver-dev libvte-2.91-dev libspice-client-gtk-3.0-dev \
  libspice-protocol-dev libcups2-dev libpulse-dev libavcodec-dev \
  libavutil-dev libavahi-ui-gtk3-dev libayatana-appindicator3-dev \
  libx11-dev libxext-dev libxi-dev libxcursor-dev libxdamage-dev \
  libxinerama-dev libxrandr-dev libxkbfile-dev libxtst-dev libxv-dev

# Build the package
packaging/build-deb.sh

# Install it
sudo apt install ./dist/remmina-usbpicker_*.deb
```

The script builds with `RelWithDebInfo`, strips binaries (`--no-strip` keeps
them), and auto-detects FreeRDP 2 or 3. It stages the install tree with
`DESTDIR` and packages it with `dpkg-deb`, so it never writes outside the
repository.

## Options

| Option | Default | Meaning |
| --- | --- | --- |
| `--version` | project version from `CMakeLists.txt` | package version |
| `--release` | `1` | Debian revision |
| `--package-name` | `remmina-usbpicker` | package name |
| `--prefix` | `/usr/local` | install prefix baked into the package |
| `--output` | `dist` | artifact directory |
| `--build-dir` | `.release-build` | CMake build directory |
| `--tar` | off | also emit a `.tar.xz` of the staged prefix |
| `--with-www` | off | build the WWW plugin (needs webkit2gtk dev headers) |
| `--skip-build` | off | package an existing build directory |
| `--clean` | off | wipe the build directory first |

Artifact name: `remmina-usbpicker_<version>-<revision>~<distro><version>_<arch>.deb`,
e.g. `remmina-usbpicker_1.4.44-1~ubuntu24.04_amd64.deb`.

## What goes into the package

- `/usr/local/bin/remmina`
- the core split (`remmina-gnome`, desktop files, icons, MIME types, man page,
  translations)
- protocol plugins under `/usr/local/lib/remmina/plugins`: RDP, VNC, SPICE,
  EXEC, Python wrapper, secret storage
- the libusb-based USB device picker (built in whenever libusb headers are
  present)

Not included: the WWW plugin (unless `--with-www`), the X2Go/KWallet/XDMCP/NX
plugins (disabled upstream by default). Runtime dependencies are derived from
the linked binaries with `dpkg -S`, so they match the build distribution.

## Coexistence with the distribution Remmina

The package name is intentionally **not** `remmina`, so it does not replace the
distro package. It installs only under `/usr/local`; `/usr/local/bin` precedes
`/usr/bin` in PATH and `/usr/local/share/applications` overrides the distro
desktop file, so this build is the one that launches. Profiles and preferences
are shared (`~/.local/share/remmina`, `~/.config/remmina`).

Caveat: Remmina is a single-instance GApplication. If the distro Remmina is
already running, starting this build forwards to that instance. Close the
running Remmina before launching the package for the first time.

Uninstall with `sudo apt remove remmina-usbpicker`.

For a full replacement package instead, use
`--package-name remmina --prefix /usr`; that variant declares
`Conflicts`/`Replaces` against the distro Remmina and plugin packages.

## Publishing a release on GitHub

1. Push this repository to GitHub (a fork is fine) and make sure the branch
   containing `.github/workflows/release.yml` and `packaging/` is on the
   default branch.
2. In **Settings → Actions → General**, allow the workflow token to
   **Read and write** contents (needed to create a release).
3. Push a tag. Upstream already uses tags such as `v1.4.44`, so pick a
   fork-specific name; otherwise you would push the upstream tag and release
   the wrong commit:

   ```bash
   git tag v1.4.44-improved-ux
   git push github v1.4.44-improved-ux
   ```

The `Release` workflow then builds one `.deb` per matrix entry and attaches
everything plus `SHA256SUMS` and a source tarball (`remmina-<tag>-src.tar.gz`)
to a GitHub Release created from the tag. It can also be started manually with
`workflow_dispatch` and an existing tag.

## What "all versions" means

The official Remmina project does **not** publish binaries on its GitLab
release page — releases contain source archives only. Users install Remmina
from distribution channels:

| Channel | Official mechanism | In this fork |
| --- | --- | --- |
| Ubuntu (deb) | Launchpad PPA, one build per Ubuntu series, several architectures | GitHub workflow builds debs for Ubuntu 20.04–26.10 |
| Flatpak | Flathub, built from `flatpak/org.remmina.Remmina.json` | not built (manifest tracks upstream `master`; see below) |
| Snap | Snap Store, built with `snapcraft remote-build` on Launchpad | not built (needs Launchpad/Store credentials) |
| Fedora/openSUSE/Arch | distribution maintainers build from source | not built |

The release workflow's matrix is:

| Ubuntu | amd64 | arm64 |
| --- | --- | --- |
| 20.04 focal (EOL) | best effort | — |
| 22.04 jammy | yes | best effort |
| 24.04 noble | yes | best effort |
| 26.04 resolute | best effort (FreeRDP 3) | best effort |
| 26.10 stonking | best effort | — |

Notes:

- EOL series are fetched from `old-releases.ubuntu.com` by the workflow.
- arm64 jobs use GitHub's `ubuntu-24.04-arm` runners, which require a public
  repository; drop those matrix entries if your fork is private.
- Every series beyond 24.04 amd64 is marked `continue-on-error`: a failure
  there does not block publishing, and the release simply contains fewer debs.
- The official PPA additionally builds armhf/i386/ppc64el/riscv64/s390x.
  Those need QEMU or Launchpad; they are intentionally out of scope here.

### Flatpak and Snap

Both manifests are in the tree, but neither produces a bundle of *this fork*
as-is:

- `flatpak/org.remmina.Remmina.json` builds `gitlab.com/Remmina/Remmina.git`
  `master`, so a bundle from it would be stock Remmina. To ship this fork you
  would point the `remmina` module source at your GitHub tag first, then run
  `flatpak-builder` + `flatpak build-bundle` (the manifest already enables
  `--device=all` and builds libusb).
- `snap/snapcraft.yaml` is complete (including `raw-usb`), and upstream CI
  builds it with `snapcraft remote-build`, which needs Launchpad credentials.
  For a fork, publishing to the Snap Store also requires store credentials.

## Limitations to state in the release notes

- Packages are **amd64 or arm64** and only install on the Ubuntu release they
  were built on (glibc and library versions are distribution-specific).
- Packages are **unsigned** (no repository/GPG key). Users install them with
  `apt install ./file.deb`, which asks them to accept untrusted local packages.
- The USB picker's redirection path has been verified against FreeRDP's
  argument parser but not against physical USB hardware in this repository's
  build environment; ask users to report device-specific results.
- The WWW plugin is absent unless built with `--with-www` and webkit headers.
