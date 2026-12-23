# Developing Kaizen

## The first useful camera

The first end-to-end goal is to open Q, turn the rear dial to preview a recipe,
cancel or confirm it, and take a photograph. BACK restores the starting look.
OK keeps the selected look. A half-press must always give control back to
shooting. Verify the saved result as well as the live preview.

Keep the shooting logic portable. Start with simulated responses on the host.
For an early camera trial we can use Fuji's imaging and power services behind
the X-E2 adapter. Record which running tasks, messages and mode transitions
each call needs. That list tells us what an independent runtime must replace.

### Implementation order

1. **Identify input.** The current [adapter](../camera/xe2/input.c) translates
   native event numbers for Q, OK, BACK, rear dial and the two shutter stages.
   It has no hooks, event consumption or hardware side effects. Its input is
   a native event number, separate from press, repeat and release information.
2. **Model one interaction on the host.** The [Q menu](../camera/menu.c)
   and [host tests](../camera/tests/menu.c) cover dial movement, preview,
   confirmation, cancellation and shutter interruption. Try them in the
   [browser prototype](#browser-prototype).
3. **Draw only what changed.** The camera still needs a native renderer.
   Start with fixed geometry and precomputed
   assets. Measure the pixels touched when a single digit changes. Avoid
   filesystem reads, allocation and full-screen layout for a dial step.
4. **Connect one real service.** Establish where input arrives and which
   task can request a preview on 4.11. Record preconditions, busy and completion
   signals, and the recovery path. Rehearse with the X-E2 emulator before an
   authorized, reversible SD card trial. Preserve power and system events.
5. **Prove the shooting path.** Verify live view, autofocus, shutter response,
   file integrity, playback and shutdown on the body. Expand only from a
   repeatable baseline. Stock menu parity, other bodies, networking and
   permanent installation are outside this first milestone.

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

The [browser view](../camera/host/demo.ts) uses CSS filters and completes
each request on a display frame. The names, color grades and exposure HUD
are examples. No settings are written or photographs captured.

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
remains visible until Q retries it. Before hardware integration, verify that
the service can report failure without partially changing settings and that
a shutter event during restoration cannot capture the wrong look.

## Independent boot

Booting from internal storage is a separate goal. The X-E2 catalog describes a
[boot ROM and flash layout](../catalog/firmware/xe2/4.11/firmware.json).
The boot ROM is fixed. A persistent Kaizen image would need a supported path
from reset to code in writable storage. That path remains unproven.

The first independent target is a freestanding program that starts in the
emulator, sets up its own stack and timer, and changes a display region in
response to one input without a stock task running. Verify the memory map,
interrupts and peripheral initialization before relying on them. A successful
demo would still leave sensor, lens, exposure, storage, calibration, power and
recovery work. Keep the same tested shooting logic on both paths.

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
calling convention. This checks compilation only. Linking needs a verified
memory map, startup code, service bindings and a loader. The emulator's
[processor description](../catalog/soc/exr2/soc.json) includes stand-ins.
Emulated timing cannot predict physical input latency.

## Choose checks by the change

| Change | Useful evidence |
| --- | --- |
| Camera behavior | `make test` for the immediate edit, then `make check` including negative catalog and update checks |
| Target code or ABI | `make arm` plus the host case. Verify calling convention and memory ownership before integration. |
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
