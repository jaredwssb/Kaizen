# Developing Kaizen

## The first useful camera

The first end-to-end goal is to open Q, turn the rear dial to preview a recipe,
cancel or confirm it, and take a photograph. BACK restores the starting look.
OK keeps the selected look. A half-press must always give control back to
shooting. Verify the saved result as well as the live preview.

The [X-E2 adapter](../camera/xe2/input.c) identifies native events. The
[menu](../camera/menu.c) owns selection and confirmation. The browser still
owns the recipe labels, drawing, image effects and simulated focus. Keep
Fuji-specific tasks and memory layout behind the X-E2 adapter.

## Next milestone

**Render one Q interaction in C and prove which look a shot would use.**
Start with C1 confirmed. Turn to C2, half-press before its preview completes,
then fully press while C1 is being restored. The shooting display must return
immediately and the simulated shot must use C1. On a second run, confirm C2
with OK before touching the shutter. That shot must use C2.

Work in three small changes. Each should leave `make demo` usable.

1. **Draw the strip.** Give the seven slots stable IDs and short labels in C.
   Keep browser filters on the host. Draw the name, selection and confirmed
   marker into a caller-owned surface with explicit dimensions and row stride.
   Use fixed glyphs and pass in prepared thumbnails. Keep image processing
   off the dial path. Compare incremental results with a fresh redraw in
   [host tests](../camera/tests/), including C7 to C1, reversal, BACK and
   error recovery. Check guard bytes and padding. Count pixels written,
   static bytes and peak scratch space. A dial step should touch only changed
   regions and allocate nothing.
2. **Use those pixels in the demo.** Present the C overlay over the existing
   browser photo. Keep the camera shell and clickable controls in the browser.
   Remove the duplicate browser layout for the strip once the C version works.
   Verify that the highlight moves immediately, the checkmark follows a
   successful OK, and closing clears the overlay completely. Keep the same
   drawing sources in `make test`, `make arm` and `make demo`.
3. **Test a shot during a preview.** Add a simulated full press and a capture
   service with its own settings. Record the slot the service actually used
   at shutter time. Reading the menu's committed slot would hide a mismatch.
   Test both sequences above, a failed OK, a missing completion and a failed
   restore. Keep provisional display effects separate from capture settings.
   Report any unknown capture state explicitly. Keep the shutter path free
   of waits.

## X-E2 integration

Start the [independent ARM experiment](#independent-boot) alongside the
renderer. Use stock 4.11 as a reference for the following checks.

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
remains visible until Q retries it.

**Open capture risk.** The current host sequence can forward a full press
with C1 committed, C2 applied and a restore pending. The menu only decides
whether to consume an input. A successful restore later says nothing about
which look a camera would have captured. Test that distinction at the
capture boundary before connecting any operation that changes a real shot.

## Independent boot

Test independence early with a small, separately linked ARM program. Keep
this experiment optional so it never slows down a menu edit.

1. Verify a usable emulated memory range and entry conditions. Link a
   freestanding image with its own stack and initialized data. Have it run
   from an explicit emulator entry point and produce a repeatable result in
   RAM without Fuji tasks. Record which initialization the host supplied.
2. Add one timer, one modeled input and one visible region drawn by the
   same C renderer. Demonstrate that a dial step changes the display with
   no stock task running. Record the first unsupported device if it stops.
3. Assess the remaining dependencies for sensor, lens, image processing,
   calibration, storage, power and recovery before expanding the runtime.

An emulator entry point proves execution only. The X-E2 has a fixed
[boot ROM and a separate flash layout](../catalog/firmware/xe2/4.11/firmware.json).
A supported path from power-on to a persistent Kaizen image remains unproven.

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
