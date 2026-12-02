# Cameras

Up to four network cameras on the phone's screen, as tiles or one at a time on the whole screen. Each camera is shown by fetching its JPEG picture address again and again: a snapshot, not a video stream, so it works with any camera that has one (most ONVIF cameras do, as do Reolink, Hikvision and Dahua).

![four cameras, one refusing](screenshots/tiles.png)
![one camera on the whole screen](screenshots/full.png)

## Settings

The addresses are long, so they are easiest to paste in on the phone's web page (Apps, Cameras, Settings). They can also be typed on the phone, with its keyboard, in Settings, App settings, Cameras.

| Setting | Default | |
|---|---|---|
| `cam1_name` to `cam4_name` | `Camera 1` to `Camera 4` | what the screen calls each camera |
| `cam1_url` to `cam4_url` | empty | each camera's picture address: a URL that answers with a JPEG. A camera with none is left out |
| `interval` | `1000` | one camera on the whole screen: a new picture every this many milliseconds, 100 or more. 125 asks for 8 a second |
| `interval_tiles` | `1000` | the same for each camera in the tiles, where four share the phone's processor |
| `fill` | off | fill each box, cutting the edges off the picture, rather than showing all of it with black bars |

An address can be `http://` or `https://`, with a login in it as `http://user:password@host/path` (Basic or Digest, whichever the camera asks for), or the login in its query as Reolink's are:

```
https://192.168.1.75/cgi-bin/api.cgi?cmd=Snap&channel=0&rs=abc123&user=admin&password=secret
```

Passwords are kept as the rest of the setting is, in plain text. Over `https://` the camera's certificate is not checked: cameras on a home network make their own.

## Use

- **Tiles:** one box per camera. Touch one, or pick it with the arrows and press OK, to have it on the whole screen. A lamp by each name: green, pictures coming; red, the last fetch failed (why is written over the picture); amber, waiting for the first.
- **The whole screen:** a touch or OK shows the camera's name, how often it is asked, how many pictures a second are coming, and the picture's own size, for 5 seconds. Previous, Tiles and Next (or left and right) move about. X goes back to the tiles, and from the tiles X closes the app.
- **On a T46S** the same with the arrows, OK and X, on its own 480 x 272 screen.

Only the cameras on the screen are fetched: on the whole screen, just the one. Each keeps its connection open between pictures, and nothing is fetched while the app is off the screen.

![on a T46S](screenshots/t46s-tiles.png)
![one camera on a T46S](screenshots/t46s-full.png)
![no cameras set](screenshots/none.png)

## How fast

Measured on a T48S, the whole screen, a camera over `https://` on the same network with the connection kept open:

| The camera's picture | Fetched | Decoded and fitted | On the screen |
|---|---|---|---|
| 640 x 360, 21 kB | 21 ms | 71 ms | 7.8 a second with `interval` 125 |
| 1920 x 1080, 82 kB (from a file) | | about 600 ms | 1.6 a second |

The phone's processor decodes the pictures, and a big one takes time: four tiles of large pictures fill it. Ask the camera for a small picture where it can make one: some take a size in the address (Reolink's API lists `width` and `height` for `cmd=Snap`), and a camera's second (sub) stream often has its own snapshot address. A camera that closes the connection after each picture costs about 100 ms more for each, for the new TLS handshake.

`make bench` builds `build/arm/cameras-bench`. Copy it to the phone and run `cameras-bench URL [COUNT]` there over SSH to time one camera: each fetch and decode, and the rate one after another.

## What it fetches

Only the addresses in its settings, while it is on the screen.

## Tests

`make check` runs three sets in the simulator:

- `tests/`: no cameras set.
- `tests/pictures`: four cameras, from files and from a small web server the test starts, one refusing.
- `tests/small`: four cameras from files on a T46S's screen, one of them a grey 4:3 picture.

The test pictures are drawings made for these tests.

## Licence

AGPL-3.0-or-later, except `tjpgd/`: TJpgDec R0.03 by ChaN, the JPEG decoder, under its own licence (in the head of [tjpgd/tjpgd.c](tjpgd/tjpgd.c)), unchanged but for its settings in `tjpgdcnf.h` (a 4 kB input buffer, the fastest decoding).
