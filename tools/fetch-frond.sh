#!/bin/sh
set -eu

# Pass a local Frond repository to use its copy of the pinned revision.
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
revision=$(cat "$root/frond-revision")
upstream="$root/upstream"
destination="$upstream/frond"

if [ -f "$destination/.frond-revision" ] &&
   [ "$(cat "$destination/.frond-revision")" = "$revision" ]; then
    exit 0
fi

mkdir -p "$upstream"
stage=$(mktemp -d "$upstream/.frond.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
if [ "$#" -eq 0 ]; then
    git init -q --bare "$stage/repo"
    git -C "$stage/repo" fetch --depth=1 https://github.com/roge-rm/frond.git "$revision"
    repository="$stage/repo"
else
    repository="$1"
fi

git -C "$repository" archive --format=tar --output="$stage/source.tar" "$revision"
mkdir "$stage/source"
tar -xmf "$stage/source.tar" -C "$stage/source"
printf '%s\n' "$revision" > "$stage/source/.frond-revision"

if [ -e "$destination" ]; then
    if [ ! -f "$destination/.frond-revision" ]; then
        printf '%s\n' "Move $destination before fetching Frond." >&2
        exit 1
    fi
    mv "$destination" "$stage/previous"
fi
if ! mv "$stage/source" "$destination"; then
    if [ -d "$stage/previous" ]; then
        mv "$stage/previous" "$destination"
    fi
    exit 1
fi
