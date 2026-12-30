#!/usr/bin/env bash
#
# Build an installable Debian package (.deb) of this Remmina fork.
#
# No root privileges are needed: the project is installed into a staging
# directory and packaged with dpkg-deb. Run this from anywhere; it always
# operates on the repository it lives in.
#
# Quick start:
#   packaging/build-deb.sh                  # RelWithDebInfo .deb for this distro
#   packaging/build-deb.sh --tar            # also emit a .tar.xz of the prefix
#   sudo apt install ./dist/remmina-usbpicker_*.deb
#
# See packaging/README.md for the GitHub release workflow.

set -euo pipefail

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo_root"

die() { printf 'error: %s\n' "$*" >&2; exit 1; }
info() { printf '==> %s\n' "$*"; }

usage() {
	cat <<'EOF'
Usage: packaging/build-deb.sh [options]

Options:
  --version <ver>       Package version (default: project VERSION from CMakeLists.txt)
  --release <n>         Debian revision (default: 1)
  --package-name <n>    Debian package name (default: remmina-usbpicker)
  --prefix <path>       Install prefix baked into the package (default: /usr/local)
  --output <dir>        Where to write the .deb (default: dist)
  --build-dir <dir>     CMake build directory (default: .release-build)
  --jobs <n>            Parallel build jobs (default: nproc)
  --no-strip            Do not strip binaries
  --tar                 Also write a .tar.xz of the staged prefix
  --skip-build          Reuse an existing build directory (must match --prefix)
  --with-www            Build the WWW plugin (requires webkit2gtk dev headers)
  --clean               Remove the build directory before configuring
  -h, --help            Show this help

The package installs under --prefix and coexists with the distribution's
Remmina. Use "--prefix /usr --package-name remmina" for a replacement package;
in that case Conflicts/Replaces against the distribution packages are emitted.
EOF
}

version=""
release="1"
package_name="remmina-usbpicker"
prefix="/usr/local"
outdir="dist"
builddir=".release-build"
jobs="$(nproc)"
strip=1
make_tar=0
skip_build=0
with_www=0
clean=0

while (($#)); do
	case "$1" in
		--version) version=${2:?}; shift 2 ;;
		--release) release=${2:?}; shift 2 ;;
		--package-name) package_name=${2:?}; shift 2 ;;
		--prefix) prefix=${2:?}; shift 2 ;;
		--output) outdir=${2:?}; shift 2 ;;
		--build-dir) builddir=${2:?}; shift 2 ;;
		--jobs) jobs=${2:?}; shift 2 ;;
		--no-strip) strip=0; shift ;;
		--tar) make_tar=1; shift ;;
		--skip-build) skip_build=1; shift ;;
		--with-www) with_www=1; shift ;;
		--clean) clean=1; shift ;;
		-h|--help) usage; exit 0 ;;
		*) die "unknown option: $1 (see --help)" ;;
	esac
done

