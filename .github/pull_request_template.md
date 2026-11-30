## What this changes

<!-- In plain English, for someone who has not read the code: what does
     this change do, and why is it needed? A few short sentences are
     enough. Link the issue or bead if there is one. If this PR depends
     on another open PR, say which one should be merged first. -->

## How you checked it

<!-- What did you run or test? For a hardware-accuracy change, say what
     real hardware showed (a photo, a measurement, a test cartridge). -->

## Checklist

- [ ] Every commit is signed off (`git commit -s` adds a `Signed-off-by:`
      line). The sign-off is how you grant the project the right to use
      your change; see the
      [inbound license grant](../blob/master/CONTRIBUTING.md#inbound-license-grant).
      We cannot merge without it. To sign off commits you already made:
      `git rebase --signoff master`, then force-push.
- [ ] Tested on both the **Faithful** and the **Fast** tier (IPC
      `tier set faithful` / `tier set fast`, or `KONCPC_TIER=faithful` /
      `KONCPC_TIER=fast`). Fast uses separate code paths, so a change can
      work on one tier and not the other.
- [ ] New behaviour has a test that fails without the change.
- [ ] `make clang-format` and `make clang-tidy-changed BASE=origin/master` pass.
- [ ] Unit tests pass (`./test_runner`).

**Lessons from past bugs.** Tick the ones that apply to your change and
delete the rest. Each line is a mistake this project has already made more
than once.

- [ ] **One machine, no copies.** It reads and changes the live chip
      (through the board's Devices), not a host-side copy of it. Several
      features silently worked on a stale copy the CPC could not see: Disc
      Tools, Silicon Disc, the serial terminal, register edits.
- [ ] **Every way in.** It works from every entry point that reaches it:
      the ImGui menus, the native macOS menu, text IPC, the KCPC binary
      protocol, drag and drop, and headless (`-H`). A guard or a side effect
      added to one path and not the others is the most common bug here
      (Quit skipping the unsaved-disc check, typing that worked only with a
      window, an IPC `load` that never reached the Recent list).
- [ ] **The right thread.** Nothing touches a running machine except under
      a pause lease or at the frame boundary, and nothing slow (file I/O,
      formatting, waiting) happens on the emulation thread or while holding
      a lease. See "Threading & boundary invariants" in CLAUDE.md.
- [ ] **Survives the machine's life cycle.** It behaves after a reset, a
      model change or `config apply` rebuild, a snapshot load, and a disc,
      tape or cartridge swap: nothing keeps a pointer to freed media, and
      no mode is left on that a real power cycle would clear.
- [ ] **Saved state is complete and compatible.** Anything new a chip
      remembers is in its save blob, the version is bumped, and snapshots
      made before this change still load. The blob holds values, never
      pointers.
- [ ] **Never trusts a file.** Every length, offset and index read from a
      user's file (`.sna`, `.dsk`, `.zip`, `.cdt`, `.cpr`…) is checked
      before it is used, so a broken or hostile file gives an error, not a
      crash or a hang.
- [ ] **Never loses the user's data.** A file it writes goes to the right
      place, is written whole (temp file, then rename) or not at all, and
      unsaved disc changes are never dropped or written into the wrong file.
- [ ] **Fails loudly.** When something cannot be done, the user or the IPC
      client gets a reason. No `OK` that changes nothing, no error that only
      reaches the log, no control that does nothing.
- [ ] **Tests wait for the emulator, not the clock.** A test waits for
      frames, a PC or a breakpoint, never a fixed `sleep`; it still passes
      under `make e2e_test_slow`.
- [ ] **Builds everywhere.** No syntax newer than C++17 (MSVC rejects
      designated initializers `{.x = 1}` that GCC and Clang accept), no
      `/tmp` or POSIX-only calls, paths built with `std::filesystem`.
- [ ] **Discoverable.** A new IPC command or config option is in `help`,
      in `docs/ipc-protocol.md` or the config docs, with its error replies.
