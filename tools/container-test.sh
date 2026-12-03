#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later

## @file
## @brief Build and test Geeqie headlessly in a Linux container
##
## Runs the Meson test suites under Xvfb inside a Podman container, so that
## no windows open in the user's session. Works on macOS (through
## `podman machine`) as well as on Linux.
##
## Usage: tools/container-test.sh [meson test args...]
##
## The environment variable DISTRO selects the container image: \n
## ubuntu (default) mirrors the upstream CI job "Check-Build-Most-Options" \n
## debian uses Debian testing for an early look at newer packages \n
##
## Each distribution builds into its own build-linux-<distro> directory in the
## source tree. Set REBUILD_IMAGE=1 to rebuild the container image, for
## example to pick up distribution updates.
##

set -e

distro=${DISTRO:-ubuntu}
image=geeqie-test-$distro
script_dir=$(cd "$(dirname "$0")" && pwd)
src_dir=$(cd "$script_dir/.." && pwd)
containerfile=$script_dir/container/Containerfile.$distro

if [ ! -f "$containerfile" ]
then
	printf 'Unknown DISTRO: %s\n' "$distro" >&2
	exit 1
fi

if [ -z "$(command -v podman)" ]
then
	printf '%s\n' "podman is not installed" >&2
	exit 1
fi

if [ -n "$REBUILD_IMAGE" ] || ! podman image exists "$image"
then
	podman build --pull=newer --tag "$image" --file "$containerfile" "$script_dir/container"
fi

# --userns=keep-id: files created in the source tree belong to the caller,
#   and the tests do not run as root.
# GITHUB_WORKSPACE: makes the tests behave as in upstream CI, for example the
#   ancillary-files check runs gtk4-builder-tool under xvfb-run.
# HOME: keeps files such as ~/.dbus out of the source tree.
# seccomp, label and unmask: glycin (gdk-pixbuf's loader backend) sandboxes
#   decoders with bwrap, which needs nested namespaces and an unmasked /proc.
podman run --rm --userns=keep-id \
	--security-opt seccomp=unconfined --security-opt label=disable --security-opt unmask=ALL \
	--volume "$src_dir:/src" --workdir /src \
	--env BUILD_DIR="build-linux-$distro" \
	--env GITHUB_WORKSPACE=/src \
	--env HOME=/tmp \
	"$image" sh -c '
		set -e
		if [ ! -f "$BUILD_DIR/build.ninja" ]
		then
			meson setup "$BUILD_DIR" -Dunit_tests=enabled
		fi
		ninja -C "$BUILD_DIR"
		meson test -C "$BUILD_DIR" --print-errorlogs "$@"
	' sh "$@"
