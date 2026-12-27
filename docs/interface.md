# The Kaizen interface

Follows the owner's decisions of 23 and 24 December 2026. Shoot and Q work on a real X-E2 while
Kaizen holds the camera. Fuji takes the photos. The X-E2 emulator has verified the handoff of Kaizen’s choices.

## Rules

1. **The picture is the interface.** One line at the bottom while shooting, a
   strip while Q is open. Framing changes show immediately. Grain and halation appear only in processed photos.
2. **Nothing by accident.** Outside a menu the rear dial does nothing.
3. **One grammar.** Up and down choose the row, the dial changes it, OK or a dial
   press keeps everything, BACK undoes everything.
4. **Half-press always shoots.** From any screen, at once, with the last kept
   choices. Nothing on trial reaches a photo.
5. **A real dial is never repeated on screen.** Shutter speed, aperture,
   compensation and S/C/M focus have their own controls. The screen only shows them.
6. **A look is a film.** Its color, tone, white balance, sharpness and halation belong
   to it, and so do its dynamic range and how far Auto ISO goes. The camera offers no
   controls for them.
7. **Few settings on the camera.** The rest is set up in the companion app.

## The four places

| Place | Opened by | Dial | Up / down | OK or dial press | BACK |
| --- | --- | --- | --- | --- | --- |
| Shoot | half-press, from anywhere | nothing | not decided | OK: Setup | not decided |
| Q | Q | try the next choice | Look, ISO, Drive, Frame | keep and close | undo and close |
| Review | Play | previous or next photo | a row up or down in the grid | closer: grid, photo, 100 % | further out, then Shoot |
| Setup | MENU/OK | change the value | choose the line | keep | back to Shoot |

- **Q** opens at Look. ISO offers Auto and 200 to 6400 in whole stops. Drive offers one
  photo, a burst, or a timer of 2 or 10 seconds. The native build adds Frame, with five
  outlined icons for native, portrait, square, Super Panavision and X-Pan.
- **Review** has a grid of twelve, like a contact sheet, and the single photo.
- **Setup** has five lines: files, screen brightness, format the card, connect to
  the app, about.

## What a look brings along

| Look | Dynamic range | Auto ISO |
| --- | --- | --- |
| Daylight | 100 % | 200 to 3200 |
| Chrome | 200 % | 400 to 3200 |
| Golden Hour | 200 % | 400 to 3200 |
| Alpine | 100 % | 200 to 1600 |
| Pastel | 400 % | 800 to 3200 |
| Silver | 100 % | 200 to 6400 |
| Amber | 100 % | 200 to 6400 |

- A wider dynamic range exposes the sensor one or two stops less and lifts all but the
  lights again. That takes ISO 400 for 200 % and ISO 800 for 400 %. With a lower ISO chosen
  in Q, the range is as wide as that ISO allows, as in Fuji's software.
- ISO Auto in Q means what the look says. Any other ISO there counts for every look.
- With the speed dial at A, no look's Auto goes slower than 1/60 s. This is one value for
  all looks.
