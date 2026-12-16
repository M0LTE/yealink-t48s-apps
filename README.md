# yealink-t48s-apps (moved)

The apps and their feed are now at **[yealink-t4x-linux/yealink-t4x-apps](https://github.com/yealink-t4x-linux/yealink-t4x-apps)**, published at https://yealink-t4x-linux.github.io/yealink-t4x-apps/. The firmware is at [yealink-t4x-linux/yealink-t4x-linux](https://github.com/yealink-t4x-linux/yealink-t4x-linux).

This repository only keeps the old feed addresses working for phones whose firmware has them built in. GitHub Pages does not redirect after a repository is transferred:

- https://m0lte.github.io/yealink-t48s-apps/main/index.json (the official feed)
- https://m0lte.github.io/yealink-t48s-apps/index.json (the same, for older firmware)
- https://m0lte.github.io/yealink-t48s-apps/testing/index.json (the Testing feed)

Every hour, [the mirror workflow](.github/workflows/mirror.yml) copies those indexes from the new site with [tools/mirror.py](tools/mirror.py). It rewrites each package's `url` to its full address on the new site, so the packages themselves are only ever downloaded from there. Firmware with the new address built in does not use this repository. Phones that have updated also read a Testing feed or app source saved under the old address as the new one.

To refresh it at once: `gh workflow run mirror.yml -R M0LTE/yealink-t48s-apps`.

Please do not rename or delete this repository while phones on old firmware are in use.
