# Jellyfin for tinkerglass

A [Jellyfin](https://jellyfin.org) client mod for DJI Goggles 3 with
[tinkerglass](https://github.com/tinkerglass-org/tinkerglass). It signs in to a server, shows
the libraries on the goggles' screen and plays films and episodes. The goggles' buttons pause,
seek and set the volume. The sound goes to Bluetooth headphones or a speaker.

The mod is in development (maturity: alpha). "Validation" says what ran on hardware.

Mod ID: `skermiebrotech_jellyfin`. Licence: AGPL-3.0-or-later.

## Contents

- [Requirements](#requirements)
- [Set-up](#set-up)
- [Use](#use)
- [Limits](#limits)
- [How it works](#how-it-works)
- [Development](#development)
- [Validation](#validation)
- [Sound: bench findings](#sound-bench-findings-firmware-01001600)
- [Open items](#open-items)

## Requirements

- The Network mod (`network`, 0.3 or later), joined to the network of the server. This mod does
  not start the link.
- A Jellyfin server that the goggles reach by plain HTTP, with Quick Connect on in its
  dashboard.
- Bluetooth headphones or a speaker for the sound. The goggles have no other sound output that
  works (see the bench findings).

## Set-up

1. Set `server` on the mod's page: the address of the server, for example `192.168.1.10:8096`.
2. Use **Test connection** (menu action and page button). The page shows the server's name and
   version, and the state of a saved sign-in.
3. Use **Sign in**. The page shows a code. Enter it in another Jellyfin client (your user menu,
   Quick Connect) within 5 minutes. **Sign out** removes the sign-in.
4. Open **Jellyfin** in the tinkerglass menu, go to **Speaker** and switch Bluetooth on. Search,
   and choose your headphones. The mod pairs with them and keeps them as the speaker.

The setting `speaker` holds the Bluetooth address of a paired speaker. The speaker chosen on the
Speaker page comes first; "Use no speaker" there means no sound.

## Use

### Library

- **Continue**: the items that you did not finish.
- One page for each library of the server, with its folders, series and seasons.
- Two views, a grid and a list. The grid is the default: 8 covers in a line and 3 lines on the
  screen, with a bar for an item in progress and a mark for a watched one. "View" at the top
  changes the view, and the mod keeps the choice.
- A list shows 100 items; "Next page" shows the next 100.
- OK on a film or an episode plays it. An item with a saved position asks first: resume, or
  from the start. After the film the library comes back.
- Up and Down move, OK opens, Back or Left goes up one level, a long Back closes.
- **Speaker**: switches Bluetooth on, searches, pairs, and keeps the speaker. "Forget this
  device" removes a pairing.

### While a film plays

| Button | Effect |
|---|---|
| OK | pause and play |
| Left, Right | 10 s back, 30 s on; after three steps in one direction each further step is 5 minutes |
| Up, Down | volume, in steps of 5 % |
| Back | stop |

- Seek steps add up. The film moves 0.8 s after the last step, or at once with OK.
- A bar at the foot of the screen shows the cover, the title, the position and the length. It
  shows for 4 s after a button and all the time in the pause.
- The bar shows the volume for 2 s after a change. The mod keeps the volume for the next film.
- When the server has trickplay pictures for the item, a seek shows the picture of its target
  above the bar.
- While the bar shows, the goggles' own indicators (battery, storage, messages) show too.

### Buttons on the speaker

- Play and pause on the speaker pause and play the film.
- Next and previous are a step on and a step back.
- The speaker's volume control and Up and Down on the goggles change the same volume.

### Themes

The library and the bar use the platform's UI toolkit and read the palette that a theme mod
(Themes) publishes: its colours, square corners, raised edges and its slider shape. A change of
theme shows at once. Without a theme mod they have the console's stock look.

## Limits

- Plain HTTP only: the SDK has no TLS. The access token is kept in plain text in the mod's data
  folder (`session`, mode 0600) and goes over the network unencrypted. Use the mod on a network
  that you trust.
- Video: H.264 only, at most 1920x1088, progressive, access units of at most 1 MiB. A picture
  smaller than the panel shows 1:1 in the centre; there is no scaling.
- The last pictures that the decoder holds for reordering are not shown at the end of a stream.
- A seek takes 5 to 6 s with a stream that the server transcodes (see "Seek").
- A 23.976 Hz film runs 4.4 % faster, and the pitch of its sound is higher by that part (see
  "Video path").
- No search, no subtitles, no choice of the audio track, no automatic next episode.

## How it works

### Video path

The stream goes from the HTTP client to the demultiplexer, and each H.264 access unit goes to
the goggles' hardware decoder at the time of its decode timestamp. The decoder puts the pictures
on the VIDEO0 plane without a copy. The player takes core.display's GUI lease while it plays, so
the UI is hidden. The lease keeps all six buttons for the player: without that, a press with
the bar on the screen also opened the goggles' own menu over the film.

Timing:

- The player collects 1.5 s of data before the first picture and after a stall.
- The decoder releases reordered pictures (B-frames) in groups. The video output holds each
  picture until its presentation time, 200 ms after the decode time of its unit. Without this,
  half of the intervals between pictures were under 10 ms or over 70 ms.
- The panel runs at 100.08 Hz. The player changes the speed, by at most 5 %, so that a picture
  lasts a whole number of refreshes (as Kodi's "sync playback to display" does): a 23.976 Hz
  film runs 4.4 % faster, each picture for 4 refreshes. The position that the player reports to
  the server is the stream's. The sound is converted by the same factor, so its pitch is higher
  by that part (0.7 semitones for such a film).
- The presentation times are not locked to the panel's vertical sync.

The decoder and display code in `src/vid` is PC Display's (see `src/vid/README.md`). On this
firmware the decoder cannot be closed, so the player ends its process after one stream.

### Sound path

One thread reads the stream and puts the units in a queue (4 MiB, about 4 s of film). The
caller's thread shows the pictures. A third thread plays the sound:

- The server sends AAC, stereo, 48 kHz. The firmware's AAC decoder (`libAACdec.so`, the FDK
  decoder) makes PCM of each ADTS frame. Only the library's public interface is used.
- The clock of the pictures is the time base. Each AAC frame gets the time of the picture with
  its timestamp. A packet goes out earlier than that by the speaker's delay: the value that the
  speaker reports (AVDTP delay report), else 150 ms.
- A cubic rate converter changes the rate for the fitted speed and for a speaker that takes
  44.1 kHz only. Errors under 80 ms go away by a rate change of at most 0.5 %; a larger error
  starts the timing anew (frames whose time is over are left out).
- The firmware's SBC encoder (`libsbc.so`) makes joint stereo frames, bit pool 51 at 48 kHz.
- `src/dev/aout_bt.c` is an A2DP source of its own: AVDTP over two L2CAP channels. It answers
  the speaker's own questions and reads its delay report.
- The stream starts with the first packet and starts again after the speaker suspended it:
  AirPods Pro suspend a stream that is silent for 3 s.
- After a gap in the sound of more than 0.5 s (a pause, a seek) the player suspends the stream
  and starts it again before the next packet. Without that, AirPods Pro stayed silent after the
  first pause while the packets went out.
- When the speaker does not answer, or the link goes during a film, the pictures play on
  without sound.

### Media buttons and volume

- Before the stream is set up, the player opens an L2CAP channel to the speaker (AVCTP, PSM
  0x17) and is the AVRCP target on it (`src/avrcp.c`). It accepts the pass-through commands
  play, pause, stop, forward, backward, volume up and volume down. It tells the play state to a
  speaker that asks for it (capabilities, play status, the "playback status changed" event),
  and it gives the title.
- "Play" while the film plays is a pause, for a speaker that does not follow the state. "Pause"
  in a pause does nothing, because headphones send it when they come off the ear.
- The player asks the speaker to report its volume (the "volume changed" event of AVRCP
  absolute volume). A speaker that answers sets the loudness itself: the player sends it the
  volume (`SetAbsoluteVolume`) and leaves the samples whole, and a change on the speaker comes
  back and shows in the bar.
- For a speaker that refuses, the volume is a gain on the decoded samples, before the SBC
  encoder (the square of the percentage, so that equal steps sound equal).
- A speaker has one such channel, and the first one counts. The firmware's daemon listens on
  that PSM too: AirPods Pro opened the channel to it some time after the stream started, the
  daemon made key events of the buttons, and the player's later connection was refused. So the
  mod starts the daemon without its AVRCP part (`bt_daemon_off`), and the player connects
  first.
- When a daemon that runs already has the channel all the same, the player reads its key
  events (an input device with the bus type Bluetooth). Each button is then play or pause, and
  the speaker's own volume does not work.

### Bluetooth start

The firmware has BlueZ 5.37 and its tools, but starts none of them. "Switch Bluetooth on" starts
what does not run yet (values in `contract.json`, `bt_*`):

1. `insmod` of the radio's serial driver, when `/dev/ttyBT0` is not there.
2. `hciattach -n /dev/ttyBT0 sprd 3000000`, until the adapter `hci0` is there.
3. `dbus-daemon` as a system bus on `/dev/socket/dbus`. The mod binds the socket and gives it
   to the daemon in `ANDROID_SOCKET_dbus`, as Android's init does for a service; the daemon's
   configuration is written to the mod's run folder.
4. `bluetoothd-main -n -P avrcp`, until the adapter is on the bus; then the adapter is switched
   on. The daemon gets `CHARSET=UTF-8`: an option with a value makes GLib convert it, and the
   firmware has no converter from its default character set, so the daemon ended at once.

These programs run on after the library closes, until the goggles restart: the player's own
A2DP link needs the radio, and the daemon keeps the pairing keys (`/data/misc/bluetooth`). The
mod does not stop them. The player itself starts nothing: without a running radio a film plays
without sound. The daemon is needed only for the pairing and because it gives the kernel the
link key.

The D-Bus calls (search for classic Bluetooth devices, device list, pair, trust, remove) go
through the firmware's `libdbus.so`, loaded at run time.

Do not stop the daemon by hand while the radio is up. On firmware 01.00.1600 its L2CAP
listeners stayed in the kernel after the process was gone, the next daemon could not bind them
("Address already in use"), and only a restart of the goggles cleared that.

### Seek

A seek does not move in the stream: the server makes a new one. The player asks for the stream
from the new position (`startTimeTicks`, a new play session) and gives it to the same decoder:
the new stream starts with a keyframe of the same size. The timestamps that the decoder gets
rise across the seek (an offset for each stream), so the output finds each picture's own time.
The picture clock starts again with a shorter lead (`seek_lead_ms`), and the sound starts its
timing again from it. A thread of its own stops the server's old transcoder and reports the
position. A load icon shows in the middle of the picture during the wait.

Measured on the goggles with a real server (a film that the server transcodes):

| | Request to picture | Parts |
|---|---|---|
| First version | 7.6 to 8.9 s | the stop of the old transcoder and the report before the request: 0.8 to 1.8 s; the server's start of the new stream: 4.3 to 5.6 s; lead: 1.5 s |
| Now | 5.3 to 5.9 s | the rest is the server's time |

### Pictures and load icons

The server sends an item's pictures as PNG (`/Items/<id>/Images/Primary` and `Backdrop`, with
`maxWidth`, `maxHeight`, `format=Png`). `src/png.c` decodes them with an inflate of its own: the
firmware's zlib is not among the libraries that a mod may load.

- A film starts behind a load screen: the backdrop on the whole screen, darkened, with the load
  icon and the title. It stays until the first picture is on the screen. An episode without a
  backdrop gets its series' one; without any, the screen has the card's colour.
- The mod draws the grid inside the toolkit's pane.
- In the list, each row has its cover at the left. The toolkit has no picture in a row and does
  not say where it drew the rows, so the library finds the row tiles on the canvas and puts
  spaces before a row's text. With a theme whose rows are not tiles of that height, the rows
  have no covers.
- One cover is read between two looks at the buttons.
- Trickplay: the item's `Trickplay` field says what the server has (the library's option for it
  is off by default on the server). The sheets are JPEG:
  `/Videos/<id>/Trickplay/<width>/<sheet>.jpg`. `src/jpg.c` is a baseline JPEG decoder that
  decodes one rectangle, so one picture of a sheet costs little. A thread of its own reads the
  sheet and decodes.
- Each wait has the load icon: a list or the libraries from the server, the Bluetooth start, a
  pairing, the start of a film, a seek. The work runs on a thread of its own while the screen
  draws the icon.

## Development

### Build and test

Put the checkout in the platform's `mods-external/` folder.

```sh
./tg dev build --only=skermiebrotech_jellyfin
./node_modules/.bin/tsx --test mods-external/jellyfin/test/*.test.ts
```

The tests need `cc`. The tests with streams and pictures need `ffmpeg` and `ffprobe` and are
skipped without them. The platform's `pnpm test` does not run these tests.

### Commands

From a shell with the environment that tinkerglass gives a mod's program:

- `jellyfin_player --list [parent]`: the libraries, or the items of a folder.
- `jellyfin_player --play <item> [seconds|resume] [--paused]`: an item from the given position,
  with the buttons and the bar. The signal SIGUSR1 pauses the player and starts it again;
  `--paused` starts in the pause. The player reports the start, the position (each 10 s, and at
  a pause or a seek) and the end to the server, so the item gets a resume point.
- `jellyfin_player --play-url <url> [--no-reorder]`: an MPEG-TS stream from a plain HTTP URL
  (no seek).

### Parts

| File | What | Host tests |
|---|---|---|
| `src/http.c` | HTTP/1.1 client: Content-Length, chunked, read until close, timeouts, stop flag | `test/http.test.ts` |
| `src/json.c` | JSON tokenizer without allocation, string unescape | `test/json.test.ts` |
| `src/ts.c` | MPEG-TS demultiplexer: H.264/HEVC and AAC units with PTS/DTS, resync, loss | `test/ts.test.ts` (synthetic streams and a file from ffmpeg) |
| `src/jf.c` | Jellyfin API: server info, Quick Connect, libraries, items, resume, stream URL, playback reports | `test/jf.test.ts` (a fake server) |
| `src/h264.c` | picture size and reference count from the sequence parameter set | `test/play.test.ts` (streams from ffmpeg) |
| `src/pace.c` | when a unit is due, from its timestamp and the clock | `test/play.test.ts` |
| `src/uq.c` | the queue of units between the reader and the two players | `test/play.test.ts` |
| `src/play.c` | the player: reader thread, pictures, sound thread | `test/play.test.ts` (fake video and audio outputs) |
| `src/adts.c`, `src/resample.c`, `src/avdtp.c` | AAC framing, rate conversion, the A2DP source's messages | `test/audio.test.ts` |
| `src/audio.c` | sound timing: decode, convert, encode, send each packet at its time | `test/play.test.ts` (fake codecs and a fake speaker) |
| `src/avrcp.c` | the AVRCP target's answers to the speaker's media buttons and questions, the speaker's volume | `test/audio.test.ts`, `test/play.test.ts` (a fake speaker that presses buttons) |
| `src/ctl.c` | what the buttons do while a film plays: pause, collected seek steps, the volume, the speaker's buttons, when the bar shows | `test/jf.test.ts` |
| `src/osd.c` | the control bar, the load screen and the seek's load icon, in the theme's colours and shapes | `test/jf.test.ts` (dumped frames) |
| `src/browse.c` | the library and the Speaker page, with the UI toolkit | `test/jf.test.ts` (scripted buttons, the toolkit's host build) |
| `src/png.c`, `src/art.c` | PNG decoder with its own inflate; an item's pictures from the server, their scaling, the load icon | `test/jf.test.ts` |
| `src/jpg.c` | baseline JPEG decoder for one rectangle of a picture | `test/jf.test.ts` (sheets from ffmpeg's encoder) |
| `src/lease.c`, `src/keys.c` | the GUI lease and its opacity, the Back button when the bar cannot open | lease: `test/play.test.ts`; keys: none |
| `src/store.c`, `src/main.c` | settings, device ID, the `--probe` and `--play-url` actions | `test/jf.test.ts`, `test/play.test.ts` |
| `src/bt.h`, `src/dev/bt_bluez.c` | Bluetooth start, search, pairing over D-Bus | the page: `test/jf.test.ts` with `test/bt_fake.c`; the D-Bus code: none |
| `src/dev/` | the firmware's AAC decoder and SBC encoder, the Bluetooth link | none: goggles only |
| `src/vid/` | hardware decoder and display (PC Display's code) behind `src/vout.h` | none: goggles only |
| `bench/` | tools from the audio investigation; not part of the build | none |

## Validation

All hardware runs: one pair of goggles, firmware 01.00.1600, RAM install, no aircraft linked,
a real Jellyfin server (version 12.4.0) over Wi-Fi unless the row says otherwise, AirPods Pro as
the speaker. Host tests run on macOS with the address and undefined-behaviour sanitizers.

### Server and sign-in

| What | State |
|---|---|
| HTTP, JSON, demultiplexer, API client, connection test | host tests only |
| Connection test | **run on hardware**: "Not set up" without an address, "No connection" with one and no Wi-Fi link; with the link, the server's name and version, "not signed in"; the device ID is kept. **Not validated**: a saved sign-in |
| API against the real server | **run on hardware**: server information, Quick Connect sign-in (code, approval, token), user name, library list, item list, a transcoded stream, the transcoder stop and the playback start and stop reports (the server accepted each call). **Not validated**: the sign-out call, that the server kept the reported position, other server versions |

### Picture

| What | State |
|---|---|
| Video playback with test streams from ffmpeg | **run on hardware**: 1280x720 baseline at 30 pictures per second, 360 of 360 pictures shown in 11.9 s; 1920x1080 high profile with B-frames, 596 of 600 shown, none out of display order (with `--no-reorder`: 236 of 600 out of order). The counts come from the decoder's output. In a further run of 40 s (1198 of 1200 shown) a person found the picture smooth. **Not validated**: a stream with lost data, long streams, playback while an aircraft is linked |
| Playback of a server item | **run on hardware**: a film from minute 10 for 41 s, 1920x800 H.264 at 23.98 pictures per second: 985 pictures shown, none out of order, no lost packets. A person found that run choppy: the pictures went to the screen in groups. With the timing in "Video path", in a run of 41.7 s, all 991 intervals between pictures were between 30 and 50 ms, no picture left the decoder late and none was dropped. A person then found the picture smooth |
| The player with its three threads | **run on hardware**: the same film for 28 s without a speaker link: 670 pictures, none late, none out of order |

### Sound

| What | State |
|---|---|
| Sound of a film | **run on hardware**: the film for 41 s: 1936 AAC frames decoded, 2941 packets sent at 48 kHz, bit pool 51, one packet left out; the headphones reported a delay of 150 ms. A person heard the sound and found it in step with the picture. Not tested: other headphones, a long film |
| Sound after a pause | **run on hardware**: the user confirmed sound after pause and play, after the correction in "Sound path" |
| Sound gaps | **run on hardware**: a search through all input devices each 2 s gave a 0.3 s gap each time (traffic record). After the correction a 28 s clip had 1592 packets and no gap over 0.1 s, and the user found the sound of a film continuous |
| Volume | **run on hardware**: the log says "the volume is set by the speaker"; the user confirmed that Up and Down on the goggles and the volume control of the AirPods change the loudness, and the bar shows the value. The gain for a speaker without a volume of its own is in the host tests, and the user heard it in an earlier build |
| Media buttons of the speaker | **run on hardware**: the stem paused, played and stepped the film (user); the log names each press. Both paths ran: the player's own channel and the daemon's key events |

### Library and controls

| What | State |
|---|---|
| Library | **run on hardware**: the Continue page and the Movies page showed the server's items (snapshot). A film started from the library at its saved position, with sound on the chosen speaker. Each row of the list showed its cover |
| Grid view | **run on hardware**: the Movies library as a grid with the covers, the marks and the selection (snapshot); a film started from a cell |
| Control bar, pause, seek | **run on hardware** with a stand-in server on the host through `adb reverse` (a 4 minute test pattern, no sound): OK paused and the bar showed over the film; two seeks continued on the same decoder at the right timecode; 1497 of 1513 picture intervals were 30 to 50 ms; the server got the position at the pause, at each seek and at the end. With the real server: seeks in 5.3 to 5.9 s, the load screen with the film's backdrop, the load icon during a seek, the cover in the bar (snapshots). The user found that play, pause and seek work |
| The goggles' menu below the bar | **run on hardware**: before, a button press with the bar on the screen also opened the goggles' own menu over the film (snapshot); with all buttons kept by the lease the user saw the controls work without it |
| Speaker page | **run on hardware**: the page showed the paired headphones as the speaker, and a search found a new device. After a restart of the goggles, "Switch Bluetooth on" started the Bluetooth programs and the paired headphones played. Not tested on hardware: a new pairing from the page, "Forget this device" |
| Trickplay pictures | host tests only: the test film on the real server had no trickplay data, so no picture showed on the goggles |
| Themes | host tests only: the bar and the library take the colours and shapes of a palette file. Not seen on the goggles with the Themes mod |

## Sound: bench findings (firmware 01.00.1600)

Measured on one pair of goggles with the tools in `bench/`.

- The menu sounds come from a piezo buzzer on a PWM output. It cannot play audio.
- The ALSA card accepts PCM playback, but no sound was audible at any level. Capture gives only
  zero samples.
- USB-C audio is not tested.
- Bluetooth A2DP works: a 48 kHz SBC stream from `bench/a2dp_tone.c` was audible in AirPods Pro.
  The firmware's own Bluetooth daemon failed to configure A2DP with these headphones, so the
  tool speaks AVDTP directly on L2CAP sockets. The firmware's daemon is still used to pair.
- Not tested: other headphones, use while a drone is linked.

## Open items

Known fault, seen on hardware:

- The film goes away for about 0.5 s when the control bar comes on the screen.

To do:

- Video: scaling, HEVC.
- Sound: pitch correction for the fitted speed, a setting for the delay.
- Sound on a wired USB-C headphone adapter. The test needs an adapter with its own converter.
- Protection of the OLED panels against burn-in: the bar, the load screen and a paused picture
  stay for a long time.
- A control bar without the goggles' own indicators.
- The sign-in on the goggles' screen.
- Library: search, subtitles, the choice of the audio track, the next episode.

Not affiliated with, authorized or endorsed by DJI or the Jellyfin project.
