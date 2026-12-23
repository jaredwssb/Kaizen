# Kaizen

Kaizen aims to build a small, hardware-native camera OS for the **Fujifilm
X-E2**. We want fast startup, immediate dial feedback and a clear path from
half-press to photograph. Firmware 4.11 is our reference for how the body works.

**Current state** — A C module translates eight native input events. It runs
in host tests and compiles to a freestanding ARM object. There's no bootable
Kaizen image yet. The [development guide](docs/development.md) separates the
first shooting interaction from the work needed to boot independently.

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
make verify-firmware FIRMWARE=/path/to/FWUP0004.DAT
```

The last command checks a local update's size and SHA-256. It never installs
anything. Keep private inputs in `.local/` or outside the checkout.
`make clean` removes only `build/kaizen/`.

For a small first edit, open [the input adapter](camera/xe2/input.c) beside
[its tests](camera/tests/input.c). Change one behavior and run `make test`.
The host and ARM builds use the same [source list](Makefile).

## Where to work

| Area | Purpose |
| --- | --- |
| [camera/](camera/) | Kaizen C code, X-E2 adapter and host tests |
| [X-E2 body](catalog/bodies/xe2/) and [firmware](catalog/firmware/xe2/4.11/) | Board wiring, update identity and native control records |
| [X-E2 run](configurations/emulator/xe2-411/run.json) and [emulator](crates/emulator/README.md) | Optional host-side hardware models and execution tools |
| [Development guide](docs/development.md) | Architecture, milestones, local checks and hardware validation |
| [Agent instructions](AGENTS.md) | Shared working rules for Codex and Claude |

## Origins and license

Kaizen began with the public [OpenFugaku / FujiMod tools](https://github.com/openfugaku/openfugaku-tools).
Their Rust crates, bindings, SDK and apps retain their upstream names for reuse.
They are host tools and references. The Kaizen camera build links none of them.
Fujifilm firmware and the private FujiMod application source are separate.

[GNU GPL version 2](LICENSE). Preserve the license and third-party notices.
