#!/bin/sh
# Run a fixture PE through the runtime. The runtime boots the executable baked
# into src/config.h, so stage the fixture under that name and let the existing
# MEW4G_PE_PATH lookup find it. The working directory is left to the caller so
# fixtures still see the same C:\gamedir tree.
set -eu

bin=$1
fixture=$2
shift 2

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
name=$(sed -n 's/^#define MEW4G_EXE "\(.*\)"$/\1/p' "$here/../../src/config.h")
if [ -z "$name" ]; then
    echo "run.sh: MEW4G_EXE not found in src/config.h" >&2
    exit 2
fi

stage=$(mktemp -d "${TMPDIR:-/tmp}/mew4g-fixture.XXXXXX")
xdg_owned=""
if [ -z "${XDG_DATA_HOME:-}" ]; then
    xdg_owned=$(mktemp -d "${TMPDIR:-/tmp}/mew4g-xdg.XXXXXX")
    xdg="$xdg_owned"
else
    xdg="$XDG_DATA_HOME"
fi
trap 'rm -rf "$stage" ${xdg_owned:+"$xdg_owned"}' EXIT HUP INT TERM

mkdir -p "$stage/$(dirname "$name")"
cp "$fixture" "$stage/$name"
# Keep the per-test prefix outside $stage (which is aliased to read-only
# C:\gamedir), and stage plugin.dll at C:\plugin.dll for absolute-path tests.
org=$(sed -n 's/^#define MEW4G_PREF_PATH_ORG "\(.*\)"$/\1/p' "$here/../../src/config.h")
app=$(sed -n 's/^#define MEW4G_PREF_PATH_APP "\(.*\)"$/\1/p' "$here/../../src/config.h")
drive_c="$xdg/${org:-mew4g}/${app:-mew4g}/drive_c"
mkdir -p "$drive_c"
# Fixtures that load plugin.dll by its bare name search the executable's
# directory first, which is the staging directory here.
if [ -f "$here/plugin.dll" ]; then
    cp "$here/plugin.dll" "$stage/plugin.dll"
    cp "$here/plugin.dll" "$drive_c/plugin.dll"
fi
if [ -f "$here/broken.dll" ]; then
    cp "$here/broken.dll" "$stage/broken.dll"
fi
if [ -f "$here/dep.dll" ]; then
    cp "$here/dep.dll" "$stage/dep.dll"
fi
if [ -f "$here/user.dll" ]; then
    cp "$here/user.dll" "$stage/user.dll"
fi

XDG_DATA_HOME="$xdg" MEW4G_PE_PATH="$stage" "$bin" "$@"
