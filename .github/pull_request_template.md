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

**Only if your change does one of these** (tick it or delete the line):

- [ ] *Changes what a chip saves:* the save version is bumped, and
      snapshots made before this change still load.
- [ ] *Reads a file a user gives us* (`.sna`, `.dsk`, `.cpr`, `.cdt`…):
      every length and index read from the file is checked before use, so
      a broken or hostile file cannot crash the emulator.
- [ ] *Writes files or does other slow work:* it does not happen on the
      emulation thread or while holding a pause lease (see "Threading &
      boundary invariants" in CLAUDE.md).
- [ ] *Adds an IPC command or a config option:* it is listed in `help`,
      in `docs/ipc-protocol.md` or the config docs, with its error replies.
- [ ] *Adds C++ syntax newer than C++17* (e.g. designated initializers
      `{.x = 1}`): don't. GCC and Clang accept it, MSVC CI rejects it.