- [Companion](development.md#framing-and-film-effects) sets halation separately for each look.
  Grain follows the ISO of the exposure automatically. The other look parameters live in
  [`looks.py`](../camera/xe2/looks.py).

## How it looks

Timeless and functional, without belonging to a period or style.

- One typeface at one size: Inter SemiBold, 26 pixels, drawn once by
  [`camera/type/type.py`](../camera/type/type.py).
- One grid on the 720 by 480 screen: margins of 24, and seven columns of 72 from
  144, every 80. Photos keep their shape, in the middle of a 3:2 place on black.
- Black, white and gray. Color only means something: **orange** is on trial or not
  kept, also a photo that was lost, **green** is focus confirmed.
- A white bar marks what is kept. Frame uses outline icons in place of ratio labels.
- Only what is set is shown: no compensation of zero, no drive for single photos, and
  nothing that Kaizen does not know.

## What has to exist

| Part | State |
| --- | --- |
| Shoot line: speed dial, compensation, ISO, drive, look | works on the camera |
| Q menu | Look, ISO and Drive work on the camera. Frame works in the native emulator and browser demo. |
| Looks and compensation in the live picture | work; daylight untested |
| Look in the photo | emulator only; its color in the JPEG, its dynamic range and Auto ISO in RAW files too |
| Live exposure preview | Emulator pixels follow the speed dial and an ISO choice at once. Physical behavior remains unverified. |
| ISO and drive in photos | emulator only; leaving Kaizen saves them as Fuji's settings. Auto takes its lowest and highest ISO from the look. |
| Aperture | Kaizen alone in the emulator: from an XF lens's ring, or chosen by Kaizen at A, and shown after the speed. The live picture always has it. Lenses without contacts: seen in the picture, never as a number. |
| Battery | emulator only, where Kaizen started the camera: "Battery low" in orange once a minute, and off before it is empty. Its level is never shown. |
| Focus | Kaizen alone in the emulator, with the camera's S, C and M switch and no setting: a half-press focuses on the middle. "In focus" in green or "Not in focus" in orange stands above the settings until the button is up. The photo is taken in either case. |
| Photos left | not shown |
| Burst | emulator only, with full-frame photos. It goes on as long as the button is down, with a live picture between two photos: 6 a second. |
| DRIVE button, AE-L, AF-L, Fn1 | pins known from Fuji's software; not used |
| White balance | belongs to the look and is automatic. Kaizen measures it itself in the live picture, and its own photos get the same. A half-press holds it. Seen in the emulator only. |
| Taking a photo | emulator only: Kaizen's own full-frame still, as JPEG, DNG or both, with the mechanical shutter at every place of the dial, B and T included. Fuji's image hardware develops it there. |
| Review | ARM experiment and browser. Play opens the first image, BACK opens the grid, OK zooms to a centered 100% crop from a single photo. The X-E2 emulator reads JPEGs, embedded RAF previews and Kaizen's DNGs from the virtual card. RAW+JPEG pairs occupy one slot. The browser and original Review rehearsal use host images. |
| Setup | ARM experiment and browser. In the X-E2 emulator the file type counts for the next photo and the LCD's light follows the dial. Both are kept in a small file on the card, with look, ISO and drive. Browser choices are session-only. Only the browser simulates brightness. About opens. Connect is unavailable. |
| Format card | emulator only, where Kaizen started the camera: the line says "Keep photos", the dial changes it to "Erase all" in orange and OK does it. What starts Kaizen, and its settings, stay on the card. A card without a file system gets one. Unavailable elsewhere. |
| Power switch | emulator only: waiting photos are stored, the screen goes dark at once and the sensor is cleaned for a second. Back on in that second returns to Shoot. |
| Viewfinder | Kaizen alone in the emulator: an eye switches it on and the LCD off. The live picture has the line of values below it, not over it. Everything else is as on the LCD. |
| Lamp beside the viewfinder | Kaizen alone in the emulator: orange until all photos are on the card, otherwise off. While the camera starts it shows [how far that has come](first-start.md). |
| About | the camera and its firmware. Where Kaizen started the camera, also [six numbers](first-start.md) about that start and the last failures. |
| Two minutes without a button or dial | emulator only, where Kaizen started the camera: it switches itself off, as with Fuji's software. |
| Starting without Fuji's software | emulator only: live view 1.25 s after power, with everything in this table that does not name Fuji. |
| Companion app | Per-look halation export for Kaizen builds. Direct camera sync is unavailable. |

## Taking photos

Fuji's software takes the photos for now. Kaizen's own pipeline replaces it later.

1. A half-press hands the camera back in about 15 ms, while it is held, or 33 ms
   when Kaizen first has to restore Fuji's exposure for one frame. A quick
   full press works as well.
2. Fuji counts down if a timer is chosen, exposes and saves. In Burst it goes on
   while the button is down.
3. Kaizen takes the camera again once Fuji has shown the live picture and done
   nothing else for 0.3 s: 1.3 s after a JPEG (1.4 s with the electronic shutter) and
   about half a second after a half-press alone, all in the emulator.
   Look, ISO and drive are as they were.

The emulator saves single shots in JPEG, RAW and RAW+JPEG and can switch
formats between shots. Time and Bulb exposures through five seconds return
to Shoot. Fuji's continuous drive saves full-size JPEGs
and returns to Shoot about a second after release, ready for the next burst.
Physical capture remains untested.

ISO and drive reach the photo as Fuji's own settings. The emulator build corrects
the initial countdown tick for both delays. The photo engine takes the same values as the live picture, and Kaizen puts them in just before
Fuji starts it. The JPEG gets the look's color and tone. The dynamic range and the limits of
Auto ISO reach Fuji as its own settings, so they count for the RAW file as well: it is darker at
200 and 400 %, and its data says so to a RAW converter. Kaizen writes them over the
ones of Fuji's Auto ISO that was used last, and over Fuji's dynamic range.

## Order of work

1. **The photo round trip:** half-press, Fuji takes it, Kaizen returns. Next: on the camera.
2. **Kaizen's look in that photo.** Works in the emulator. Next: on the camera.
3. **Review and Setup.** Capture format and playback work in the running X-E2 emulator. Look, ISO, drive, frame, files and brightness are kept on the card and survive the power switch, without Fuji. Physical screen brightness remains unmeasured.
4. **The companion app**, over USB first.
5. **Kaizen's own photo pipeline.** The independent ARM guest requests a synthetic X-Trans frame, demosaics it and develops a TIFF with any of the seven looks. In the X-E2 emulator Kaizen takes a full frame and stores it as JPEG, DNG or both. Kaizen drives the mechanical shutter itself. At T one press opens it and the next one closes it, and the seconds so far stand in the place of the speed. Live view is back 0.14 s after a short exposure and the next photo can follow at once. Fuji's image hardware makes the JPEG, and Kaizen itself puts it on the card, 0.8 s after the press. "Saving" stands above the settings until everything is on the card. In its place an orange line says when a photo was not taken or not saved, until the next press. Next: on the camera.
6. **Kaizen alone.** In the emulator Kaizen starts the camera itself and none of Fuji's software runs. It stores photos on SDXC cards too, but only starts from a card with FAT32, because the boot ROM reads nothing else. Its cores sleep while nothing happens, and Setup can erase the card. An eye at the viewfinder switches it on and the LCD off, without a setting. XF lenses have aperture and autofocus. Next: on the camera.
