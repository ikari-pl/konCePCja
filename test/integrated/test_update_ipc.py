#!/usr/bin/env python3
"""The `update` IPC command on a build or run where updates are off.

The e2e environment always has the updater off: a scripted launch sets
KONCPC_NO_DIALOGS=1 (EmulatorRunner does), and `make e2e_test` builds no
release binary. So `update status` must report enabled=0 with this build's
own version, and `update check` must refuse with `ERR 409 updates-off` rather
than reach the network.

Usage: test_update_ipc.py  (from the repository root; $KONCPC_EXE names
another binary). Exit status 0 when every check passed.
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ipc_harness import EmulatorRunner  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]

STATUS = re.compile(
    r'^OK enabled=(?P<enabled>[01]) current=(?P<current>\d+\.\d+\.\d+) '
    r'consent=(?P<consent>-1|0|1) '
    r'state=(?P<state>idle|checking|uptodate|offer|couldnotcheck) '
    r'latest=(?P<latest>\d+\.\d+\.\d+|-) last_check=(?P<last>\d+)$')


def manifest_version() -> str:
    text = (ROOT / '.release-please-manifest.json').read_text()
    m = re.search(r'"\."\s*:\s*"([^"]+)"', text)
    if not m:
        raise RuntimeError('no version in .release-please-manifest.json')
    return m.group(1)


def main() -> int:
    failures = []

    def check(cond: bool, what: str) -> None:
        print(('PASS: ' if cond else 'FAIL: ') + what)
        if not cond:
            failures.append(what)

    with EmulatorRunner() as emu:
        if not emu.start():
            print('FAIL: the emulator did not start')
            return 1
        ok, resp = emu.ipc.send_command('update status')
        m = STATUS.match(resp)
        check(ok and m is not None,
              f'update status has the documented shape: {resp!r}')
        if m:
            check(m['enabled'] == '0', 'updates are off in the e2e run')
            check(m['current'] == manifest_version(),
                  f"current is this build's version ({m['current']})")
            check(m['state'] == 'idle', 'nothing ran: state idle')
            check(m['latest'] == '-', 'no release offered')

        ok, resp = emu.ipc.send_command('update check')
        check(not ok and resp == 'ERR 409 updates-off',
              f'update check is refused while off: {resp!r}')

        ok, resp = emu.ipc.send_command('update')
        check(not ok and resp.startswith('ERR 400'),
              f'update with no subcommand is a usage error: {resp!r}')

        ok, resp = emu.ipc.send_command('help update')
        check(ok and 'update status' in resp,
              f'help update describes the command: {resp!r}')

    if failures:
        print(f'{len(failures)} check(s) failed')
        return 1
    print('All update IPC checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
