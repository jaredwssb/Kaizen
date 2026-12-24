# The Kaizen interface

**Proposal, not yet agreed.** Only the Q strip's Look row exists. It works on a
real X-E2 while Kaizen holds the camera; photos keep Fuji's settings.

## Rules

1. **The picture is the interface.** A strip along the bottom is the most that
   ever covers it. Every change shows in the live picture first.
2. **One grammar.** The dial changes, OK or a dial press keeps, BACK undoes.
   Up and down choose which thing changes.
3. **Half-press always shoots.** From any screen, at once, with the last kept
   settings. Nothing unconfirmed reaches a photo.
4. **A real dial is never repeated on screen.** Shutter speed, aperture, exposure
   compensation and S/C/M focus have their own controls. The screen shows their
   values and nothing sets them twice.
5. **No modes to remember.** Four places: Shoot, Q, Review, Setup. Each is one
   press from Shoot, and BACK or a half-press returns.

## The four places

| Place | Opened by | Dial | Up / down | OK or dial press | BACK |
| --- | --- | --- | --- | --- | --- |
| Shoot | half-press, from anywhere | ISO | move the focus point, with left / right | dial press: magnify; OK: Setup | more or less information |
| Q strip | Q | try the next value | Look, ISO, White balance, Drive | keep and close | undo and close |
| Review | Play | previous or next photo | zoom | mark a favorite | back to Shoot |
| Setup | MENU/OK | change the value | choose the line | keep | back to Shoot |

- DRIVE opens the strip at its Drive row. Q in Review opens the Look row on the
  photo, to develop its RAW file again in another look.
- Setup is one list without tabs: things set once, such as the date, file format,
  screen brightness and what the Fn buttons do.
- Fn buttons, AE-L and AF-L can each open one strip row or lock one thing.

## What has to exist

| Part | State |
| --- | --- |
| Looks, live and in the strip | works on the camera |
| Automatic exposure for the live picture | works; daylight untested |
| Q, dial, MENU/OK, DISP/BACK, shutter, Fn2 | read by Kaizen on the camera |
| Selector, Play, DRIVE, AE-L, AF-L, speed and compensation dials | pins and ranges known from Fuji's software; not read by Kaizen yet |
| Kaizen's own Shoot screen | missing; Fuji's last screen stays frozen underneath |
| White balance | the registers are known and used by the looks; Kaizen has no automatic one yet |
| Aperture and focus | through the lens; not started, needs the owner's agreement first |
| Taking a photo | only Fuji's software can, after Kaizen hands the camera back |
| Review and Setup | not started; need card reading and settings storage |

## Taking photos

Autofocus, the shutter, RAW files and JPEGs are the largest part of a camera and
the riskiest to replace. The proposal is to **shoot through Fuji's software first**:

1. A half-press hands the camera back. Kaizen now leaves within about 10 ms once
   the button is up, and has to learn to leave while it is held.
2. Fuji focuses, exposes and saves.
3. Kaizen takes the camera again when the photo is written.

The photo must also get the look. The photo engine takes the same values as the
live picture in another block, but Fuji fills that block for every shot, so this
needs a way in. Until it works, the Shoot screen should say that the photo will
use Fuji's look, rather than imply otherwise.

## Order of work

1. **Shoot screen:** Kaizen's own, with shutter speed, compensation, ISO, look and
   battery, in place of Fuji's frozen one.
2. **More rows in the strip:** up and down, then ISO and White balance.
3. **The photo round trip:** half-press, Fuji takes it, Kaizen returns.
4. **The look in the photo**, starting with the RAW and JPEG compared.
5. **Review, then Setup.**
