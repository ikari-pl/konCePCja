## What

<!-- What changes, and why. Link the issue or bead if there is one. -->

## How it was checked

<!-- Tests added or run, tiers exercised (Fast / Wake / Faithful / Soldered),
     hardware evidence if it is a hardware-accuracy change. -->

## Checklist

- [ ] Every commit is signed off (`git commit -s`, a `Signed-off-by:` line).
      The sign-off is the inbound license grant in
      [CONTRIBUTING.md](../blob/master/CONTRIBUTING.md#inbound-license-grant);
      a PR without it cannot be merged. To sign off commits already made:
      `git rebase --signoff master`, then force-push.
- [ ] `make clang-format` and `make clang-tidy-changed BASE=origin/master` pass.
- [ ] Unit tests pass (`./test_runner`).
