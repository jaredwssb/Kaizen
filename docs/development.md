# Developing Kaizen

## The first useful camera

The first end-to-end goal is to open Q, turn the rear dial to preview a recipe,
cancel or confirm it, and take a photograph. BACK restores the starting look.
OK keeps the selected look. A half-press must always give control back to
shooting. Verify the saved result as well as the live preview.

The [X-E2 adapter](../camera/xe2/input.c) identifies native events. The
[menu](../camera/menu.c) owns selection and confirmation. The
[renderer](../camera/strip.c) draws the shooting line and the Q strip. The browser supplies the
camera shell, hit targets, sample picture, simulated focus and film effects.

## Native strip

The [surface contract](../camera/strip.h) uses a 720 × 160 logical overlay.
Pixels are straight-alpha RGBA bytes on little-endian hosts. The caller
provides a buffer, capacity, width, height and stride, all measured in pixels,
and seven prepared 72 × 48 thumbnails. The packed strip takes 460,800 bytes
and thumbnails take 96,768 bytes. The X-E2's screen also blends straight alpha.

Zero-initialize one `kz_strip` per surface and reset it if the buffer or
thumbnails change. Call `kz_draw_strip` after input and preview completions.
On success, copy only the reported rectangles to the display. Closing Q brings
back the shooting line over a soft shade. The letters are Inter, drawn ahead of
time by [type.py](../camera/type/type.py); run it after changing the size or the
characters. The renderer needs no heap, filesystem or image processing during a
dial step.

`make test` [checks the pixels](../camera/tests/strip.c) after wraparound,
reversal, error, recovery and close. It compares the persistent surface and
a reconstruction from just the dirty rectangles against fresh redraws.
It checks row padding and guards and reports pixel writes including overdraw.
This measures drawing work. Use physical measurements for camera latency.

## Independent ARM capture

Run `make capture-run` with the ARM tools, uv and the demo's sample image.
The [runner](../camera/experiment/capture.py) converts that image to a
364 × 244 mosaic with a two-pixel border. Each site stores one 14-bit
sample. The guest programs the destination, sample count and request ID.
The simulated DMA engine returns a matching completion and transfer length.
The guest rejects stale completions, cancels on timeout and discards short
transfers. The [X-Trans routine](../camera/xe2/xtrans.h) reconstructs missing
channels from the nearest sites of each color, applies the catalog white
balance and feeds 12-bit linear RGB into the look. Flat fields exercise all
36 phases through the edges of the 360 × 240 output.
No Fuji code runs on this board.

The [guest](../camera/experiment/capture.c) keeps capture settings separate
from the provisional preview. A full press latches the configured recipe
before processing any completion arriving on the same poll. Development
processes one row between input polls, using the [matrix, tone curve and
chroma code](../camera/xe2/color.h) shared with the X-E2 thumbnails. A busy
press is rejected. A missing or replaced input buffer never publishes a file.

The guest creates a complete [RGB TIFF](../camera/experiment/tiff.h) in RAM.
The host saves those bytes unchanged to `build/kaizen/arm/capture-*.tif`
and uses Pillow to decode and check them. The seven recipes must give
distinct results. A repeat with the same input must match byte for byte.
Tests cover a mid-frame confirmation, shutter during restore, failed OK,
failed restore, missing and stale replies, and simultaneous shutter and
preview completion. Silver must have matching channels and visible contrast.

This proves recipe selection and image development on a synthetic input.
Physical sensor control, color calibration and a writable on-camera filesystem
are still needed for independent capture on the body.

## X-E2 integration

Use stock 4.11 as a reference for the following checks.

1. **Reproduce stock behavior.** Run the [X-E2 profile](../configurations/emulator/xe2-411/run.json)
   with verified local inputs. Require a visible shooting frame and a response
   to Q, both dial directions, BACK, OK and shutter press and release. Record
   any missing inputs or unsupported devices. The [existing REC test](../crates/emulator-camera/tests/integration/exr2_stock_rec.rs)
   can skip missing firmware. Save a local checkpoint after a successful
   cold start for quick repeats.
2. **Verify the display path.** Record the active overlay dimensions, pitch,
   pixel order, alpha, buffer ownership and presentation timing. The profile's
   720 × 480 live image describes the video source. Verify the graphics plane
   separately against the [EXR II compositor](../crates/framebuffer-exr2/src/lib.rs).
   Show and clear the same C strip over a changing frame without disturbing
   the rest of live view. Identify whether the host or guest drew each frame.
3. **Prove one setting.** Start with two looks differing only in film
   simulation, ideally color and monochrome. The [settings catalog](../catalog/firmware/xe2/4.11/settings.generated.json)
   describes stored values. Identify the runtime operation, owning task,
   completion signal and readback. Verify recovery from a partial change.
   If preview changes the capture setting and cannot be isolated, keep the
   preview local and apply only on OK. Use a known color scene to check the
   saved JPEG. The default synthetic scene cannot establish color fidelity.
4. **Qualify a reversible trial.** With explicit authorization and a stock
   recovery path, use an expendable SD card. Check live view, autofocus,
   interrupted previews, saved JPEG, playback, shutdown and restart. Compare
   latency with stock on the same body. Treat simulated timing and borrowed
   [board inputs](../catalog/bodies/xe2/body.json) as open hardware questions.

Defer multi-setting recipes, editing and persistence, additional menus,
other bodies, networking and internal installation until the shooting path
is repeatable. Keep emulator and device checks opt-in.

## Browser prototype

Run `make demo` from the root, then open `build/kaizen/q-menu.html`. The
[host adapter](../camera/host/bridge.c) feeds X-E2 events into the same C
code as the host tests. Clang and LLVM's `wasm-ld` build a freestanding
WebAssembly module. Node 22.18+ or 24+ bundles the module, presentation code
and [sample photo](../apps/web/public/features/playback/img/85.webp) into one
local file. No package install or server is needed.

- In a sparse clone, first run `git sparse-checkout add apps/web/public/features/playback/img`.
- Use `make demo CLANG=/path/to/clang WASM_LD=/path/to/wasm-ld NODE=/path/to/node`
  to override tool discovery. The optional tools profile includes all three.
- For a failure case, append `?fail=1` to the file URL and turn the dial.
  The first preview fails. OK retries and confirms on success. BACK cancels.

The [browser view](../camera/host/demo.ts) prepares the thumbnails
once with the same SVG filters used on the main photo. It presents the C
pixels on a canvas and completes each request on a display frame. The names,
color grades and exposure HUD are examples. No settings are written or
photographs captured.

### Preview contract

The caller owns a [menu state](../camera/menu.h). Initialize committed,
selected and applied to the current slot (zero-initialize for C1). Feed a
press or dial step to `kz_menu_press`. Forward unhandled events to shooting.
After each input or completion, call `kz_menu_request`. For a nonzero token,
apply `target` and return the token and result to `kz_menu_complete`.

Only one request can be outstanding. Dial turns update the selection while
it runs. The next request goes straight to the latest selection. OK locks
that choice until it applies. BACK, Q or a shutter press can still cancel.
A late success after cancellation triggers restoration. A failed restore
remains visible until Q retries it.

**Open capture risk.** The current host sequence can forward a full press
with C1 committed, C2 applied and a restore pending. The menu only decides
whether to consume an input. A successful restore later says nothing about
which look a camera would have captured. Test that distinction at the
capture boundary before connecting any operation that changes a real shot.

## Programs on the camera over USB

[camera/usb-dev](../camera/usb-dev) loads small programs into the RAM of a
connected X-E2 on 4.11. Rehearse in the emulator first, and only touch a
camera with authorization for that action. The scripts expect a FujiMod checkout
beside this repository and ignored build products under `build/kaizen/`.

- `boot.S`: `FM_EXR2.BIN` for the SD card. It turns on debug USB in RAM.
- `build.py SOURCE OUTPUT`: compiles one position-independent program.
- `run.py CODE IMAGE`: uploads `hello.c`, runs it once and restores the RAM.
- `startblock.py check|install|remove`: automatic SD boot in flash block 2.
  Install and remove write internal flash.
- `flashsum.c`: checksums of flash blocks, read with error correction.
- `screen.py SPINS [pause]`: shows `screen.c`, a test card with the C Q strip,
  then restores Fuji's screen. `pause` turns interrupts off on the calling
  core meanwhile. Build `screen.c` with `build.py --linked`.
- `machine.h`: the clock, and stopping core 1 (`stop_second`, `release_second`).
- `second.py [HOLD_MS ...]`: runs `second.c`, which stops both cores and uses each
  kernel's own time to show that they stopped and went on. Also `--linked`.
- `kaizen.py start|status|press|shot|read|stop`: `kaizen.c` takes both cores and
  USB from Fuji's running software and keeps them, with the shooting line and Q
  (`ui.h`) on the camera's own dials and buttons. The Fn2 button, `stop`,
  unplugging or a silent host gives the camera back, and Fuji's software carries
  on. The shutter does too, until the photo is taken; then Kaizen comes back, unless
  `stop` says otherwise meanwhile. Between photos it is one small task of its own
  among Fuji's (`fuji.h`), and `photo.h` gives the photo Kaizen's look: a detour in
  Fuji's code in RAM, there from the shutter until Kaizen is back. `link.h` is its USB connection. The hardware
  keeps the live picture moving by itself; `exposure.h` holds its brightness with
  the sensor's gain at 1/100 s, then with a shorter time in bright light or a
  longer one, up to the 1/55 s frame, in the dark. `look.h` colors it: turning
  the dial changes the live picture itself, and the strip shows the scene in
  every look. With a shutter speed and an ISO
  chosen, the picture is as bright as that photo would be, as far as a 1/55 s frame
  at 16 times gain allows. Where one is automatic it stays within what the other allows, and
  the compensation dial counts. ISO and drive start from Fuji's. On leaving, `fuji.h`
  saves a changed one as Fuji's own menu does, in Fuji's UI task, and the camera keeps it.
  It does the same with what belongs to the look: the dynamic range and, with ISO at Auto, the lowest and
  highest ISO and the slowest shutter speed. Build it with
  `build.py --linked=0x398000 camera/usb-dev/kaizen.c build/kaizen/kaizen.bin`.

The looks are in [looks.py](../camera/xe2/looks.py). Edit the contrast, color,
warmth, toning, dynamic range or range of Auto ISO there, run it to remake `looks.h`, and build.
`make check` tests that the two agree. The hardware's own order of work is light, matrix, tone curve,
then chroma. Tried on a camera set to Classic Chrome; other Fuji films are untested.

