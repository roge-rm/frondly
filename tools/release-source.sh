#!/bin/sh
set -eu
umask 022

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
    printf 'Usage: %s OUTPUT.tar.xz FROND_REPO [FRONDLY_REF]\n' "$0" >&2
    exit 2
fi

root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
output=$(realpath -m -- "$1")
frond=$(realpath -- "$2")
commit=$(git -C "$root" rev-parse --verify --end-of-options "${3:-HEAD}^{commit}")
version=$(git -C "$root" show "$commit:CMakeLists.txt" |
    sed -n 's/^project(Frondly VERSION \([0-9][0-9.]*\) .*/\1/p')
if ! printf '%s\n' "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$'; then
    printf 'Could not read the Frondly version.\n' >&2
    exit 1
fi
revision=$(git -C "$root" show "$commit:frond-revision")
if ! printf '%s\n' "$revision" | grep -Eq '^[0-9a-f]{40}$'; then
    printf 'Invalid Frond revision.\n' >&2
    exit 1
fi
timestamp=$(git -C "$root" show --no-patch --format=%ct "$commit")

stage=$(mktemp -d)
compressed=''
trap 'rm -rf -- "$stage"; if [ -n "$compressed" ]; then rm -f -- "$compressed"; fi' EXIT
prefix="frondly-$version"

set -- CMakeLists.txt LICENSE README.md frond-revision assets cmake src tests \
    tools/fetch-frond.sh tools/onenote tools/release-source.sh
for folder in docs packaging; do
    if git -C "$root" cat-file -e "$commit:$folder" 2>/dev/null; then set -- "$@" "$folder"; fi
done
git -C "$root" archive --format=tar --prefix="$prefix/" --output="$stage/frondly.tar" "$commit" -- "$@"
tar -xf "$stage/frondly.tar" -C "$stage"

git -C "$frond" archive --format=tar --output="$stage/frond.tar" "$revision" -- \
    LICENSE Makefile core/src/Makefile.host core/src/uarm/maemo-codecs.mk \
    core/src/common/Wipe.h core/src/common/modem/HayesModem.h \
    core/src/common/modem/PppServer.cpp core/src/common/modem/PppServer.h \
    core/src/common/net/CableLink.h core/src/common/net/SerialSyncLink.cpp core/src/common/net/SerialSyncLink.h \
    core/src/common/net/IpNetwork.h core/src/common/net/LegacySyncLink.cpp core/src/common/net/LegacySyncLink.h \
    core/src/common/net/NetSyncWakeup.h core/src/common/net/SlirpPoll.h core/src/common/net/TcpRefusal.h \
    core/src/common/device core/src/common/plp \
    core/src/common/sync core/src/common/storage/NoReplace.h core/src/common/winshim \
    core/src/common/zip installer-shims \
    desktop/InstallerRunner.cpp desktop/InstallerRunner.h desktop/SyncFiles.cpp desktop/SyncFiles.h \
    desktop/SyncWindow.cpp desktop/SyncWindow.h \
    licences/sqlite-PUBLIC-DOMAIN licences/synce-LICENSE licences/zip-UNLICENSE \
    tools/build-wince-autorun.py licences/arduinojson-LICENSE

vendor="$stage/$prefix/upstream/frond"
mkdir -p "$vendor"
tar -xf "$stage/frond.tar" -C "$vendor"
printf '%s\n' "$revision" > "$vendor/.frond-revision"

compressed=$(mktemp "$output.tmp.XXXXXX")
LC_ALL=C tar -C "$stage" --sort=name --mtime="@$timestamp" --owner=0 --group=0 --numeric-owner \
    -cJf "$compressed" "$prefix"
chmod 644 "$compressed"
mv -T -- "$compressed" "$output"
