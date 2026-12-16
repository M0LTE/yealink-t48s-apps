#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""mirror.py OUT: the old feed addresses' site, in OUT.

Phones on firmware from before the move to the yealink-t4x-linux organisation have
https://m0lte.github.io/yealink-t48s-apps/main/index.json (or, older still, the
root index.json) built in, and GitHub Pages does not redirect after a transfer. This
copies each index from the new site and makes every package's "url" absolute on the
new site, so the phone downloads the packages from there: every firmware takes an
absolute "url" (shell/pkg.c). Only the indexes live here; the packages never do.
"""
import json
import os
import sys
import urllib.request

NEW = "https://yealink-t4x-linux.github.io/yealink-t4x-apps/"
# path here and on the new site; testing is optional (no testing branch, no feed)
FEEDS = [("index.json", True), ("main/index.json", True), ("testing/index.json", False)]


def fetch(url):
    req = urllib.request.Request(url, headers={"User-Agent": "yealink-t48s-apps-mirror"})
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def absolute(feed, base):
    if feed.get("feed") != 1 or not isinstance(feed.get("apps"), list):
        raise ValueError("not an app feed")
    for app in feed["apps"]:
        u = app.get("url")
        if not isinstance(u, str) or not u:
            raise ValueError(f"app {app.get('id')!r} has no url")
        if "://" not in u:
            app["url"] = base + u
    return feed


def main(out):
    for path, required in FEEDS:
        url = NEW + path
        try:
            feed = json.loads(fetch(url))
        except urllib.error.HTTPError as e:
            if e.code == 404 and not required:
                print(f"{path}: none on the new site, skipped")
                continue
            raise
        base = url.rsplit("/", 1)[0] + "/"
        feed = absolute(feed, base)
        dest = os.path.join(out, path)
        os.makedirs(os.path.dirname(dest) or out, exist_ok=True)
        with open(dest, "w", encoding="utf-8") as f:
            json.dump(feed, f, indent=2)
            f.write("\n")
        print(f"{path}: {len(feed['apps'])} apps, generated {feed.get('generated')}")
    # people who open the old address in a browser go to the new one
    page = ('<!DOCTYPE html><meta charset="utf-8"><title>Moved</title>'
            f'<meta http-equiv="refresh" content="0; url={NEW}">'
            f'<p>The T48S app feed has moved to <a href="{NEW}">{NEW}</a>.</p>\n')
    for d in ("", "main", "testing"):
        if os.path.isdir(os.path.join(out, d)):
            with open(os.path.join(out, d, "index.html"), "w", encoding="utf-8") as f:
                f.write(page)


if __name__ == "__main__":
    main(sys.argv[1])