Only read hardware registers that Fuji's software reads itself, on the same
screen or port. A read of an unused block can stop the processor for good; no
crash handler or timeout runs, and the battery has to come out.

Taking the battery out is the only full restart. The power switch only sleeps
the camera, so RAM contents survive it.

## Review and Setup in the ARM experiment

Run `make review-run` with the same tools as `make arm-run` and the browser
sample album. The [rehearsal](../camera/experiment/review.py) uses Pillow on
the host and a simulated 720 × 480 display at `0x220000`. The ARM guest
[chooses the images and their positions](../camera/views.c) and draws the
selection bar, count, empty state and Setup. The host reads a bounded list
of image requests, decodes and places pixels, then checks the presented frames.
The rehearsal covers a full page, a one-photo page, a centered 1:1 crop,
an empty album and shutter exits. PNGs go in `build/kaizen/arm/`.

To include JPEGs extracted from a separate X-E2 emulator capture, pass them
first in the album. Remaining slots are filled from the samples up to 13.

```sh
uv run --no-project camera/experiment/review.py build/kaizen/arm/kaizen.elf /path/to/DSCF0001.JPG
```

This rehearsal isolates the UI. The separate card experiment below performs
the filesystem and JPEG work inside the ARM guest.

## ARM card experiment

Run `make card-run` with the ARM tools, sample album and mtools (`mformat`,
`mmd`, `mcopy`). The [runner](../camera/experiment/card.py) creates a temporary
64 MiB FAT32 image and populates two camera directories out of order. Only
the fixture generator writes the image. The [guest](../camera/experiment/storage.h)
receives 512-byte sectors through a read-only simulated peripheral. Pillow
creates test files and compares the result independently. The guest has no
access to host filenames, decoded pixels or Fuji tasks.

To test a raw sector snapshot exported from the X-E2 emulator, pass a local
image and a copy of its highest numbered JPEG. The JPEG is only used for
verification. Keep these files outside Git.

```sh
make build/kaizen/arm/card.elf
uv run --no-project camera/experiment/card.py build/kaizen/arm/card.elf capture.img DSCF0001.JPG
```

