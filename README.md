# Kaizen

Kaizen aims to build a small, hardware-native camera OS for the **Fujifilm
X-E2**. We want fast startup, immediate dial feedback and a clear path from
half-press to photograph. Firmware 4.11 is our reference for how the body works.

**Current state** — The input adapter, menu logic and incremental recipe strip
renderer are portable C. The browser runs them through WebAssembly. A separate
[ARM experiment](docs/development.md#independent-arm-execution) runs the same
code without Fuji tasks on an emulated CPU. Its devices are synthetic.
Booting on the X-E2 and controlling a real photograph remain open.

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
make verify-firmware FIRMWARE=/path/to/FWUP0004.DAT
```

The last command checks a local update's size and SHA-256. It never installs
anything. Keep private inputs in `.local/` or outside the checkout.
`make clean` removes only `build/kaizen/`.

`make arm-run` compares six guest frames against native redraws and saves
the dial frame in `build/kaizen/arm/dial.png`. The first run can download
the Python dependencies. The experiment never needs camera firmware.

## Try the Q menu

Run `make demo` and open `build/kaizen/q-menu.html` in a browser. The file works
offline. Building it needs Clang with WebAssembly support, `wasm-ld` and
Node 22.18+ or 24+. See the [setup notes](docs/development.md#browser-prototype)
for sparse checkouts and tool paths.

The demo starts with Q open. Click a thumbnail, drag the top dial or use
**← →** to preview. Yellow marks the selection. The checkmark stays on the
confirmed recipe until you press **Enter** or **MENU/OK**. **Esc** cancels.
**Space** or **AF** simulates a half-press and returns to shooting. Press
**Q** to reopen. Reloading resets the session to C1.

For a layout edit, open [the renderer](camera/strip.c) beside
[its tests](camera/tests/strip.c). Run `make test` while editing. Rebuild
with `make demo` and reload to try the change. The [next milestone](docs/development.md#next-milestone)
checks which recipe a shutter press would capture.

## Where to work

| Area | Purpose |
| --- | --- |
| [camera/](camera/) | Kaizen C code, X-E2 adapter and host tests |
| [X-E2 body](catalog/bodies/xe2/) and [firmware](catalog/firmware/xe2/4.11/) | Board wiring, update identity and native control records |
| [X-E2 run](configurations/emulator/xe2-411/run.json) and [emulator](crates/emulator/README.md) | Optional host-side hardware models and execution tools |
| [Interface proposal](docs/interface.md) | Screens, controls, how photos are taken and the order of work |
| [Development guide](docs/development.md) | Architecture, milestones, local checks and hardware validation |
| [Agent instructions](AGENTS.md) | Shared working rules for Codex and Claude |

## Origins and license

Kaizen began with the public [OpenFugaku / FujiMod tools](https://github.com/openfugaku/openfugaku-tools).
Their Rust crates, bindings, SDK and apps retain their upstream names for reuse.
They are host tools and references. The Kaizen camera build links none of them.
Fujifilm firmware and the private FujiMod application source are separate.

[GNU GPL version 2](LICENSE). Preserve the license and third-party notices.
