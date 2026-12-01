#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# channels.sh OUT: the published site, both channels, in OUT. Run by CI after
# `make feed` on main or testing, with T48_SDK set. Each branch is built with its
# channel's SDK: T48_SDK_STABLE for main, T48_SDK_TESTING for testing (CI sets
# both); either unset means T48_SDK.
#   OUT/main/       the stable feed, from main: the phone's default
#   OUT/            the same again, for firmware that has the old default
#                   address built in. Kept for good: phones are not all updated
#   OUT/testing/    the Testing feed, from testing: added on the phone by hand
# The branch CI is on is already built in site/; the other is built here from a
# worktree. With no testing branch there is no Testing feed. README.md says how
# an app moves from testing to main.
set -eu
out=$1
here=${GITHUB_REF_NAME:-$(git rev-parse --abbrev-ref HEAD)}
rm -rf "$out"
mkdir -p "$out"
for b in main testing; do
    if [ "$b" = "$here" ]; then
        src=site
    else
        if ! git fetch -q --depth=1 origin "+refs/heads/$b:refs/remotes/origin/$b"; then
            [ "$b" = main ] && { echo "no main branch" >&2; exit 1; }
            echo "no $b branch: no $b feed"
            continue
        fi
        wt=$(mktemp -d)/$b
        git worktree add -q --detach "$wt" "origin/$b"
        if [ "$b" = main ]; then sdk=${T48_SDK_STABLE:-$T48_SDK}; else sdk=${T48_SDK_TESTING:-$T48_SDK}; fi
        make -C "$wt" T48_SDK="$sdk" feed
        src=$wt/site
    fi
    cp -r "$src" "$out/$b"
done
cp -r "$out/main/." "$out/"
# the pages for people say which channel they are, whichever branch built them
t=no
[ -d "$out/testing" ] && t=yes
tools/feed-page.py "$out" stable "" $t > "$out/index.html"
tools/feed-page.py "$out/main" stable ../ $t > "$out/main/index.html"
[ $t = no ] || tools/feed-page.py "$out/testing" testing ../ yes > "$out/testing/index.html"