command -v dpkg-deb >/dev/null 2>&1 || die "dpkg-deb not found; this script targets Debian/Ubuntu"
command -v cmake >/dev/null 2>&1 || die "cmake not found"
[[ "$prefix" = /* ]] || die "--prefix must be an absolute path"

if [[ -z "$version" ]]; then
	version=$(sed -n 's/^[[:space:]]*VERSION[[:space:]]\+\([0-9][0-9.]*\).*/\1/p' CMakeLists.txt | head -n1)
fi
[[ -n "$version" ]] || die "could not determine the project version; pass --version"

arch=$(dpkg --print-architecture)
# shellcheck disable=SC1091
. /etc/os-release
distro_tag="${ID:-linux}${VERSION_ID:-0}"

freerdp_opts=()
if pkg-config --exists freerdp2 2>/dev/null; then
	info "FreeRDP 2 detected"
elif pkg-config --exists freerdp3 2>/dev/null; then
	info "FreeRDP 3 detected"
	freerdp_opts=(-DWITH_FREERDP3=ON)
else
	die "FreeRDP development files not found (install freerdp2-dev or freerdp3-dev)"
fi

if ((clean)); then
	info "Removing $builddir"
	rm -rf -- "$builddir"
fi

if ((skip_build)); then
	[[ -f "$builddir/CMakeCache.txt" ]] || die "$builddir has no CMakeCache.txt; build first"
	configured_prefix=$(sed -n 's/^CMAKE_INSTALL_PREFIX:PATH=//p' "$builddir/CMakeCache.txt")
	[[ "$configured_prefix" = "$prefix" ]] || \
		die "$builddir was configured with prefix '$configured_prefix', not '$prefix'"
	info "Reusing existing build in $builddir"
else
	info "Configuring ($builddir, prefix $prefix)"
	cmake -S . -B "$builddir" \
		-DCMAKE_BUILD_TYPE=RelWithDebInfo \
		-DCMAKE_INSTALL_PREFIX="$prefix" \
		-DWITH_WWW="$([[ $with_www -eq 1 ]] && echo ON || echo OFF)" \
		-DWITH_UPDATE_DESKTOP_DB=OFF \
		-DWITH_ICON_CACHE=OFF \
		"${freerdp_opts[@]}"
	info "Building with $jobs jobs"
	cmake --build "$builddir" -j "$jobs"
fi

stage="$builddir/pkg-root"
info "Staging files into $stage"
rm -rf -- "$stage"
mkdir -p "$stage"
if ((strip)); then
	DESTDIR="$stage" cmake --install "$builddir" --strip
else
	DESTDIR="$stage" cmake --install "$builddir"
fi

[[ -x "$stage$prefix/bin/remmina" ]] || die "staging failed: $stage$prefix/bin/remmina missing"

pkgdir="$stage/DEBIAN"
mkdir -p "$pkgdir"

info "Collecting runtime dependencies"
command -v objdump >/dev/null 2>&1 || die "objdump not found (install binutils)"
libs_file=$(mktemp)
trap 'rm -f "$libs_file"' EXIT
missing_libs=0
while IFS= read -r -d '' file; do
	# Only ELF objects have link-time dependencies.
	[[ "$(head -c4 -- "$file" | od -An -tx1 | tr -d ' \n')" = "7f454c46" ]] || continue
	# Restrict to direct DT_NEEDED entries: dependencies of dependencies are
	# pulled in by their own packages via apt.
	needed=$(objdump -p -- "$file" 2>/dev/null | awk '/^[[:space:]]+NEEDED/ {print $2}')
	[[ -n "$needed" ]] || continue
	while IFS= read -r line; do
		# ldd output is tab-indented.
		line=${line#"${line%%[![:space:]]*}"}
		case "$line" in
			*"not found"*)
				printf 'warning: unresolved library in %s: %s\n' "$file" "$line" >&2
				missing_libs=1
				continue
				;;
			*"=>"*)
				name=${line%% =>*}
				lib=${line#*=> }
				lib=${lib%% (*}
				;;
			/*)
				name=${line%% (*}
				lib=${line%% (*}
				;;
			*)
				continue
				;;
		esac
		[[ -n "$name" && -n "$lib" ]] || continue
		grep -qxF -- "$name" <<<"$needed" || continue
		resolved=$(readlink -f -- "$lib" 2>/dev/null) || continue
		case "$resolved" in
			"$stage"/*) continue ;;
		esac
		pkg=$(dpkg -S "$resolved" 2>/dev/null | head -n1 | cut -d: -f1) || true
		[[ -n "$pkg" ]] && printf '%s\n' "$pkg" >> "$libs_file"
	done < <(ldd "$file" 2>/dev/null || true)
done < <(find "$stage" -type f -print0)

if [[ -s "$libs_file" ]]; then
	depends=$(sort -u "$libs_file" | paste -sd, - | sed 's/,/, /g')
else
	depends="libc6"
fi
((missing_libs == 0)) || info "warning: some libraries could not be resolved (see above)"

installed_size=$(du -sk "$stage" | cut -f1)

if [[ -n "${GITHUB_ACTIONS:-}" ]]; then
	maintainer="Remmina contributors <noreply@users.noreply.github.com>"
else
	git_name=$(git config user.name 2>/dev/null || true)
	git_mail=$(git config user.email 2>/dev/null || true)
	if [[ -n "$git_name" && -n "$git_mail" ]]; then
		maintainer="$git_name <$git_mail>"
	else
		maintainer="Remmina contributors <noreply@remmina.org>"
	fi
fi

info "Writing package metadata"
{
	cat <<EOF
Package: $package_name
Version: ${version}-${release}~${distro_tag}
Architecture: $arch
Maintainer: $maintainer
Installed-Size: $installed_size
Depends: $depends
Section: x11
Priority: optional
Homepage: https://remmina.org
Description: Remmina remote desktop client with USB device redirection picker
 Custom build of Remmina ${version} from the usb-picker feature branch.
 .
 This package contains the remmina client, the built protocol plugins
 (RDP, VNC, SPICE, SSH terminal, EXEC, Python wrapper, secret storage)
 and the RDP USB device picker. The WWW plugin is not included unless the
 package was built with --with-www.
 .
 It installs under ${prefix} and can be used alongside the distribution's
 remmina package. Profiles and configuration are shared with the installed
 Remmina version.
EOF
	if [[ "$package_name" = "remmina" || "$prefix" = "/usr" ]]; then
		cat <<EOF
Conflicts: remmina (<< ${version}), remmina-plugin-rdp, remmina-plugin-vnc, remmina-plugin-spice, remmina-plugin-exec, remmina-plugin-secret, remmina-plugin-xdmcp, remmina-plugin-kwallet, remmina-plugin-x2go
Replaces: remmina (<< ${version}), remmina-plugin-rdp, remmina-plugin-vnc, remmina-plugin-spice, remmina-plugin-exec, remmina-plugin-secret, remmina-plugin-xdmcp, remmina-plugin-kwallet, remmina-plugin-x2go
EOF
	fi
} > "$pkgdir/control"

( cd "$stage" && find . -type f ! -path './DEBIAN/*' -print0 | sort -z | xargs -0 md5sum ) > "$pkgdir/md5sums"

for script in postinst postrm; do
	cat > "$pkgdir/$script" <<EOF
#!/bin/sh
set -e
if [ -d "$prefix/share/icons/hicolor" ] && command -v gtk-update-icon-cache >/dev/null 2>&1; then
	gtk-update-icon-cache -q -t "$prefix/share/icons/hicolor" >/dev/null 2>&1 || true
fi
if [ -d "$prefix/share/mime" ] && command -v update-mime-database >/dev/null 2>&1; then
	update-mime-database "$prefix/share/mime" >/dev/null 2>&1 || true
fi
if [ -d "$prefix/share/applications" ] && command -v update-desktop-database >/dev/null 2>&1; then
	update-desktop-database -q "$prefix/share/applications" >/dev/null 2>&1 || true
fi
exit 0
EOF
	chmod 0755 "$pkgdir/$script"
done

mkdir -p "$outdir"
deb="$outdir/${package_name}_${version}-${release}~${distro_tag}_${arch}.deb"
info "Building $deb"
dpkg-deb --root-owner-group -Zxz --build "$stage" "$deb" >/dev/null

artifacts=("$deb")
if ((make_tar)); then
	tarball="$outdir/${package_name}_${version}~${distro_tag}_${arch}.tar.xz"
	info "Building $tarball"
	tar -C "$stage" --exclude=./DEBIAN -cJf "$tarball" .
	artifacts+=("$tarball")
fi

printf '\nArtifacts:\n'
for artifact in "${artifacts[@]}"; do
	printf '  %s (%s)\n' "$artifact" "$(du -h "$artifact" | cut -f1)"
done
printf '\nInstall with:\n  sudo apt install %s\n' "$(realpath -m -- "$deb")"
printf 'Remove with:\n  sudo apt remove %s\n' "$package_name"