- The [reader](../camera/media/card.c) accepts a FAT32 or [exFAT](#exfat) volume at sector zero
  or in the first MBR partition. It walks short uppercase DCIM names, caps
  directory reads at 4096 sectors and retains the highest 256 folder/file
  numbers. Ordering by number does not account for counter rollover. File
  size is limited to 64 MiB. The reader has no card write interface; a separate
  [writer](../camera/media/write.c) adds Kaizen's own stills. DNG files open only if Kaizen made them.
- The [decoder](../camera/media/baseline.c) reads baseline JPEGs, gray or in
  the usual samplings, straight into the [display](../camera/media/jpeg.c).
  A quarter-size picture needs no transform: each coefficient adds its average
  to four sums. For a part at full size, everything between two restart marks
  that shows nothing is passed over, and Fuji writes a mark every 64 pixels.
  Use 3:2 landscape photos from 720 × 480 up to 8192 pixels per side. Damaged
  and progressive files are refused. Rotation and other aspect ratios are
  outside this experiment. The center crop stops after the last needed row. The
  grid tries the X-E2 Exif thumbnail first and falls back to the main file.
  Selection changes on the same page reuse the pixels already displayed.
- On an 8 GiB virtual card from X-E2 firmware 4.11 with a 4896 × 3264 Golden
  Hour JPEG, the grid took 28 reads with the thumbnail and 10,084 without.
  This measures sector requests, not time on the camera. Compare the ARM
  frames in `build/kaizen/arm/card-{photo,detail,grid}.png`.
- The simulation polls a shutter latch before each sector transfer and
  abandons playback if pressed. Decoding is synchronous in this isolated
  guest. A resident camera integration will need scheduling, a real SD
  interface and coordination with Fuji's filesystem.
- Setup shows the kept file type and brightness, and BACK and shutter undo a
  trial. The guest itself stores nothing. How Kaizen remembers its settings is
  under [The settings file](#the-settings-file).

## Full X-E2 session

Run `make session-run` with Clang, ld.lld and a prepared local
`../mod-source` checkout. Set `REFERENCE_ROOT` to use another location.
Its `.venv/bin/python` needs the reference emulator, Pillow, the X-E2 scene
and the registered private 4.11 firmware inputs. No physical USB connection
or removable media are involved. To run just the repeated capture test, use
`make session-run SESSION_MODES=sequence`. The other modes are `jpeg`, `raw`,
`both`, `review`, `review-shapes`, `review-others`, `brightness`, `restart`, `long`, `preview`, `auto-iso`,
`look-range`, `metering`, `metering-scenes`, `light-changes`, `handoff`, `timers`,
`settings`, `electronic`, `burst-low`, `burst-high`, `still`, `still-burst`,
`still-shutter`, `still-shutter-slow`, `still-endless`, `still-review`, `still-jpeg`, `still-hardware-low`, `still-hardware-high`, `still-repair`, `still-long`, `still-press`, `still-leave`, `still-off`, `off`,
`still-card`, `still-locked`, `still-failure`, `cold`, `cold-card`, `cold-crash`, `cold-flash`, `cold-balance`, `cold-power`, `cold-exfat`, `cold-erase`, `cold-prepare`, `cold-finder`, `cold-lens`, `cold-focus`, `cold-focus-zoom`, `cold-focus-steps`, `cold-long`, `cold-fast`, `cold-burst`, `cold-ram`, `cold-broken`, `cold-retry`, `cold-swap`, `cold-contacts`, `cold-safety`, `cold-faults` and `cold-first`. Each starts with a fresh virtual board.

The [runner](../camera/experiment/session.py) starts stock recording mode,
selects manual focus, enables release without a lens and loads an experimental
resident into emulated RAM. It drives button contacts, the rear dial and ADC
samples. MENU/OK keeps a file type. When Fuji takes the photo, Kaizen hands it over
together with ISO at the next half-press and waits until the recorder has it. BACK discards the trial.

Fuji saves to its virtual 8 GiB SDHC card. While Fuji is paused, Kaizen
[reads sectors](../camera/experiment/playback.h) by DMA, temporarily enabling
the SD clock when necessary. As long as the reads follow each other, each
command fetches twice as many sectors as the last one, up to 64, with the same
CMD18 that Fuji's own driver sends. The experiment assumes an initialized
controller and polls it synchronously with a timeout. It samples controls
between sectors so a shutter press can interrupt decoding.
Physical DMA coherency, card removal and recovery on a real bus remain untested.

Play shows a thumbnail first, then the sharp picture. As Fuji's playback does, Kaizen
loads the whole JPEG into RAM, has Fuji's [decoder](../camera/xe2/processor.h) open it at full
size and the scaler make it fit the screen. The open picture stays in a free place for a still,
so 100% and back need neither the card nor the decoder. The `review` test compares all 74 register
writes for a photo with those of Fuji's playback, for a JPEG and for the preview of a RAF:
apart from the places in RAM, and a few bytes that Fuji counts in front of a RAF's preview, they
are the same and in the same order.

In the emulator a 4896 × 3264 JPEG with 5.3 MB shows its thumbnail 0.07 s after Play is
pressed and is sharp after 0.11 s. Fuji's own playback takes 0.5 and 0.6 s. The camera's memory
and card are slower than the emulated ones, and the emulated hardware takes only a nominal
time, so these numbers will be higher there. The decoder gets files that are 4:2:2 and in
whole blocks, as Fuji's cameras make them. Kaizen decodes others itself, as well as all files
when no place for a still is free or the hardware has failed twice in a row. That takes 1.4 s
with 3.6 MB or 1.8 s with 5.3 MB, and 0.25 s for the 1:1 crop. The `review-others` test opens
4:2:0, gray and odd sizes that way, and a panorama of 9600 × 1440, which is more than the
scaler can shrink.

Photos of another shape keep it, in the middle of the screen or of their place in the grid, with
black around them. The thumbnail in the file has such bars too; the photo's size in the Exif data
tells which part of it is the picture. The scaler makes whole blocks of eight lines. For a 16:9
photo, which takes 405, Fuji has it go on below the picture and hides the rest, and so does
Kaizen. The `review-shapes` test takes a 16:9 and a square photo, looks at each way to show them and
compares the register writes with those of Fuji's playback again. A RAF of either shape has a preview of
the whole 3:2 frame. RAW review
uses the 1920 × 1280 JPEG embedded in the RAF, including for the 1:1 crop.
A JPEG and RAF with the same folder and frame number share one slot, with
the standalone JPEG preferred. The runner compares the panel against Pillow
and saves frames under `build/kaizen/session/`. The sequence test interrupts
playback to shoot again, changes file type twice and checks a mixed grid.

The brightness test turns the dial through all five levels in Setup and checks the LCD's light
at each, then that BACK and the shutter bring the old one back. The light is a pulse width at
`0xfff86008`. The factory data has a value for each of Fuji's eleven levels, from
`0xe22` on, and four times that value goes into the register. A lower one is brighter: 804, 740, 640, 492
and 380 for -2 to +2 in the reference data. Kaizen uses the five in the middle. It writes them itself,
so the light changes while the dial turns. Before, Kaizen only stored Fuji's
option 52 (keys 0 to 10, low nibble at `0xcb6906`), which does not change the light until the
next start. How bright the panel really gets remains unverified.

The restart test confirms RAW and LCD +2 together, then lets Fuji take a
photo. Fn2 exits Kaizen, which hands both to Fuji, before the checked stock power-off sequence runs.
Only the emulated NAND and SD media carry over to a fresh board. The runner
checks both settings before loading Kaizen again. It compares the retained
RAF byte for byte, reviews it and requests a second exposure. No CPU or
RAM checkpoint is involved.

### The settings file

Look, ISO, drive, frame, files and brightness are in [`KAIZEN.SET`](../camera/media/settings.h) in the
card's root, so the emulator build needs neither Fuji nor the camera's internal flash for them.
The file has two records of one sector each, written in turn, with a count and a checksum. The newest
whole record counts. If the power goes while one is written, the other one still has the choices from before.
The first change makes the file. After that a change writes one sector and leaves the file system alone.

New records use `KAIZEN 2`. Frame uses the previously zero byte at offset 19. Zero keeps the native frame. Two builds wrote different Drive choices under `KAIZEN 1`.
Code 0 means One in both. Only the Burst build wrote code 3, for the ten-second timer.
Codes 1 and 2 are ambiguous, so Kaizen selects One for either and keeps the other settings.
The next settings change writes version 2 to the alternate sector. If that write is interrupted,
the reader can still use the intact version 1 record. Host tests exercise both slots and all four codes.

Core 1 looks for the file when Kaizen starts, and writes it when a choice is kept, before
waiting photos. Without a file, the resident starts with Fuji's values. Standalone starts in single drive. A choice that a later
Kaizen has and this one does not is left out. With a locked or full card, the choices last until the camera is off.

The host test makes 300 changes, damages records, fills the card and pulls it at every sector of a
first and a later change. The old or the new settings were always there, and never a mix of the two. The
`settings` test changes all five in the X-E2 emulator, switches the camera off right after a photo
and starts a new board with other values in Fuji's memory. The next photo then has the ISO,
drive and files from the card.

The records also have the number of the last photo, so an empty card does not start at 1 again.

Limits: another card has its own settings. A computer that formats the card removes them. The
camera build does not have this yet, since it writes nothing to the card.

### exFAT

SDXC cards, 64 GB and more, come with exFAT. Kaizen [reads and writes](../camera/media/exfat.h) it with the code for FAT32: the three
entries that a file has there become the one of FAT32, and back. Checksums, the map of what is taken and files that do
without the FAT are the differences that remain.

- The order is the same: data, FAT if the file is in pieces, map, name. The three entries of a file are always in one sector, so they are all there or none.
- A folder never grows, because its size is also in the entry of the folder itself. When fewer than two more files fit, the next photo
  gets a new folder and the numbers go on. With clusters of 128 KB that is after about 1280 files.
- The map has to be in one piece, as every formatter makes it. Otherwise the card counts as unreadable.
- Kaizen does not mark the card as being in use while it writes, and leaves the note of how full it is as it was.

The host test pulls the card at 216 moments. macOS checked a virtual 64 GB card that it had made itself, after
15 photos by Kaizen, some of them in pieces between other files: no errors, and every file the same byte for byte. In the
`cold-exfat` test Kaizen alone gets such a card while the camera is on. Then the same card is in the camera for a start with Fuji's
software, which reads it and goes on with the next number, and so does Kaizen next to it. macOS checks the card there too.
Only an emulated X-E2 has done this so far.

### Erasing the card

"Format card" in Setup says "Keep photos". The dial changes that to "Erase all", in orange, and OK does it. Another line,
BACK or the shutter button leaves the photos alone. Only a Kaizen that has started the camera offers this.

`kz_erase` in the [card writer](../camera/media/write.c) does not make a new file system. A new one would take `FM_EXR2.BIN` with it, and the
next start would be Fuji's. The start file, Kaizen's settings and the card's name stay in their places:

1. The first sector of the root gets their entries, while the old ones after it still count.
2. The rest of the root goes, from its end on.
3. The clusters of everything else are free, in both copies of the FAT or in exFAT's map.

Photos that are still in RAM are stored afterwards, and their numbers go on. "Erasing card" stands where "Saving" does. If the
card is locked or cannot be read, nothing changes, and "Card not erased" says so.

The host test pulls the card at 244 moments, on FAT32 and exFAT, with the start file in pieces, and in a root of two clusters with
long names. The start file was whole each time, and a second attempt left a clean card. The `cold-erase` test does it in
the emulator, stores a photo that was waiting, and starts the camera again from the empty card. macOS finds no errors.

If the card can be read but Kaizen finds no file system on it, "Erase all" makes one, FAT32 at any size, because the camera cannot start from exFAT.
It has one partition 4 MB from the beginning and 32 KB in a cluster, and the clusters start at a multiple of 4 MB as well. What another system
left at the beginning goes first and the partition comes last, so a card that is pulled out meanwhile has none, as before. A sector that
cannot be read stops everything before the first write. The host test does it with cards of 2 GB to 2 TB and pulls 244 of them out. In the `cold-prepare`
test macOS finds no errors on such a card, copies `FM_EXR2.BIN` to it, and the camera starts from it.

Limits:

- A new file system has no `FM_EXR2.BIN`. A computer has to copy it, or the next start with this card is Fuji's.
- The card is not told that its blocks are free. SD cards write faster after the command for that.
- No real card has been erased by it. FAT32 on 32 GB needs 8 MB of writing, so it takes a second or more there.

### Switching off

In the emulator Kaizen [switches the camera off](../camera/experiment/power.h) itself. Photos that are waiting are
stored first, and a running self-timer stops. Then come the steps of Fuji's software, in its order and with its waits:

1. The screen goes dark, 50 ms after the switch.
2. Ultrasound shakes the dust off the sensor for 1 s. The line clock of the sensor's receiver makes it: it goes
   from 900 clocks a line to 528, twice, one step every 50 lines. The factory data has these numbers.
   If the switch goes back on meanwhile, live view returns within 60 ms and nothing else has happened.
3. The card finishes what it is doing, and the hot shoe's flash and the LCD or the viewfinder go to sleep.
4. The sensor's supplies and clocks go, then those of the LCD, 90 ms after it was sent to sleep.
5. The power controller gets a note for Fuji's next start, that this one ended properly, and the command to switch
   off. No pin is driven any more, and the last write lets go of the supply.

The `off` test records what Fuji's software does after the switch, and then Kaizen. From the hot shoe on, both send the same words
to the same devices. The 745 steps of the ultrasound and the last 97 writes are the same too. Kaizen takes
1.17 s and Fuji 1.45 s. The test also turns the switch back on after 0.4 s and takes a photo, and afterwards Fuji starts normally from the
same card and flash.

Limits:

- Fuji also saves its own settings and counters to internal flash when it switches off. Kaizen never writes there, so the
  shutter count and what was changed in Fuji's menus since the last start are lost.
- An XF lens is only told that the camera switches off by [Kaizen alone](#an-xf-lens). The resident leaves it as it is.
- The emulator checks the words and pins but has no panel, sensor or dust. Whether the waits are long enough shows only on the
  camera. A wrong order of supplies could damage parts, so this code is not in the camera build.
- On the real camera RAM has survived the power switch. The emulated supply goes for good.
- Next to Fuji's software, Kaizen does not switch off by itself. [Alone](#starting-without-fujis-software) it does.

### Starting without Fuji's software

`make session-build` also makes `FM_EXR2.BIN` from [cold.c](../camera/experiment/cold.c): the same Kaizen, as the only program
from the camera's boot ROM on. The block that [startblock.py](#programs-on-the-camera-over-usb) puts into the flash loads
this file from the card, as it does with `boot.S`. Without the card, Fuji's software starts as always. **No camera has run
this file yet.** It moves the shutter motor, writes to the card and switches supplies. `make first-start` builds three careful
versions for the [first starts on a camera](first-start.md), and the lamp beside the viewfinder shows how far a start came.

What [Fuji's software did before](../camera/experiment/cold.h) is now Kaizen's:

1. Memory protection, caches and vectors for both cores, the clocks and pins, and the interrupt controllers. Core 1 gets a small
   loop that waits for work.
2. The factory's data and the sensor's tables, from the flash. The LCD, the dials' converter and the date.
3. [The card](../camera/experiment/cold_card.h), from its first command through four-bit bus negotiation, and the settings on it.
4. The sensor and the hardware for the live picture.

In the emulator live view is there 1.25 s after power. The boot ROM and the flash block take 1.05 s of that and Kaizen 0.2 s,
of which the LCD needs 0.12 s to wake up. The `cold` test looks at the live picture, keeps a look, takes a JPEG and DNG, opens Review and
switches off while a photo is still being stored. Then it starts again with the settings and numbers from the card.

One unit of Fuji's flash has the sensor's tables in one compressed piece with some of its code. The test fills that code with an instruction that
crashes, and everything still works. Fuji's kernel and the rest are never loaded. So the camera needs three things of Fuji's:
the boot ROM, the sensor's tables and the factory's data, which are different for each camera. Kaizen only reads the flash.

Flash has bad blocks, and Fuji moves its data around to spare them. The `cold-flash` test starts a camera with a bad block among the
software and the factory's data in 33 blocks in any order, next to a bad and an unfinished one. The virtual camera itself has only
the short copy of that data. One of the 33 without a block has always been empty and is read as such, as by Fuji's software. If one of
the first three is missing, which the short copy has too, Kaizen takes that and clears the rest of the buffer. The standalone build also
clears the drive selection before loading settings.

`cold-safety` checks partial calibration, leftover drive state, a previous write error during another exposure,
self-timer timestamps and shutdown with the shutter held. The error report can change on either core.
Only the current capture's own result decides whether the frame goes to development.

`cold-faults` uses a separate test image to stall an exposure update, interrupt a clock change and keep
the SD host busy during shutdown. After three seconds waiting for capture readiness, or ten for a lens that still looks for the
focus, the camera cancels the request. Shutdown skips the final SD command if the writer has kept the bus for three seconds.
A crash releases the interrupted core's clock request. If the other core never releases its request,
standalone Kaizen drops power without accessing the disputed clock. Pending writes can be lost.

The `cold-card` test pulls the card out and puts one in while the camera is on. Kaizen shows the live picture, says that a photo was not saved,
and starts the next card, which gets the settings too. The shutter button leads back to the live picture
from every screen, and the same press takes the photo.

`cold-swap` replaces a card during erase confirmation, after confirmation while the writer is busy, and
during a half-press. Removal cancels the selection and changes the card generation.
The writer checks the generation before erasing and after acquiring the bus for each transfer.
A pending erase is canceled on the first sign of removal. Each write checks the physical lock.
For ordinary transfers a card counts as removed after 20 ms without its contact, or at once if nobody had looked for that long, and as inserted after 200 ms
with it. In `cold-contacts` the contact opens for 4 ms again and again. A transfer waits 50 ms for it, and no photo is lost.

The [standalone driver](../camera/xe2/sd_bus.h) requests 1.8 V signaling with
ACMD41 (`0x41100000`) when it has a valid factory configuration. If the card
accepts, CMD11 must bring all four data lines low. Kaizen stops SDCLK, switches
the supply and host signaling, waits for settling, restarts the clock and checks
that the lines return high. CMD6 selects the highest advertised SDR mode allowed
by the factory limit, plus the current limit. The clock source and drive timing
follow that mode. SDR104 needs successful CMD19 sampling within 40 attempts and
150 ms. A failure triggers a power cycle before another attempt at SDR50 or below,
then 3.3 V negotiation and ultimately default speed. A transfer error after
initialization reduces the clock without changing signaling voltage mid-transfer.
The resident build inherits Fuji's bus setup.

`make check` runs [scripted SD controller tests](../camera/tests/sd_bus.c) for the
four SDR modes, factory limits, voltage failures, missing or unsuccessful tuning,
card removal, write protection and fallback. The `cold-fast` trace checks that
both Kaizen and Fuji request the voltage switch. The [virtual SD host](../crates/emulator-ip/src/sdhci/host.rs)
always clears S18A, so the complete virtual camera exercises the 3.3 V paths at
50 and 25 MHz. Its timing cannot establish physical card throughput.

The stock X-E2 4.11 initialization routine at `0x9c005c` has a CMD11 path
(`0x9c065c`), a speed limit from factory offset `0x2e6` (`0x9c0d38`, zero in
this emulator), and separate SDR50 and SDR104 paths. The former selects function
2 and clock mode 6 at `0x9c0e20`. The latter selects function 3 and mode 7 at
`0x9c0e04`, attempts CMD19 tuning and has a mode 6 fallback at `0x9c0f5c`.
The switch sequence, tuning margin and sustained writes still need measurement
on an X-E2. A successful scripted negotiation makes no claim about the physical
clock or signal integrity.

The RAM of a camera holds anything when it starts, while the emulator has the same byte everywhere. The `cold-ram` test starts with
random contents, and with those of an earlier start. The photo is the same, bit for bit.

The `cold-retry` test does the same with failures in the middle of a transfer: a photo that is lost takes nothing with it.

The `cold-crash` test makes Kaizen
crash. Live view goes on, and after the fourth crash the camera switches itself off. A crash during a photo ends that photo the
way any other failure does, so neither the shutter's motor nor its magnets stay on. If switching off fails too, all pins and the supply go at
once.

White balance is [Kaizen's own](../camera/usb-dev/balance.h), also next to Fuji's software, where it starts from what
that measured last. Kaizen undoes the look and the gains at 1350 points of the live picture and
[averages those](../camera/xe2/balance.h) whose color lies near the line on which daylight and lamps lie, 2500 to 7500 K for
this sensor, with room for greener lamps. Without such points it keeps to the usual white. The picture changes about as fast as
with Fuji, 1 s for nearly all of it. The photo gets the gains of the live picture. A half-press holds them, and so does a
look in black and white.

48 photos under six lights each, in the emulator, as the difference from the gains that make the light white. The photos
have casts of their own, which count as errors here, and none of this has seen a real sensor:

| Stops for red and blue | Fuji | Kaizen |
| --- | ---: | ---: |
| Root mean square | 0.42 | 0.21 |
| Nine of ten photos within | 1.02 | 0.46 |
| Worst | 1.91 | 1.22 |

Kaizen is closer in 82 % of them. The `cold-balance` test has gray in six lights and gets within 0.1 stops.
In 112 random lights the picture was at rest after 0.6 s at most, and stayed so.
To review with photos from the real camera: how much the usual white counts (`BALANCE_USUAL`), and the line itself.

The camera [switches itself off](../camera/experiment/cold_power.h) two minutes after the last button or dial, which is what Fuji's
software does in the emulator, and when the battery is at its end. Waiting photos are stored first. The sensor is only cleaned
when the power switch is used. The voltages for a low and an empty battery, and for how many seconds they have to last, are the factory's.
"Battery low" stands in the place of the other notices, comes back every minute, and goes with the next press. The `cold-power` test
does all of this, and the camera was off after 120.0 s.

An eye at the eyepiece switches [the viewfinder](../camera/experiment/finder.h) on and the LCD off, and the other way round. Every 0.1 s
Kaizen asks the sensor beside the eyepiece, as Fuji's software does, and there is no setting and no button for it. The
viewfinder has 1024 × 768 pixels. The live picture takes 1024 × 682 at the top, with the line of values below. Setup and the
grid are in the middle, as large as on the LCD, and photos in Review fill the width. The display hardware
reads all of it from RAM. Exposure, white balance and photos are the same with either. The picture lies a few pixels
elsewhere each time, in Fuji's 121 places, to spare the OLED. An eye does not count as a button, so a camera that leans on something
still switches itself off. During a photo the display stays as it is.

The `cold-finder` test records Fuji's software and Kaizen while an eye comes and goes. The words for both panels, the
order of their supplies and the registers that count are the same. The words for the viewfinder start 0.19 s after the eye with Kaizen
and 0.38 s with Fuji. The LCD's light is back after 0.26 and 0.37 s. The test also compares the pictures that the outputs put together, and
lets the eye come and go during Q, Setup, Review, the self-timer, a photo, twelve times in a row, after a crash and before the power switch.
It needs the emulator from the submodule in `mod-source`, which has the eye sensor's input and the viewfinder's panel.

### Framing and film effects

Open Q and move down three times to Frame. Turn the dial for a centered crop and press OK to keep it.
On the standalone X-E2 the display controller changes the live window on both panels. Metering and
focus still see the full feed. The USB build that hands capture to Fuji keeps its original three rows.

| Frame icon from the left | JPEG pixels |
| --- | --- |
| Native 3:2 | 4896 × 3264 |
| Half-frame portrait 3:4 | 2448 × 3264 |
| Square | 3264 × 3264 |
| Super Panavision 2.20:1 | 4896 × 2224 |
| X-Pan 65:24 | 4896 × 1808 |

The [dimensions](../camera/frame.h) round to whole 16 × 8 JPEG units. EXIF and the thumbnail
follow the crop. DNG stores a reversible default crop and keeps the full mosaic and full preview.
Run `make session-run SESSION_MODES=cold-frames` to exercise both displays, both encoders,
Review and persistence. The captures are in `build/kaizen/session/frame-*.png`.

[Film processing](../camera/xe2/film.h) runs on the JPEG worker after the RAW preview is complete.
Each exposure gets its own pattern of luminance grain. Strength and clustering increase with ISO.
The strength interpolates between stops for Auto ISO. The reference was the normal-exposure series
from [Richard Photo Lab](https://richardphotolab.com/blogs/post/find-your-film-stock-and-exposure-comparisons).
In smooth midtones, the scans had fewer isolated extreme values than the original JPEGs. The new
pattern distributes smaller changes across four times as many pixel pairs. Scanning and processing
affect the samples, so all looks share one grain curve.

The illuminated signs in [CineStill’s 800T examples](https://cinestillfilm.com/blogs/news/cinestill-800t-in-your-toolbox)
guided the red fringe and softer outer glow. Both JPEG paths detect light at each native pixel
before grain. Warm sources contribute more and bright receiving pixels get less spill. A narrow
triangular filter gives the red rim. Four 32-pixel box filters per axis give distant lamps a
rounded glow. Zero strength skips both filters.

For each group of 32 columns, the worker tracks the last row that can contribute to the
running sums. It merges overlapping halos and skips the gaps. In the packed path, Cortex-R4
saturating byte subtraction checks both lumas at once. A 64 × 64 tile can be dropped as a source
only if every pixel in it and its neighbors rejects spill. These checks preserve the original
filter at native resolution, including the outermost tap of a light across a tile boundary.
The [host test](../camera/tests/photo.c) compares the result with a full scan.

The packed path checks luma contrast within and across
16 × 8 units. In units with an edge it bounds chroma by samples on either side of
the edge, two pixel pairs away horizontally and four to five rows away vertically.
The horizontal pass finishes before the vertical one reads across a unit boundary.
Only Cb and Cr change. The filter runs in place with no frame-sized scratch buffer.
A staged photo gets this correction while the camera is idle, before halation and grain, so
it costs a burst nothing. A look without halation is corrected as it is developed. There a held
burst that has filled more than a quarter of the RAM slots corrects only the hardest edges.
The software fallback smooths chroma across adjacent rows. Both preserve the original luma detail,
calculate spill separately for each pixel and share chroma only as required by JPEG 4:2:2.
The worker uses bounded row buffers. Neither the DNG preview nor an upsampled image supplies
the effects. Live view and the DNG stay unchanged.

In Companion, open **Settings → Kaizen looks**, set halation from 0 to 100 for each look and
choose **Export looks**. Golden Hour starts at 42 and the other six start at zero.
Import the file on the build machine from the repository root.

```sh
python3 camera/xe2/looks.py --import-looks ~/Downloads/kaizen-looks.json
make session-build
```

The importer checks all seven names and strengths, updates the [shared settings](../apps/companion/kaizen/kaizen-looks.json)
and regenerates the camera table. Transfer is file-based. Companion does not write to the camera.

### Manual focus experiment

Run `make prism-run` with the same inputs as `make session-run`. This builds a separate
`build/kaizen/session/prism.bin` and runs `cold-prism`. The ordinary builds and the three
first-start images leave it out. The test saves LCD and EVF captures as `prism-*.png` in the session directory.

In M the patch spans the central fifth of the live image in each direction, rounded to
144 × 96 pixels on the LCD and 204 × 136 on the EVF. Its black border is three
pixels wide on both displays. Press the rear dial in live view to hide or restore it. Q, Setup and
Review keep their usual controls.

The [microprism](../camera/experiment/prism.h) samples the live image about 30 times a second.
It measures how much of each local brightness change occurs in a single pixel step. As edges
sharpen, triangular pieces of the image shift less. At alignment the interior becomes transparent.
On softer subjects, sweep through focus and back so the camera can recognize the best recent reading.
The overlay only reads the live picture and writes to the display layer. It needs no lens electronics.

This is a visual cue. Texture, motion, noise and changes of subject can mislead the estimate.
A blank subject provides no visible edges to align. The patch cannot tell which direction to turn
the ring. The displacement and thresholds are experimental and have only been tested in emulation.

### An XF lens

[`lens.h`](../camera/experiment/lens.h) gives a lens with contacts its supplies, asks it what it is and drives its iris and
focus, with the pins, words and waits of Fuji's software. What both say to each other and the lens's own data are in
[`xe2/lens.h`](../camera/xe2/lens.h), and the search for the focus is in [`focus.h`](../camera/focus.h). Both have host tests. A lens without
contacts, or none, changes nothing.

- **Start.** The lens sends 86 KB about itself, which takes half a second. It is ready 0.55 s after live view. A photo waits for it.
- **Aperture.** The live picture always has the aperture of the photo. The lens's ring says which. At A Kaizen chooses: with a
  speed on the dial, the aperture follows the light before the ISO does. If the time is automatic too, what is more than
  1/60 s needs is shared between both, down to F11 or as far as the shortest time demands. B and T get F8. Small changes of the
  light do not move it.
- **Autofocus** is on the middle 240 × 160 points of the live picture, with the first step of the shutter button. The lens moves
  while every picture is measured, until they get worse again. At the end of a scan it waits for two more pictures
  because the motor can signal arrival before the last frame is visible. Then it goes past the best place slowly and
  settles between the best three. Green says "In focus", orange "Not in focus". The photo is taken in either case, and a press all the way
  down waits for the search. With the switch at C the search starts again when three pictures in a row are less sharp.
- **By hand**, with the switch at M, the lens's focus ring moves the motor. Older lenses say how fast it turns, newer ones count steps.
- **Tags.** JPEG and DNG have aperture, focal length, its equivalent for 35 mm film, the range of both and the lens's name.
- **Off.** Once the dust is gone the lens hears that the camera switches off, as from Fuji's software, and loses its supplies.

The `cold-lens` test sets F2, F4 and F16 with the ring and compares the light of the photos, lets the light choose, reads the tags, takes the lens off and
puts it on again, and compares the last words before the camera is off with Fuji's. `cold-focus` places the scene at six distances and
follows it at C. It also presses all the way at once, lets the button go at seven moments of a search, takes the lens off during one, switches between LCD and viewfinder
during two, and looks at an even gray. `cold-focus-zoom` and `cold-focus-steps` do the first part with an XF18-55 and with an XF27, whose ring
counts steps. In the emulator a search takes 0.5 to 0.9 s and ends within 20 units of 1700, most often within 5. Fuji's own autofocus does not
finish in the emulator, so there is no comparison of the times. The host test searches 16,000 times with noise, soft
and hard scenes, slow and fast motors, and a lens that hears of each order up to 8 ms late, so that it can arrive somewhere just when it is to go elsewhere.

These sessions let the image outputs finish a picture 14 ms after its frame starts. The emulator's own value for this camera is 33 ms, longer than a
frame, and gave only one picture of three.

Limits:

- No lens has been driven by Kaizen but the emulator's. Its speeds, waits, the size of a ring's step and the ring's direction are
  declared there, not measured. A wrong order of supplies could damage a lens, so this code is not in the camera build.
- The focus is always in the middle, and there is no magnified picture for focusing by hand.
- In the dark the iris stays where the photo needs it, so the search has less light than it could.
- The time does not follow the focal length, and optical stabilization is left to the lens. Its distortion is not corrected.
- The emulator has no zoom ring, so a change of the zoom has only been checked in the host test of the lens's data.

### Rest between pictures

Between two looks at the buttons and the picture [core 0 sleeps](../camera/experiment/cold.h) until a timer wakes it, once a ms.
Core 1 sleeps until core 0 has work for it, with the interrupt that Fuji's software uses for the same. During a
photo core 0 stays awake, but while the shutter is open it sleeps until 1 ms before the next frame. With T that is about 20,000 instead of
288,000 instructions per ms, and the `cold-long` test finds the same light for each second as at 1/4 s. In the emulator's live view both cores together need 8,900 instructions per ms, 5,000 of them for the exposure and white balance and 400 for the eye sensor and the panel. They were 574,000 without
sleep, and Fuji's software needs 121,000. A photo is 1 to 5 ms slower than before, the Q menu 2 ms, and no step
of the dial was lost with its contacts changing every 2 ms.

Limits:

- The boot ROM only reads FAT, so a card that starts Kaizen has to have FAT32. [exFAT cards](#exfat) work once Kaizen runs.
- No USB. The battery's level is not shown until it is low.
- The viewfinder's brightness is fixed at the middle of Fuji's eleven steps. The emulator has no panel to look at, only
  its words. Three things to check on the camera: the clock of the wires to the eye sensor, that their state is 0 until
  a byte is over, and the register that says where Kaizen's layer lies.
- What the sleep saves in battery life only shows on the camera. The sensor, the LCD and the image hardware need power too, and nothing is slowed down or switched off for them.
- Next to Fuji's software and in the build for the camera, both cores still wait in loops.
- The virtual battery only has the voltages that a test gives it. A real one drops while the shutter or the sensor needs more.
- The virtual card does not model UHS-I electrical behavior or real write latency.
- The emulator accepts some orders and waits that a real panel, sensor or card may not.

### Dynamic range and Auto ISO of a look

Each look has a dynamic range of 100, 200 or 400 % and a lowest and highest ISO for Auto. At
200 % Fuji sets the sensor's gain for half the ISO, at 400 % for a quarter, so the
RAW samples are exactly that much darker and lights have one or two stops more room. Its hardware
then multiplies each pixel by a curve of the pixel's own light, before the film's color and tone:
darks and middle tones come back to where they were, and lights keep their detail.
Kaizen has [its own curves](../camera/xe2/looks.py) for the same registers, one for each range,
in the live picture, in Fuji's photos, in its own stills and in its software.
Fuji's live picture does not show the range. Kaizen's does.

A range needs room for the lower gain: ISO 400 for 200 % and ISO 800 for 400 %. With a lower ISO chosen,
Kaizen takes the widest range that fits, as Fuji does. A change of the range moves gain and
lift together in eighths of a stop, one for each frame, so that the live picture keeps its
brightness. One stop takes 0.15 s. The same happens each time that Kaizen comes back from Fuji.

Before a photo, Fuji gets the range and Auto's three values as from its own menu. The values go
to the one of its AUTO1, AUTO2 and AUTO3 that was used last. Fuji gets only what differs, and in the
emulator the shutter waits until the recorder has it: 16 ms, as for a new ISO. The slowest shutter speed is 1/60 s for all looks.

The `look-range` test compares Kaizen's stills with Fuji's photos at 400 and 200 %. The RAW samples
are identical and the JPEGs differ by at most 0.5 of 255 on average, 1.4 without the image
hardware. In a scene where a quarter of the picture is white at 100 %, all of that has detail at 400 %,
and darks and middle tones stay within 2 of 255. The test also presses the shutter right after OK for a new look,
and gives AUTO1 a slowest speed of 1/250 s, which must not count. The `auto-iso` test checks
the ISO of Fuji's photos at five shutter speeds.

### Automatic exposure

Kaizen [meters](../camera/xe2/meter.h) the finished live picture nine times a second, at 32 × 48 points.
For each level of the picture it looks up the light that makes it with the current look and dynamic range.
So a look with more contrast does not change the exposure, and neither does what came before.

The rule is the one that Fuji's software uses, read from its code and checked against what it chooses for 81 scenes in the
emulator: the 48 playback photos, and walls, backlight, lamps, leaves and night. With the same 16 × 16 fields as input,
Kaizen's version is within 0.07 stops for all of them.

- Each field gets a tone between 0 and 255. The exposure is right when their weighted mean is 118.
- The four fields in the middle count 20, the others less the farther away they are, down to 4. If the middle is much
  darker or brighter than the rest, it counts up to 64 more. That is what a subject against the light needs.
- If most fields have hardly any color and the scene little contrast, as with a white wall or snow, the tone may go up to 30 higher.
  Many green fields with contrast lower it by up to 20.
- In bright light the mean of the light counts for these comparisons, in dim light the mean of the stops.

Two details matter as much as the rule. Fuji's fields leave out a border of about 3 % at the left and right and 4 % at the top
and bottom. And how bright a colored field is does not depend on the white balance, so Kaizen takes its own out again. Before that, an
orange room came out 0.3 stops too dark.

An earlier version took the mean of the stops, with the middle counting four times. It gave evenly gray walls and subjects against
the light 0.5 to 0.7 stops less than Fuji.

| Kaizen's live picture against Fuji's choice for the same scene | Difference |
| --- | --- |
| Kaizen alone, 24 photos | 21 within 0.07 stops. 0.14 and 0.21 in two, where its white balance finds more gray than Fuji's does; the last one needs more than ISO 3200 |
| Next to Fuji's software, the same photos | 22 within 0.09, one 0.14 |
| Even walls at five levels, subjects darker and brighter than the rest, a bright sky | within 0.05 |

Fuji needs the result too. At the half-press it locks an exposure from what it last measured, and while
Kaizen has the camera it measures nothing. Before, a photo after a change of light by two
stops was exactly two stops wrong. On leaving, `exposure_tell` corrects the entry in Fuji's list of frame
exposures that the old measurement meets. Three things matter there:

- Fuji counts in hundredths of a stop. The list is at `0x17d8c76`, four entries `0x524` bytes apart, and moves up with
  each frame. The brightness of the scene that comes out is at `0x15d6130`.
- With less than a stop of difference Fuji keeps the exposure of its last live picture, unless the word at
  `0x4199f740` is 0.
- Kaizen takes the camera only while Fuji's measuring tasks rest (`fuji_measured`). Otherwise the
  measurement that it interrupted comes out after the correction. For 0.1 ms in each frame they still rest although
  the news of the frame has come, `0x3f00` at `0x1654e4c`. Before Kaizen looked at that too, 3 of 180
  half-presses after a change of light went without it. Now all of 420 at random moments have it.

So both kinds of photo get the light that the live picture shows, and what a look's limits
kept from it counts as well. After a new look or a turned dial Fuji's own live picture runs for a few frames
before the photo, and then Fuji uses its own metering, which now chooses the same.

The `metering` test checks looks, compensation and the time after a photo with too much light.
`metering-scenes` takes three of the
playback photos, a gray wall and a disc against the light as scenes, with a photo by Fuji and one by Kaizen of each: at most 0.05 stops
apart, and what Fuji alone would choose is within 0.15. At
five shutter speeds of the `auto-iso` and `look-range` tests, Auto ISO of the two is within a tenth: 365 and 400 at most.
`light-changes` half-presses after twelve changes of the light, at different moments of Fuji's frame:
at most 0.13 stops off, as Kaizen leaves its live picture alone up to an eighth of a stop. It also turns the speed dial between
A and a time before a full press. Fuji sets up its live picture again for that and lost a press that came
meanwhile. The emulator build now holds the press back until Fuji has the new mode, about 40 ms.
Kaizen's own files wait for that too, so the first ones after such a turn are stored up to 0.1 s later.
All of this has run in the emulator only.

To look at with photos from the real camera:

- What is gray depends on the white balance. Where that is wrong, a gray wall gets up to 0.6 stops less light than from Fuji.
- A picture without color (Silver) cannot tell a white wall from anything else that is even, so there it stays a middle gray.
- The rule needs to know how bright a scene really is, from the sensor's data and the exposure. With a lens
  that tells its aperture that counts too. The scale comes from Fuji's software, as the emulated sensor delivers it.

The value to turn for all scenes is `METER_AIM` in [meter.h](../camera/xe2/meter.h).

### Exposure and continuous drive

The `preview` test checks the live image itself, not Kaizen's numbers. The
virtual output unit waits for an acknowledgment after every frame, so the
emulator build of Kaizen gives one while Fuji is paused. A camera needs none.
The live picture then follows the shutter dial and an ISO choice at once.

A moving picture exposed a fault of Kaizen's own. Fuji brightens or darkens
its live picture with a digital gain at `0xfff1912c`, where 1024 means 1×.
Kaizen had left Fuji's last value in place, and at a fixed 1/125 s the picture
was more than a stop too dark (mean Y 18 instead of 48). The [look](../camera/usb-dev/look.h)
now sets 1× and gives Fuji's value back on leaving. The camera build shares
this code. It has not run on a camera since.

The `handoff` test selects Silver and takes photos soon after the dial, later
and with Kaizen's own capture. It checks the exposure metadata, channel
equality and contrast in each saved file.

The `timers` test takes a picture at each timer setting, then subtracts
the normal shooting time. On the virtual 4.11 board, Fuji initializes the
stage 14 countdown one tick high. The emulator build adjusts the remaining
count once per handoff, only when it sees the selected duration plus one.
The reference run added 2.03 and 10.02 seconds. The test requires each
delay within 250 ms and checks the eight-second difference. Physical timing
is unverified and the physical build leaves the counter alone.

The runner averages the Y samples in the live buffer, checks Kaizen's meter
against that average and verifies that faster shutter speeds darken the
reference scene. It cancels one ISO change and confirms another, then checks
the JPEG's EXIF for ISO 800 and 1/60 s. This tests the direction of the
brightness change, without assuming a match between preview and JPEG tone.

The `long` test changes the dial under Kaizen, fully decodes each saved JPEG
and checks its exposure time. With the reference settings, 4 gives 1/4 s
and T gives 2 s. Bulb follows 2.5 s and 5 s holds. A final 1/125 s shot
checks recovery. The runner verifies one return to Kaizen per shutter cycle
and checks both temporary firmware branches after return.

### Kaizen continuous shooting

"Burst" in the Drive row of the Q menu takes photos as long as the button is down. They are
full-frame [stills](#kaizen-full-frame-stills) like any other, with the mechanical shutter, look, files and Auto exposure.
The next one starts when a place in RAM is free and one live picture has shown, so the
scene stays visible and the light is measured again for each photo. B and T take one photo, and a self-timer and Burst are
choices of the same row, so there is never both. A lost photo, a card that is gone and the power switch end the burst.

The emulator delivers a 34 MB frame in about 25 ms. With the motor and brake delays included,
JPEG shots at 1/125 s start about 179 ms apart in the emulator. Real sensor readout and burst speed
still need measurement. Until the card write finishes each frame needs one of four places in RAM, or eight
when Kaizen started the camera. How long a burst goes on without a pause therefore depends on
core 1. It makes the picture with Fuji's hardware first and shrinks that for Review and the thumbnail, instead of
developing them from the samples. When two or more places are occupied, the worker gives the oldest
ready photo priority for writing to the card. This frees space for the next exposure during a burst.

When a look has halation, core 1 saves a readable source in the photo's DCIM folder.
The `KZFX` prefix reserves its number and lets Kaizen find pending work without opening
every JPEG. Capture can reuse the RAM slot as soon as the directory entry is on the card.

- JPEG alone gets a clean, cropped `KZFXnnnn.JPG` from the EXR II. A 32-byte APP15
  segment after Exif records the version, crop, look, strength, ISO, time, grain seed,
  recipe checksum and a checksum tied to the folder and number. At idle, core 1 decodes
  it to native 4:2:2 in a free slot, applies the film effects once and encodes
  `DSCFnnnn.JPG`. The final file keeps the original Exif and clean thumbnail and
  drops APP15. Only then can Kaizen remove the source.
- JPEG plus DNG gets one `KZFXnnnn.DNG` with the capture record in unused padding
  between preview and sensor data. At idle, core 1 develops the JPEG directly from
  the repaired mosaic. Once the JPEG is on the card, Kaizen renames that same DNG
  to `DSCFnnnn.DNG`. The record stays in the padding and the rename ends the job.
- DNG alone and looks without halation use the direct path. With the image hardware
  disabled, deferred jobs still use the older `DSCFnnnn.KZQ` mosaic format.
  If staging fails, Kaizen tries to save directly from RAM.

The filter yields at eight-row boundaries. A paused JPEG retains its own pixels,
while a DNG can regenerate a displaced frame from its mosaic. On startup or card
insertion Kaizen searches Fuji folders in number order. It checks an existing output's
size and first sector before accepting it. A damaged tag or incompatible recipe stops
the queue and leaves the source on the card. Finish the queue before changing looks.
Power loss during allocation or cleanup can still leave orphaned clusters.

Run `make session-run SESSION_MODES="cold-halation cold-roundtrip"` for burst interruption,
power loss, JPEG quality and damaged metadata. The emulator recovered nine tagged
JPEGs after power loss and preserved the paired DNG byte for byte across a restart.

#### Lossless queue experiment

Run `make session-run SESSION_MODES="cold-fast cold-compression"`. The
[offline probe](../camera/experiment/queue_probe.c) predicts each sample from
the same site six rows earlier, then packs signed differences in groups of 32.
It verifies the reconstruction of every sensor word, including the margins.
The DNG mosaic stays uncompressed. On one virtual X-E2 scene at 1/125 s,
the results below exclude the 512-byte header and filesystem traffic.

| ISO | Packed MB | MB/s required at 179 ms/frame |
| --- | ---: | ---: |
| 200 | 14.56 | 81.3 |
| 800 | 16.61 | 92.8 |
| 3200 | 20.73 | 115.8 |
| 6400 | 21.67 | 121.1 |

All four inputs fit 14 bits. Simple 14-bit packing would take 28.83 MB and
161 MB/s. Incompressible input can expand to 33.46 MB with the block codec.
Actual sensor noise and scene texture can change the results considerably.

For a CPU cost estimate, compile `encode_row` alone with Clang
`--target=armv7r-none-eabi -mcpu=cortex-r4 -marm -mfloat-abi=soft -O3 -ffreestanding -DARM_PROBE`.
Counting ARM instructions in Unicorn 2.1.4 by executed block size on rows
`137 + 271*i` for i from 0 through 11 gave 25.85 to 28.15 instructions per site.
Extrapolating to 16,473,600 sites at 179 ms/frame gives 2.38 to 2.59 billion
instructions/s for encoding alone. This is an estimate of work, not a camera
timing. Prefer a bounded burst followed by slower capture as slots become free.
Even the [UHS-I bus ceiling](https://www.sdcard.org/developers/sd-standard-overview/bus-speed-default-speed-high-speed-uhs-sd-express/)
of 104 MB/s falls short of the two larger compressed frames at that cadence.

#### EXR II and deferred JPEG effects

The [still capture path](../camera/experiment/still.h) writes 14-bit samples in
16-bit words. The [input model](../crates/emulator-exr2-isp-input/src/input.rs)
also has packed 12-bit transport. Its [reader](../crates/emulator-image-processing/src/raw.rs)
restores scale by shifting left two bits. Dropping those bits on the four test
mosaics would change 73.8% to 78.9% of samples. The X-E2 4.11 recording paths and
the [verified EXR II encoder](../camera/xe2/processor.h) show JPEG compression of
developed YCbCr. No lossless full-precision RAW encoder was identified. This
does not rule out undocumented hardware.

The `cold-roundtrip` control builds the same camera program with film operations
disabled. Both JPEG passes and the intermediate decode run on the emulated EXR II.
Pillow compares the decoded RGB images and verifies that removing APP15 alone
changes no pixel. A 4095/4096 scaler step displaced edges on repeat encoding.
An exact 4096/4096 step raised PSNR from 35.32 to 49.51 dB on the initial check.

| ISO | Pending JPEG (MB) | MB/s at 179 ms | Mean absolute channel error out of 255 | PSNR (dB) |
| --- | ---: | ---: | ---: | ---: |
| 200 | 2.75 | 15.4 | 0.252 | 52.17 |
| 800 | 3.86 | 21.6 | 0.388 | 49.42 |
| 3200 | 5.03 | 28.1 | 0.596 | 46.56 |
| 6400 | 5.13 | 28.7 | 0.783 | 45.34 |

These are 4896 × 3264 frames of one virtual scene. At ISO 6400 the four other
crops measured 45.18 to 45.86 dB. The rates count only the initial write, before
filesystem overhead and card stalls. The former 32.95 MB mosaic needed 184 MB/s
at this cadence. A 34.28 MB paired DNG still needs about 192 MB/s. Idle JPEG
processing adds a read and a final write. Actual card speed, JPEG quality and
codec timing on a physical X-E2 remain unmeasured.

`cold-burst` holds the button with Kaizen alone, for JPEG and for both files, without the image hardware, at B and T, with the power
switch and with the card pulled. `still-burst` does it next to Fuji's software, then Fn2, and has Fuji
take a burst with the choice from Q.

| Check | Result in the emulator |
| --- | --- |
| Kaizen alone at 1/125 s, 3 s | 17 photos, one every 179 ms, 53 live pictures between them |
| The same, RAW and JPEG, 0.9 s | 6 of each |
| Kaizen next to Fuji's software, 1.5 s | 9 photos |
| Fuji's software with its fastest drive and the electronic shutter, 1.75 s | 13 photos |

The virtual card and image hardware take almost no time, so on the camera the first eight photos may come as fast and the
others will not. The pace is the shutter's own: closing, exposing, reading and opening take 142 ms.

### Kaizen full-frame stills

Run `make session-run SESSION_MODES="still still-shutter still-shutter-slow still-endless still-review still-jpeg still-hardware-low still-hardware-high still-repair still-long still-press still-leave still-off off still-card still-locked still-failure"`.
In these tests Kaizen takes the photo itself, at 4992 × 3300 samples, and makes
its own full-size JPEG. The [capture code](../camera/experiment/still.h) is only in
the emulator build, and there it is the standard. A test can set trace word 19 to 1 for the electronic
shutter or to 2 to have Fuji take the photos, which is what the camera build does. The tests of Fuji's own photos do that.

1. Kaizen stops live view and switches the sensor to its full mode with Fuji's own
   table and command order. The [mechanical shutter](#the-mechanical-shutter) then
   makes the exposure. With the electronic one, Kaizen lets the first good frame go, as Fuji does.
2. RAW channel 2 writes the next frame to RAM, into one of four places from
   `0x14000000`. Live view returns and the next still can follow.
3. Core 1, which is idle while Fuji is paused, [develops](../camera/experiment/develop.h)
   the frame. Pixels that the factory has listed as wrong, and those that measure the
   focus, get new values first. Fuji's own
   [hardware](../camera/xe2/processor.h) repairs the samples and makes the picture: the still processor turns the
   RAW samples into 4:2:2 pixels, and the scaler hands those to the JPEG encoder. Kaizen
   programs these blocks in Fuji's order, using its own look, white balance, exact 1:1
   scaler step and quantizers at about quality 95 of common software. If a file
   gets longer than 8 MB, only the encoder runs again, with coarser steps.
   Without the hardware, core 1 does the same work, eight lines at a time, with the
   [arithmetic](../camera/xe2/develop.h) of Kaizen's DNG view and its own
   [encoder](../camera/media/encode.c). That happens when
   the blocks are taken, or for good after the hardware has failed once.
   The scaler shrinks the finished picture for Review, and the tags get their thumbnail from that.
4. When nothing is left to develop, core 1 [stores](../camera/experiment/store.h) the
   files that Setup asks for: the JPEG, an uncompressed [DNG](../camera/media/dng.c) of
   34,282,496 bytes, or both under one number. Fuji's software takes no part in that, and
   live view, controls and the next still go on meanwhile.

"Saving" stays above the shooting line until everything is on the card. Review
shows waiting stills from RAM and the others from the card, which it shares with core 1
in pieces of 1 MB. When Fuji gets the camera, for a photo of its own or after Fn2,
the work stops first and goes on afterwards; a file that was half written starts again.
After Fn2 and the power switch, Kaizen finishes everything first. It [switches the camera off](#switching-off) itself.

The [card writer](../camera/media/write.c) knows FAT32 and [exFAT](#exfat). It takes the highest number in
the highest numbered folder, or Fuji's last one if that is higher, and goes on from there. After 9999,
or if that folder belongs to another camera, it makes a new one. When numbering wraps, Kaizen
saves the lower number so a restart can continue in the same folder. If another camera has folder 999,
Kaizen can still use an existing Fuji folder with room. It only ever adds: a file's data goes first, then its
clusters in both copies of the FAT, and its name last. Its host test pulls the card at 110
different moments. No earlier photo was damaged and no broken one showed up; what may
stay behind are clusters that belong to no file. A full card, a locked one and one that fails
give "Photo not saved".

Kaizen talks to the SD host as Fuji's driver does: CMD13 until the card is ready, then CMD25 with
DMA and an automatic CMD12. Fuji started the card, and Kaizen still takes its bus address,
size and write protection from Fuji's memory, as well as the initial date. On returning
from a Fuji exposure, Kaizen refreshes the time from the power controller because Fuji's
calendar task was paused. Shots already in RAM keep their original capture times.
Since Fuji keeps parts
of the FAT in RAM, it has to unmount and mount the card before its next photo if Kaizen has
written to it. That takes about 0.1 s, once, and has to happen in Fuji's UI task. From
Kaizen's own task, the UI saw a card that was half there, said "Card error" and took no photo.

Before Kaizen hands the camera back it clears the interrupt of the last live picture. Fuji's
handler clears that line at its end. If it handled an old picture just when a new one
arrived, the new one was lost and the emulated output stopped for good. That showed as a rare
half-press without an answer after the dial had gone from 1/4 s to T and B.

`still-hardware-low` and `-high` record every register write of the three blocks while
Fuji and then Kaizen take a photo with the same settings. At ISO 200 to 6400 in whole
stops, with six looks and all three dynamic ranges, the tests compare 1,172 registers
at the start of the still processor and first encode. Kaizen chooses its own white balance,
quantizers, 1:1 scaler step and addresses in RAM. A second encode must use the decoder's
output address and the tight pitch of the saved frame. Noise reduction and sharpening depend on the ISO, so the values for these six
steps are in a table; between them Kaizen takes the nearest. With a wider range, seven of these registers
follow the sensor's lower ISO and the others the photo's.

`still-repair` writes lists of bad pixels into the emulated factory data, where the
virtual camera has none. Fuji keeps a set for each range of ISO and shutter speed, with
one list for the defects and one for the focus pixels on each side of a seam in the
sensor. Kaizen [picks the set](../camera/xe2/repair.h) as Fuji does and gives the lists
to the same block, before anything else reads the samples. All 580 register writes for a
photo are then the same as Fuji's and in the same order, at ISO 200 and 3200, and at ISO 3200 with 400 %. Without the
hardware, core 1 gives each listed sample the middle value of up to eight samples of its
color around it.

With each new mode of the sensor, what takes in its data (`0xfff11000`) stops, gets another clock and starts again: rate 2 in
`0xfff88024` for full frames, 3 for live view, in Fuji's order. The `still` and `still-shutter` tests compare that. Some
[clock registers](../camera/xe2/clocks.h) have bits for blocks of both cores, and each change is a read and a write. Fuji only
changes them on core 0. In Kaizen core 1 does too, so a lock lets in one core at a time.

#### The mechanical shutter

In live view the shutter is open. For a photo, a motor closes it and tensions its springs, and two
magnets hold the curtains. The exposure begins when the first magnet lets go and ends when the second
one does. Then the motor opens the shutter again. The [motor and magnets](../camera/experiment/shutter.h) and the
[times](../camera/xe2/shutter.h) come from recordings of what Fuji's software writes at each place of the dial.

- The motor runs until a contact says that the shutter is closed (18.8 ms in the emulator) or open (43.8 ms).
  Kaizen looks at the contact without a pause and brakes. After 80 ms it stops in any case, says "Photo not
  taken" and uses the electronic shutter from then on. Bulb and Time require the mechanical shutter
  and remain unavailable after a motor failure. The motor waits seven clock ticks after its supply comes on.
  The first curtain waits twelve ticks after braking. Each tick is one millisecond.
- Two timing outputs of the sensor's receiver let the curtains go, at a line and a clock of
  a sensor frame. Up to about 1/100 s both go in the same frame. For longer times the second
  one goes some frames of 24.97 ms later. The frame after that reads the sensor. At 33 MHz,
  3374 lines of 1482 clocks take about 152 ms. The timeout includes two additional short frames
  for the second curtain and transfer latency.
- The factory measured the curtains of each camera. Kaizen takes the same four values as Fuji. The virtual
  camera's adjustment is zero, so the host test also calculates with that of a real X-E2S. If the
  data cannot be right, Kaizen takes no photo.
- Bulb lasts as long as the button is down. For Time, one press opens the shutter and the next one closes
  it, and so it is for Bulb after the self-timer. The power switch and a full hour also end the exposure. The photo is stored in each case.
  The seconds so far take the place of the speed. Between 1/4 s and an hour the sensor
  uses less power while it collects light, as with Fuji's software.
- The flash contact closes for 10 ms when the first curtain is across.

`still-shutter` and `still-shutter-slow` compare whole photos with Fuji's at seven places of the dial. `still-endless` checks
that Bulb and Time collect light in proportion to the time in the photo's tags.

Results of the reference run:

| Check | Result |
| --- | --- |
| Mechanical shutter: samples that differ from Fuji's RAW at 1/4000, 1/250, 1/125, 1/60, 1/30, 1/15 and 1/4 s | 0 of 15,980,544 |
| Electronic shutter: the same at 1/125, 1/1000 and 1/15 s | 0 of 15,980,544 |
| Bulb for 0.06 and 1 s, Time for 2 s: light for each second of the time in the tags | the same within 0.2 % |
| Live view after the press, mechanical | 142 ms at 1/125 s, 169 at 1/30 s, 394 at 1/4 s |
| Live view after the press, electronic | 255 to 270 ms |
| Files on the card after the full press: JPEG alone, RAW alone, both | 0.75, 0.78 and 0.85 s; Fuji alone takes 1.12, 1.17 and 1.20 s |
| Pixels from the still processor against Fuji's photo | identical where the white balance is too (ISO 800): 0 of 31,961,088 bytes differ |
| JPEG against Fuji's of the same light, Daylight and Pastel looks, largest mean channel error of 255 | 0.6 at a quarter of the size, 1.1 at 100%; 1.2 and 1.6 without the hardware |
| JPEG file size at 1/125 s | 2.8 MB; Fuji's Fine file has 3.7 MB |
| JPEG without the hardware | 7.3 s after the press, and 1.3 s more at 200 or 400 % |
| Mean Y of the preview against live view at 1/125, 1/1000 and 1/15 s | 48.4 / 47.0, 8.9 / 9.3, 143.7 / 139.7 |
| Review against Fuji's JPEG, largest mean channel error of 255 | 2.0 for the photo, 2.9 at 100% |
| Fuji's own playback of Kaizen's JPEG | opens with date, number, shutter speed and ISO; mean error 1.8 |
| Two waiting JPEGs after Fn2, without the hardware | stored after 14 s; until then Kaizen stays |
| Power switch | off after 1.2 s, 1.4 s with two JPEG and DNG pairs waiting, 1.9 s with the shutter open for Time; everything stored. It stops the self-timer |
| File too long for the encoder | made again with coarser steps, or without the hardware if none fits |
| Self-timer of 2 s | live view after 2142 ms; BACK cancels |
| Press while a still is stored | the next still, with the next number |
| Fuji's next photo after Kaizen has stored | takes the number after Kaizen's; Fuji mounts the card again first, 0.1 s |
| ISO 6400 | stored with a BaselineExposure of 1.52 stops |
| Six photos and a restart | all files intact, file system without errors |
| No frame from the sensor | live view after 263 ms, nothing stored |
| Motor does not start | "Photo not taken", live view after 89 ms, then photos with the electronic shutter |
| Card with room for the JPEG only | JPEG stored, "RAW not saved", no empty DNG |
| Locked card | "Photo not saved", the card is not touched |

Fuji's own software switches the virtual camera off about 0.4 s after the card
is pulled out, with or without Kaizen. With a locked card, Kaizen loses the still and
says "Photo not saved".

Limits:

- The emulator gives the image hardware a nominal time, far below 1 ms for each step. On the
  camera it takes longer; Kaizen allows 0.4 s for each before it gives up on it.
- Whether live view, the next exposure and the still processor can share the camera's memory
  at the same time is untested. Fuji stops live view while it develops.
- The emulated still processor does not reduce noise or sharpen, so those registers only match Fuji's.
- The emulated repair block leaves the samples as they are, so only its programming and
  Kaizen's own repair are checked. How good either looks has to be seen on the camera. Only the
  lists from the factory data count, and Kaizen only reads them.
- Fuji also measures the RAW data with a further block. Nothing in Kaizen needs that.
- The picture goes to Fuji's own place for it, 32 MB from `0x06aa47c0`. In the emulator
  nothing else writes there in live view.
- Making the JPEG without the hardware takes about 6 s, or 120 instructions per pixel. Memory
  access costs more on the camera than in the emulator, so it will be slower there.
- The stills in RAM use `0x14000000` to `0x1f100000`. Fuji left that alone in every
  emulator run. From its own memory plan, a long RAW burst on a slow card could reach
  it on the camera, so its use has to be checked there first.
- The virtual card is much faster than a real one. Kaizen waits up to 2 s for each piece of
  1 MB and up to 60 s for all files after the power switch.
- No real card has seen the writer, neither with FAT32 nor with exFAT.
- Only the emulator build writes to the card.
- That the power switch is pin 5 of port 0 comes from the emulator's inputs. The build
  for the camera does not look at it and stays on until Kaizen is left.
- Without the hardware, the JPEG has no noise reduction or sharpening. Neither way corrects the lens.
- A still that cannot be stored is lost. Kaizen says so on screen until the next press.
- Aperture and focus stay as live view has them. Only [Kaizen alone](#an-xf-lens) drives the lens.
- The mechanical shutter has only run in the emulator. A wrong order could damage a real
  one, so its code is not in the camera build, and a first run on the camera needs its own plan.
- The receiver tells when a frame begins only with an interrupt, and those are off. Kaizen counts the
  frames with its own clock. Over an hour that has to stay right within a few milliseconds.
- The virtual curtains let 0.42 ms more light through than their outputs say, for Fuji as well, so photos at 1/1000 s
  and faster are brighter than live view there. The tests that compare brightness use the electronic shutter.
- That pin 5 of port 7 is the flash contact is a guess from its timing.
- Long exposures get no dark frame against hot pixels.
- Fuji's recorder ignores a new ISO that arrives during a half-press. Kaizen now holds the
  press back until the recorder has it, 15 to 80 ms, once per change and only in the emulator
  build. Before, at most the first change after the start reached Fuji's photos.
- Fuji's own Auto ISO that was used last and its dynamic range are overwritten with those of the look, and
  Kaizen does not put them back.
- The camera build does not hold back the shutter button. A photo right after turning the speed dial between A
  and a time can still be lost there, and Fuji gets a new ISO too late.
- White balance is that of the live picture, which Kaizen measures itself. Fuji measures again for the photo,
  so the two differ: red and blue 558 and 580 against 595 and 539 at 1/15 s.
- The virtual sensor has a black level of 0 and delivers frames much faster
  than a real transfer. The virtual board returns full rows in any drive mode,
  so the mode change is only checked by its match with Fuji's commands.
- Colors in the emulator say nothing about the X-E2's color matrix.

### Fuji continuous drive

Run `make session-run SESSION_MODES="burst-low burst-high"`.
The runner selects continuous drive in Fuji's DRIVE menu before launching
Kaizen and requests the electronic shutter through Fuji option 612. It holds
the shutter for 1.75 s and again for 0.7 s without restarting the board. The
reference run saved 7 + 4 JPEGs at the low rate and 13 + 5 at the high rate.
Kaizen resumed about one second after each release. The test matches the photo
callback count to the files, decodes each one and checks the newest twelve
against the grid.

Fuji runs face detection on every continuous frame and answers its request
only after the last one completes. The virtual detector has to declare a
result, so the reference tools must pass the still profile's empty (zero
faces) result to the board. Without it, bit 3 at `0xcd3e78` stays set after
release and Kaizen keeps waiting. That was a fault in the emulator setup, not
in Fuji or Kaizen. The 18.6 ms detector latency was measured on an X-E2S.
Only the burst tests ask for the result. The virtual X-E2 delivers it before
the RAW frame, and a single electronic shot then never develops. The
`electronic` test covers single shots without it.
Frame counts and return times on a physical X-E2 remain unmeasured.

## Independent ARM execution

Run `make arm-run` with Clang, LLVM's `ld.lld` and `uv`. Override paths with
`CLANG`, `ARM_LD` or `UV`. The [runner](../camera/experiment/run.py) pins
Unicorn and pyelftools in its script metadata. The first run can download
them. After caching, use `UV_OFFLINE=1 make arm-run`. This target works in
the camera-only checkout without the SDK, browser photo or firmware.

- **Host setup.** The runner checks the [EXR II core 0 mapping](../catalog/soc/exr2/soc.json)
  against the [body RAM size](../catalog/bodies/xe2/body.json). It creates a
  single emulated Cortex-R5F with a 64 KiB read-only executable region at
  `0x00100000` and 1 MiB of writable RAM immediately after it. It fills RAM
  with a nonzero pattern, loads only the ELF image bytes and starts at the
  linked entry point. This layout is specific to the experiment.
- **Guest startup.** The [entry code](../camera/experiment/start.S) sets its
  own stack, copies initialized data and clears zero-initialized storage
  according to the [linker script](../camera/experiment/image.ld). The
  [guest](../camera/experiment/guest.c) checks initialization and prepares
  synthetic landscape thumbnails. It runs the adapter, menu and incremental
  renderer without Fuji tasks or a C runtime.
- **Test devices.** A fictional peripheral page provides a timer, a queue
  of scanner events and a display that accepts a guest framebuffer address.
  One timer tick represents a 20,000-instruction slice. The first poll is
  empty to exercise the delay between reads. Preview requests complete
  synchronously in this experiment.
- **Pass condition.** The host sends Q, right, down, up, OK, Q, left and BACK. All eight
  guest frames must match [native full redraws](../camera/experiment/reference.c)
  for independently specified selections and confirmed slots. The runner
  checks polling and reports the observed stack watermark, which is specific
  to this sequence. Inspect `build/kaizen/arm/dial.png` for the actual guest
  pixels after the first turn.

This proves CPU execution from an explicit entry point. It leaves reset,
peripheral initialization, real input scanning, LCD presentation and camera
services unverified. The [boot ROM and flash layout](../catalog/firmware/xe2/4.11/firmware.json)
are separate. The experiment's ELF is for the simulator only.

## Build boundaries

The [Makefile](../Makefile) owns the C source list. Add portable sources under
`camera/`, with board-specific translation in `camera/xe2/`. Add host test
sources to `TESTS` and call them from the host runner. Test objects never enter
the ARM build. Make tracks header dependencies and separates host and ARM
objects under `build/kaizen/`. Use `make -B` after changing compiler flags.

[The target reader](../camera/xe2/target.py) checks the firmware, body and run
identities and resolves the selected native names against their physical
controls. Only the generated key constants go into the adapter. The numbers
in the C tests are independent expectations. Review a discrepancy against
the [catalog](../catalog/README.md) before changing them.

The ARM build uses Clang's ARMv7-R target in ARM state with the soft-float
calling convention. `make arm` stops at object files. `make arm-run` links
only the [synthetic experiment](#independent-arm-execution). The emulator's
[processor description](../catalog/soc/exr2/soc.json) includes stand-ins.
Emulated timing cannot predict physical input latency.

## Choose checks by the change

| Change | Useful evidence |
| --- | --- |
| Camera behavior | `make test` for the immediate edit, then `make check` including negative catalog and update checks |
| Target code or ABI | `make arm` plus the host case. Verify calling convention and memory ownership before integration. |
| ARM startup or renderer integration | `make arm-run` for the CPU experiment and frame comparison |
| One host crate | `cargo test --locked -p fujimod-framebuffer-exr2`, substituting the affected crate or adding a test filter |
| Controls or scanout | `cargo test --locked` at the root selects controls and the EXR II framebuffer |
| Boot, service calls or device timing | Reproduce on the exact [X-E2 run](../configurations/emulator/xe2-411/run.json). Record unsupported hardware and any substitutions. |
| On-camera performance | Compare with stock on the same body, lens, settings and SD card. Separate first open from repeats. |

For performance work, record the commit, scenario, sample count, median and
slowest response. Start with power-on to ready, Q to first frame, dial to
visible change and shutter to capture. Track static bytes and peak scratch
space separately. If the camera wasn't measured, say what the host or emulator
actually showed. Keep raw captures outside Git.

No CI jobs run automatically. Choose wider suites when a shared change warrants
them. Don't replace an untested camera path with a passing host assertion.

## Camera-only checkout

For a new clone with just the camera code, guides, X-E2 records and root
files, use Git's sparse checkout. The partial clone fetches other file contents
on demand.

```sh
git clone --filter=blob:none --sparse https://github.com/jaredwssb/Kaizen.git
cd Kaizen
git sparse-checkout set camera docs catalog/bodies/xe2 catalog/firmware/xe2/4.11 \
    catalog/soc/exr2 configurations/emulator/xe2-411
make
```

Run `GIT_LFS_SKIP_SMUDGE=1 git sparse-checkout disable` to restore the full
tree before working on Rust crates, bindings or apps. Fetch LFS assets as
needed. An existing full checkout can run `make` directly.

## Optional host tools

- **Rust** — With Cargo on PATH, run the package commands above. To use the
  pinned compiler, run `export MISE_ENV=tools` and `mise install rust`.
  Use `mise exec -- cargo test --locked` in that shell. The first build can
  download dependencies. The Rust workspace retains all upstream packages.
- **Emulator** — Initialize backends with `git submodule update --init --recursive`.
  Follow the [native build guide](../crates/emulator/README.md). Local firmware
  and ROM inputs are separate from the emulator. The default build does not
  fetch, unpack or install them.
- **Other tools** — In a dedicated shell, run `export MISE_ENV=tools` and
  `mise tasks ls` to see the [optional tasks and pins](../mise.tools.toml).
  Select individual tools with `mise install node pnpm`, for example. A plain
  `mise install` in that environment selects the entire toolchain. The
  [SDK](../SDK.md), [web app](../apps/web/README.md) and companion apps are
  separate projects within the checkout.

## Git and hardware

`origin` is the private Kaizen repository. To follow upstream from another
clone, add `https://github.com/openfugaku/openfugaku-tools.git` as `upstream`.
Fetch updates selectively and inspect changes to automation, catalogs and
manifests before integrating them. Keep the default path offline.

Use a separate, expendable SD card for authorized trials. Keep a known-good
stock boot path. Do not write internal flash without explicit authorization,
an independently verified backup of that body including calibration, and a
tested recovery path for that exact model.
