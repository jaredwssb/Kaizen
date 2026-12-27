# Kaizen

Kaizen aims to build a small, hardware-native camera OS for the **Fujifilm
X-E2**. We want fast startup, immediate dial feedback and a clear path from
half-press to photograph. Firmware 4.11 is our reference for how the body works.

**Current state** — The input adapter, menu logic and screen renderer are
portable C. The browser runs them through WebAssembly. A separate
[ARM experiment](docs/development.md#independent-arm-execution) runs the same
code without Fuji tasks on an emulated CPU. Its devices are synthetic.
On a real X-E2, [a program loaded over USB](docs/development.md) runs the same
screens over the live picture. Controlling a real photograph remains open.

The [capture experiment](docs/development.md#independent-arm-capture) develops
a simulated scene on ARM and produces seven TIFF files without Fuji firmware.
The guest requests a simulated 14-bit X-Trans frame, demosaics it and applies the chosen look.

The [card experiment](docs/development.md#arm-card-experiment) runs Review
on a sector image of a virtual SD card. Kaizen decodes JPEGs and embedded RAF previews
on ARM.

The [X-E2 session](docs/development.md#full-x-e2-session) runs Kaizen alongside
emulated 4.11 firmware. Choose JPEG, RAW or both, let Fuji take a photo, then
review it through the emulated SD controller. The restart test carries the
virtual NAND and card into a fresh boot. In the emulator Kaizen also takes full-frame photos
itself, one at a time or in a burst.

In the emulator Kaizen can also [start the camera by itself](docs/development.md#starting-without-fujis-software),
with live view, photos, Review and settings, while none of Fuji's software runs.

## Start here

From the repository root, run `make`. You need GNU Make, a C11 compiler
(Clang or GCC) and Python 3.9+ with its standard library. This works offline
without firmware, submodules, LFS assets, Rust or Node.
For a new clone, the [camera-only checkout](docs/development.md#camera-only-checkout)
leaves the SDKs and applications out of your working tree.

```sh
make                            # Compile changed C files and run focused checks
make test                       # Run only the host C tests
make arm                        # Optional Clang cross-compile for ARMv7-R
make arm-run                    # Optional CPU experiment with Clang, ld.lld and uv
make capture-run                # ARM color processing and TIFF output with Pillow
make review-run                 # Review and Setup with the sample album and Pillow
make card-run                   # ARM reads FAT32 and decodes JPEGs. Also needs mtools
make session-run                # Optional full X-E2 test with private local 4.11 inputs
make verify-firmware FIRMWARE=/path/to/FWUP0004.DAT
```

The last command checks a local update's size and SHA-256. It never installs
anything. Keep private inputs in `.local/` or outside the checkout.
`make clean` removes only `build/kaizen/`.

`make arm-run` compares eight guest frames against native redraws and saves
the dial frame in `build/kaizen/arm/dial.png`. The first run can download
the Python dependencies. The experiment never needs camera firmware.

## Try the Q menu

Run `make demo` and open `build/kaizen/q-menu.html` in a browser. The file works
offline. Building it needs Clang with WebAssembly support, `wasm-ld` and
Node 22.18+ or 24+. See the [setup notes](docs/development.md#browser-prototype)
for sparse checkouts and tool paths.

The demo starts in Shoot. Press **Q** for the quick menu. **↑ ↓** choose Look, ISO, Drive or Frame. Click a
choice, drag the top dial or use **← →** to try one. An orange bar marks the choice
on trial. The white bar stays on the kept one until you press **Enter** or
**MENU/OK**. **Esc** undoes. **Space** or **AF** simulates a half-press and returns
to shooting, where the dial does nothing. Press **Q** to reopen.

The five Frame icons show native 3:2, half-frame portrait, square, Super Panavision and X-Pan.
The [native emulator build](docs/development.md#framing-and-film-effects) saves the chosen crop
and applies ISO-linked grain and optional per-look halation to JPEGs.

From Shoot, press **P** to review photos. **Esc** steps out to a twelve-photo
grid, then back to Shoot. **Enter** steps in to a photo, then a 100% center
crop. The dial changes photos. **↑ ↓** move by row in the grid. From Shoot,
**Enter** opens Setup. The browser simulates screen brightness. File choices
are session-only and do not change capture. Format and Connect are disabled.

For a layout edit, open [the renderer](camera/strip.c) beside
[its tests](camera/tests/strip.c). Run `make test` while editing. Rebuild
with `make demo` and reload to try the change. Run `make capture-run` to check which
recipe reaches a simulated photograph when preview completion is delayed.

## Where to work

| Area | Purpose |
| --- | --- |
| [camera/](camera/) | Kaizen C code, X-E2 adapter and host tests |
| [X-E2 body](catalog/bodies/xe2/) and [firmware](catalog/firmware/xe2/4.11/) | Board wiring, update identity and native control records |
| [X-E2 run](configurations/emulator/xe2-411/run.json) and [emulator](crates/emulator/README.md) | Optional host-side hardware models and execution tools |
| [Interface](docs/interface.md) | Screens, controls, visual style, how photos are taken and the order of work |
| [Development guide](docs/development.md) | Architecture, milestones, local checks and hardware validation |
| [Agent instructions](AGENTS.md) | Shared working rules for Codex and Claude |

## Origins and license

Kaizen began with the public [OpenFugaku / FujiMod tools](https://github.com/openfugaku/openfugaku-tools).
Their Rust crates, bindings, SDK and apps retain their upstream names for reuse.
They are host tools and references. The Kaizen camera build links none of them.
Fujifilm firmware and the private FujiMod application source are separate.

[GNU GPL version 2](LICENSE). Preserve the license and third-party notices.
