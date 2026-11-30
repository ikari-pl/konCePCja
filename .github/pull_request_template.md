## What this changes

<!-- In plain English, for someone who has not read the code: what does
     this change do, and why is it needed? A few short sentences are
     enough. Link the issue or bead if there is one. -->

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
- [ ] `make clang-format` and `make clang-tidy-changed BASE=origin/master` pass.
- [ ] Unit tests pass (`./test_runner`).
