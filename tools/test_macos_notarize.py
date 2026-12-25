#!/usr/bin/env python3
"""Runs tools/macos_notarize.sh against a stand-in for xcrun.

Part of `make e2e_test` (test/integrated/release_scripts/test.sh). No network
and no Apple tools: the stand-in answers each call with the next line of a
script and records what it was asked.
"""

import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "macos_notarize.sh")

# Answers: "<exit code>|<stdout>", one file per kind of call; the last line
# repeats. Every call also writes a warning to stderr.
XCRUN = """#!/bin/bash
echo "warning: from xcrun" >&2
kind=$2
echo "$kind $3" >>"$FAKE/calls"
answers="$FAKE/$kind"
line=$(head -1 "$answers")
[ "$(wc -l <"$answers")" -le 1 ] || {
  tail -n +2 "$answers" >"$answers.rest"
  mv "$answers.rest" "$answers"
}
printf '%s\\n' "${line#*|}"
exit "${line%%|*}"
"""

SUBMITTED = '0|{"id": "id-1"}'
ACCEPTED = '0|{"status": "Accepted"}'
IN_PROGRESS = '0|{"status": "In Progress"}'


class MacosNotarize(unittest.TestCase):

    def notarize(self, submit, info, staple, files=("a.dmg",)):
        with tempfile.TemporaryDirectory() as fake:
            xcrun = os.path.join(fake, "xcrun")
            with open(xcrun, "w", encoding="utf-8") as f:
                f.write(XCRUN)
            os.chmod(xcrun, 0o755)
            for kind, lines in (("submit", submit), ("info", info),
                                ("staple", staple)):
                with open(os.path.join(fake, kind), "w",
                          encoding="utf-8") as f:
                    f.write("\n".join(lines) + "\n")
            env = dict(os.environ, FAKE=fake, KONCPC_NOTARY_WAIT_S="0",
                       PATH=fake + os.pathsep + os.environ["PATH"],
                       APPLE_ID="i", APPLE_TEAM_ID="t",
                       APPLE_APP_PASSWORD="p")
            done = subprocess.run(["bash", SCRIPT, *files], env=env,
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=120,
                                  check=False)
            with open(os.path.join(fake, "calls"), encoding="utf-8") as f:
                calls = f.read().split("\n")[:-1]
            return done.returncode, calls, done.stdout.decode()

    def test_accepted_is_stapled(self):
        code, calls, out = self.notarize([SUBMITTED], [IN_PROGRESS, ACCEPTED],
                                         ["0|"])
        self.assertEqual(0, code, out)
        self.assertEqual(
            ["submit a.dmg", "info id-1", "info id-1", "staple a.dmg"], calls)

    def test_transient_failures_are_retried(self):
        code, _, out = self.notarize(
            ["1|network down", SUBMITTED],
            ["1|", "0|not json", "0|[]", ACCEPTED], ["65|", "0|"])
        self.assertEqual(0, code, out)

    def test_a_refusal_fails(self):
        for status in ("Invalid", "Rejected"):
            code, calls, out = self.notarize(
                [SUBMITTED], [f'0|{{"status": "{status}"}}'], ["0|"])
            self.assertEqual(1, code, out)
            self.assertNotIn("staple a.dmg", calls)

    def test_no_submission_no_answer_or_no_ticket_fails(self):
        for submit, info, staple in (
                (["1|"], [ACCEPTED], ["0|"]),
                ([SUBMITTED], [IN_PROGRESS], ["0|"]),
                ([SUBMITTED], [ACCEPTED], ["65|"])):
            code, _, out = self.notarize(submit, info, staple)
            self.assertEqual(1, code, out)

    def test_every_file_must_be_accepted_and_a_zip_is_not_stapled(self):
        submit = [SUBMITTED, '0|{"id": "id-2"}']
        code, calls, out = self.notarize(submit, [ACCEPTED], ["0|"],
                                         ("a.zip", "a.dmg"))
        self.assertEqual(0, code, out)
        self.assertIn("info id-2", calls)
        self.assertNotIn("staple a.zip", calls)
        code, _, out = self.notarize(
            submit, [ACCEPTED, '0|{"status": "Invalid"}'], ["0|"],
            ("a.zip", "a.dmg"))
        self.assertEqual(1, code, out)


if __name__ == "__main__":
    unittest.main()
