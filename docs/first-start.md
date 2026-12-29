# The first starts of Kaizen alone on a camera

Kaizen without Fuji's software has only run in the emulator. This is the order for a real X-E2 with firmware 4.11.
Every run needs the owner's go-ahead for that run. `make first-start` only builds the files. Copying one to a card is a
separate, deliberate step.

Nothing here writes to the camera's internal flash. The start block that looks for `FM_EXR2.BIN` on the card has been
there since the earlier USB work. Kaizen has no code that could write to the flash.

## Before

- A charged battery, and a spare card that holds nothing of value. Not the card with personal files.
- No lens, or a manual one without contacts. Step 4 is the first that supplies a lens with power.
- The flash backup is on the computer and can be read.
- First the build that runs next to Fuji's software, over USB as before ([kaizen.py](../camera/usb-dev/kaizen.py)). Its
  meter and white balance are new. Compare the live picture with Fuji's in daylight, indoors and in the shade.

## The way back

1. Take the battery out. This always works, also when nothing reacts.
2. Take the card out, or remove `FM_EXR2.BIN` from it.
3. The next start is Fuji's.

Take the battery out at once if the motor keeps running, something clicks again and again, the camera gets warm, or the
screen shows a still pattern of lines. Leave no step running unattended.

## The lamp beside the viewfinder

| Lamp | What works so far |
| --- | --- |
| Off | The start block did not find or start the file |
| Orange | Kaizen runs. It reads the factory's data and wakes the screen |
| Orange and green | The screen was asked to wake. The card, the tables and the sensor are next |
| Green | The start is over. Live view should follow within 0.2 s |
| Off, with live view | All is well. Later, orange means that photos are on their way to the card |

If it stays in one color for more than five seconds, the start ended there:

- Orange: the factory's data was not found, so the screen stays dark.
- Orange and green: the sensor's tables were not found, or the sensor did not start.
- Either of them, and the camera goes off by itself after some seconds or at once with the power switch: Kaizen crashed there.

Then the power switch should still work. If it does not, the camera hangs. The most likely reason is a device that was
read without its clock, which stops the processor for good. If it hangs right after the green, look at `cold_rest` in
[cold.h](../camera/experiment/cold.h) first: both cores sleep between pictures, and what wakes them has only been seen in the
emulator. The way back is the one above.

## The steps

Each build may do one thing more than the one before it. Go on only when a step has worked twice from a cold start.

| Step | Build | New | Try |
| --- | --- | --- | --- |
| 1 | `1-look` | Screens, sensor, buttons, reading the card. Nothing moves and nothing is written | Live view, all dials and buttons, Q, Setup, Play with photos of Fuji's on the card, the eye sensor, the switch, two idle minutes |
| 2 | `2-photos` | Writing to the card. Electronic shutter only | JPEG, RAW and both, Play, the self-timer, Burst, taking the card out. Then check the card on the computer |
| 3 | `3-shutter` | The mechanical shutter, and the ultrasound against dust | One photo first, and listen. Then all speeds, B and T, Burst, a flash |
| 4 | `FM_EXR2.BIN` of `make session-build` | A lens with contacts, and erasing the card | Only with a lens that can be risked. Manual lenses need nothing from it |

In step 1 the shutter button says "Photo not taken". That is right.

If you used an older build, check Drive in Q. Two versions saved different choices under the same
codes. Kaizen resets those ambiguous choices to One. Select your preferred drive once to save it.

Wait for the orange lamp to go out before changing cards. Removal cancels an erase selection and
invalidates a queued erase. During a transfer, removal can still damage the file being written.

If the battery goes during an exposure, the shutter stays closed and live view is black. Kaizen opens it at its next start
from step 3 on. If it does not, one start of Fuji's software does.

## What to write down

Setup, About ends with six numbers. A photo of that screen is the best report.

| Number | Meaning | Good |
| --- | --- | --- |
| 1 | The step this build is for | 1 to 4 |
| 2 | How far the start came: 1 factory data, 2 tables, 4 sensor, added up | 7 |
| 3 | Milliseconds until the sensor ran | about 75 in the emulator |
| 4 | Crashes, plus 100 times what is wrong with the [exposure](../camera/usb-dev/exposure.h). 50 is a crash of the other core, which develops and stores | 0 |
| 5 | Why the last photo failed: `enum still_failure` in [develop.h](../camera/experiment/develop.h) | 0 |
| 6 | Why the lens failed: `lens_fails` in [lens.h](../camera/experiment/lens.h). An adapter gives 4 | 0 or 4 |

RAM has survived the power switch on this camera. After a start that failed, a start of Fuji's with the USB card may still
have Kaizen's state at `0x395000` and its notes at `0x395400`: `kaizen.py read 0x395000 0x800 FILE`. This has not been
tried.

## What only the camera can tell

- Whether live view's colors and brightness are right. The emulator has a scene, but no light.
- The card's 1.8 V transition, UHS-I tuning and fallback, and how long real cards take to store a burst.
- How long Fuji's image hardware takes for a JPEG.
- The wires of the eye sensor and the time the viewfinder needs.
- A lens with contacts: its timing, and which way its rings count.
- What is left on when the switch goes off. In the emulator the supply goes for good.

`cold-first` in the [session](../camera/experiment/session.py) runs the first three builds in the emulator with a lens
mounted. It checks that step 1 sends the card no command that writes, that the shutter's pins stay low and its curtains
get no start before step 3, that the lens gets no power, and that the internal flash stays the same, bit for bit.
`cold-ram` starts Kaizen with random contents in the RAM, and with those of the start before. `cold-broken` starts it
without the factory's data, without the sensor's tables, and with a closed shutter. `cold-crash` makes it crash at nine moments
of a photo, after which the motor and the magnets are off and the next photo is fine, and while a photo goes to the card.
