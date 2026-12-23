# Working on Kaizen

Build toward a native camera OS for the Fujifilm X-E2 (EXR II). Use firmware
4.11 (`xe2-411`) as the reference. Keep the shooting logic independent of
Fuji tasks, event numbers and memory addresses. See the
[development guide](docs/development.md) for the current milestones.

## Work in the smallest relevant area

- Camera behavior lives in `camera/`. Keep it portable C11 with explicit state,
  bounded memory and no blocking I/O on the input or drawing path. Isolate
  firmware-specific details in `camera/xe2/`. Host tests live in `camera/tests/`.
- Start from the X-E2 catalog and run configuration. Check the exact firmware
  identity. An X70 or X-E2S observation is a lead until verified on the X-E2.
  Change generated data through its source or generator.
- Keep the host tooling separate. Preserve the existing crate and package names.
  Follow [program-independent emulation](crates/emulator/PROGRAM_INDEPENDENCE.md)
  when changing device models. Use TypeScript for maintained web and Node code.
- Avoid new plugin systems, generic camera abstractions and menu compatibility
  work unless a concrete shooting requirement calls for them.

## Configuration

Pass options into libraries explicitly so two cameras in one process can use
different settings. Keep environment reads in build scripts and command-line
entry points. The [workspace test](crates/crate-graph/tests/environment.rs)
checks this for the host libraries.

## Iterate locally

- Run `make test` while editing camera C and `make check` for the complete
  camera loop. Use `make arm` when changing target code. These commands never
  boot a camera. For a tooling edit, run the affected package or test directly.
  For docs, check the changed links and instructions.
- Keep regressions reproducible with the smallest input that exposed them.
  Report which checks ran and distinguish host, emulator and physical evidence.
- Use ordinary Git. No mandatory PR, full workspace sweep, rebase helper,
  screenshots, pre-push build or automatic publication. Stage only intended
  paths. Keep upstream imports separate from Kaizen behavior changes.

## Protect the camera and private data

Keep firmware, ROMs, memory dumps, credentials, serial numbers and personal
photos out of Git. Use `.local/` for local inputs. Never route private data to
upstream services. Camera access, SD card writes and internal flash operations
need explicit authorization for the requested action. Prefer reversible trials.
No default development command should touch hardware.
