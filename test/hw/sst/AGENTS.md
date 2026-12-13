# sst

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
A trimmed copy of the SingleStepTests (jsmoo) Z80 corpus, MIT licensed. It is
the real-hardware reference for the CPU core in `src/hw/z80`, read by
`test/hw/z80_singlestep_test.cpp`. `README.md` in this directory records the
source, the licence and how the files were cut.

## Key Files
| File | Description |
|------|-------------|
| `ed_a0.json`, `ed_a1.json`, `ed_a2.json`, `ed_a3.json`, `ed_a8.json`, `ed_a9.json`, `ed_aa.json`, `ed_ab.json` | The non-repeating block ops LDI, CPI, INI, OUTI and LDD, CPD, IND, OUTD (file name = opcode after the `ED` prefix). |
| `ed_b0.json`, `ed_b1.json`, `ed_b2.json`, `ed_b3.json`, `ed_b8.json`, `ed_b9.json`, `ed_ba.json`, `ed_bb.json` | The repeating forms LDIR, CPIR, INIR, OTIR and LDDR, CPDR, INDR, OTDR. |
| `37.json`, `3f.json` | SCF and CCF. |
| `README.md` | Provenance, licence, trimming rules. |

## For AI Agents
### Working In This Directory
- Do not edit the JSON by hand. Each file holds the first 100 of an opcode's
  1000 cases, with the per-T-state `cycles` array removed. Regenerate or widen
  with `scripts/fetch-z80-sst.sh`.
- Each case has `initial` and `final` register files including `q` (the Q
  latch, which SCF/CCF depend on) and `wz` (MEMPTR, the hidden address
  register); `ports` lists `[addr, value, "r"|"w"]`.
- The corpus pins the post-2018 undocumented-flag behaviour of repeating block
  ops; the details are in `docs/hardware/z80.md` section 6 (as cited in
  `README.md`).

### Testing Requirements
- From the repository root: `./test_runner --gtest_filter='Z80SingleStep*'`
  (one test, `BlockOpsAndScfCcfQCorpus`). If no `test/hw/sst/*.json` is
  found the test is skipped, not failed, and says to run
  `scripts/fetch-z80-sst.sh`: a skip here means the corpus was not seen.

## Dependencies
### Internal
- `test/hw/z80_singlestep_test.cpp`, `src/hw/z80`.

### External
- Upstream: https://github.com/SingleStepTests/z80 (MIT).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
