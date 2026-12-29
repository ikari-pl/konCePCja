#!/usr/bin/env python3
"""Tests for tools/make_appcast.py. No network: every release list is a file
under tools/testdata/appcast/ or built in the test.

Run: python3 tools/test_make_appcast.py (test/integrated/make_appcast/test.sh
runs it inside `make e2e_test`).

tools/testdata/appcast/expected.xml is the feed this script generates from
releases.json and sigs/. The C++ test UpdateCore.ParsesGeneratedFeed reads
that same file with update::parse_appcast, so test_expected_feed_is_current
keeps the two sides on one feed. After a deliberate change to the output,
regenerate it with:

  python3 tools/make_appcast.py --releases tools/testdata/appcast/releases.json \
    --sigs tools/testdata/appcast/sigs --out tools/testdata/appcast/expected.xml
"""

import base64
import json
import os
import re
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import make_appcast  # noqa: E402

DATA = os.path.join(HERE, "testdata", "appcast")
SPARKLE = "{http://www.andymatuschak.org/xml-namespaces/sparkle}"


def sig_line(n, length, extra=""):
    sig = base64.b64encode(bytes([n]) * 64).decode()
    return f'sparkle:edSignature="{sig}" length="{length}"{extra}\n'


def release(tag, *, signed=True, draft=False, prerelease=False,
            date="2026-12-01T10:00:00Z", size=1000):
    assets = [{"name": "konCePCja.dmg", "size": size}]
    if signed:
        assets.append({"name": "konCePCja.dmg.edsig", "size": 120})
    v = tag[1:]
    for name in ("koncepcja-windows-Win32.zip", "koncepcja-windows-x64.zip",
                 "koncepcja-windows-ARM64.zip", f"konCePCja-{v}-x86_64.AppImage",
                 f"konCePCja-{v}-aarch64.AppImage", f"koncepcja_{v}-1_amd64.deb",
                 f"koncepcja_{v}-1_arm64.deb"):
        assets.append({"name": name, "size": 2000})
    for asset in assets:
        asset["state"] = "uploaded"
    return {"tag_name": tag, "draft": draft, "prerelease": prerelease,
            "published_at": None if draft else date, "assets": assets}


def build(releases, sigs, **kwargs):
    """The feed for `releases`, with `sigs` ({tag: file text}) as the
    downloaded signature files."""
    with tempfile.TemporaryDirectory() as d:
        for tag, text in sigs.items():
            with open(os.path.join(d, tag + ".edsig"), "w") as f:
                f.write(text)
        return make_appcast.build_feed(releases, d, **kwargs)


def items(xml):
    return ET.fromstring(xml).find("channel").findall("item")


def versions(xml):
    return [i.find(SPARKLE + "shortVersionString").text for i in items(xml)]


# update::safe_link's rules (src/update_core.cpp), restated: under one of
# the two prefixes, and nothing in the rest that could leave it.
ALLOWED = ("https://github.com/ikari-pl/konCePCja/",
           "https://koncepcja.link/")


def safe_link(link):
    prefix = next((p for p in ALLOWED if link.startswith(p)), None)
    if prefix is None:
        return False
    path = link[len(prefix):]
    if any(ord(c) <= 0x20 or ord(c) == 0x7f or c in "\\@:?#" for c in path):
        return False
    if re.search(r"%(2[eEfF]|5[cC])", path):
        return False
    segments = path.split("/")
    for i, seg in enumerate(segments):
        if seg in (".", ".."):
            return False
        if seg == "" and i < len(segments) - 1:
            return False
    return True


class MakeAppcastTest(unittest.TestCase):

    def fixture(self):
        with open(os.path.join(DATA, "releases.json")) as f:
            return json.load(f)

    def test_only_signed_v_releases(self):
        # The fixture: v6.10.0 and v6.9.0 signed, v6.9.1 unsigned, `latest`
        # signed, v6.11.0-rc1 a signed prerelease, v6.12.0 a signed draft.
        xml = make_appcast.build_feed(self.fixture(),
                                      os.path.join(DATA, "sigs"))
        self.assertEqual(["6.10.0", "6.9.0"], versions(xml))

    def test_prerelease_and_draft_skipped_even_with_plain_tag(self):
        rels = [release("v7.0.0", prerelease=True),
                release("v7.1.0", draft=True),
                release("v6.0.0")]
        sigs = {t: sig_line(1, 1000) for t in ("v7.0.0", "v7.1.0", "v6.0.0")}
        self.assertEqual(["6.0.0"], versions(build(rels, sigs)))

    def test_tags_must_be_exactly_v_x_y_z(self):
        tags = ["latest", "6.1.0", "v6.1", "v6.1.0.1", "v6.1.0-rc1",
                "v6.1.0 ", "V6.1.0", "v6.2.0"]
        rels = [release(t) for t in tags]
        sigs = {t: sig_line(1, 1000) for t in tags}
        self.assertEqual(["6.2.0"], versions(build(rels, sigs)))

    def test_order_and_cap(self):
        # API order is not version order, and 6.10 is above 6.9.
        tags = [f"v6.{m}.{p}" for m in (8, 9, 10, 11) for p in (0, 1, 2)]
        shuffled = tags[5:] + tags[:5]
        rels = [release(t) for t in shuffled]
        sigs = {t: sig_line(1, 1000) for t in tags}
        got = versions(build(rels, sigs))
        self.assertEqual(10, len(got))
        expected = [t[1:] for t in reversed(tags)][:10]
        self.assertEqual(expected, got)
        self.assertEqual(["6.11.2", "6.11.1"],
                         versions(build(rels, sigs, max_items=2)))

    def test_release_with_asset_but_no_downloaded_file_is_skipped(self):
        rels = [release("v6.1.0"), release("v6.2.0")]
        self.assertEqual(["6.1.0"],
                         versions(build(rels, {"v6.1.0": sig_line(1, 1000)})))

    def test_release_without_dmg_is_skipped(self):
        rel = release("v6.2.0")
        rel["assets"] = [a for a in rel["assets"]
                         if a["name"] != "konCePCja.dmg"]
        self.assertEqual([], versions(build([rel],
                                            {"v6.2.0": sig_line(1, 1000)})))

    def test_both_zsync_files_required_after_last_legacy_release(self):
        old = release("v6.14.0")
        new = release("v6.14.1")
        sigs = {r["tag_name"]: sig_line(1, 1000) for r in (old, new)}
        for arch in ("x86_64", "aarch64"):
            asset = {"name": f"konCePCja-6.14.1-{arch}.AppImage.zsync",
                     "size": 0, "state": "uploaded"}
            new["assets"].append(asset)
            self.assertEqual(["6.14.0"], versions(build([new, old], sigs)))
            asset["size"] = 100
            asset["state"] = "starter"
            self.assertEqual(["6.14.0"], versions(build([new, old], sigs)))
            asset["state"] = "uploaded"
        self.assertEqual(["6.14.1", "6.14.0"], versions(build([new, old], sigs)))

    def test_pages_controls_follow_the_feed_through_a_partial_release(self):
        old, new = release("v6.15.0"), release("v6.16.0")
        for rel in (old, new):
            version = rel["tag_name"][1:]
            for arch in ("x86_64", "aarch64"):
                name = f"konCePCja-{version}-{arch}.AppImage.zsync"
                rel["assets"].append({"name": name, "size": 100, "state": "uploaded"})

        with tempfile.TemporaryDirectory() as d:
            releases = os.path.join(d, "releases.json")
            feed = os.path.join(d, "appcast.xml")
            controls = os.path.join(d, "controls")
            for tag in ("v6.14.0", "v6.15.0", "v6.16.0"):
                with open(os.path.join(d, tag + ".edsig"), "w") as f:
                    f.write(sig_line(1, 1000))

            def check(rels, version, arches=("x86_64", "aarch64")):
                with open(releases, "w") as f:
                    json.dump(rels, f)
                self.assertEqual(0, make_appcast.main([
                    "--releases", releases, "--sigs", d, "--out", feed,
                    "--zsync-list", controls]))
                with open(feed) as f:
                    self.assertEqual(version, versions(f.read())[0])
                with open(controls) as f:
                    self.assertEqual([
                        f"v{version} konCePCja-{version}-{arch}.AppImage.zsync "
                        f"konCePCja-{arch}.AppImage.zsync" for arch in arches
                    ], f.read().splitlines())

            # Both AppImages are ready, but a different package is still uploading.
            deb = next(a for a in new["assets"] if a["name"].endswith(".deb"))
            deb["state"] = "starter"
            check([old, new], "6.15.0")
            deb["state"] = "uploaded"
            check([old, new], "6.16.0")
            check([release("v6.14.0")], "6.14.0", arches=())

    def test_last_upload_on_any_platform_unlocks_the_release(self):
        old = release("v6.1.0")
        new = release("v6.2.0")
        sigs = {r["tag_name"]: sig_line(1, 1000) for r in (old, new)}
        for asset in new["assets"]:
            for change in ({"state": "starter"}, {"size": 0},
                           {"name": "another-version-" + asset["name"]}):
                with self.subTest(asset=asset["name"], change=change):
                    saved = asset.copy()
                    asset.update(change)
                    self.assertEqual(["6.1.0"], versions(build([new, old], sigs)))
                    asset.update(saved)
        self.assertEqual(["6.2.0", "6.1.0"], versions(build([new, old], sigs)))

    def test_installer_signatures_match_the_cpu_and_the_asset(self):
        tag = "v6.15.0"
        new = release(tag)
        for arch in ("x86_64", "aarch64"):
            new["assets"].append({
                "name": f"konCePCja-{tag[1:]}-{arch}.AppImage.zsync",
                "state": "uploaded", "size": 100,
            })
        sigs = {tag: sig_line(1, 1000)}
        for n, arch in enumerate(("Win32", "x64", "ARM64"), 1):
            name = f"koncepcja-windows-{arch}-setup.exe"
            new["assets"].extend([
                {"name": name, "state": "uploaded", "size": 5000 + n},
                {"name": name + ".edsig", "state": "uploaded", "size": 120},
            ])
            self.assertFalse(items(build([new], sigs)))
            sigs[tag + "." + arch] = sig_line(n, 5000 + n)
        mac, win = items(build([new], sigs))
        self.assertEqual("macos", mac.find("enclosure").get(SPARKLE + "os"))
        self.assertIsNone(win.find(SPARKLE + "minimumSystemVersion"))
        targets = {e.get(SPARKLE + "os"): e for e in win.findall("enclosure")}
        for n, (arch, cpu) in enumerate((("Win32", "x86"), ("x64", "x64"),
                                          ("ARM64", "arm64")), 1):
            e = targets["windows-" + cpu]
            self.assertTrue(e.get("url").endswith(f"/{tag}/koncepcja-windows-{arch}-setup.exe"))
            self.assertEqual(str(5000 + n), e.get("length"))
            self.assertEqual(bytes([n]) * 64, base64.b64decode(e.get(SPARKLE + "edSignature")))
        for invalid in ("invalid", sig_line(1, 9999)):
            sigs[tag + ".x64"] = invalid
            self.assertFalse(items(build([new], sigs)))

    def test_bad_signature_files_are_skipped(self):
        bad = {
            "v6.1.0": "",
            "v6.2.0": 'sparkle:edSignature="not base64!" length="1000"\n',
            "v6.3.0": sig_line(1, 999),  # the DMG asset is 1000 bytes
            "v6.4.0": 'sparkle:edSignature="QUJD" length="1000"\n',  # 3 bytes
            "v6.5.0": sig_line(1, 1000, ' sparkle:minimumSystemVersion="x"'),
            "v6.6.0": sig_line(1, 1000, ' foo="bar"'),
            "v6.7.0": sig_line(1, 1000).replace('length="1000"',
                                                'length="1000" length="1"'),
        }
        rels = [release(t) for t in bad] + [release("v6.0.0")]
        bad["v6.0.0"] = sig_line(1, 1000)
        self.assertEqual(["6.0.0"], versions(build(rels, bad)))

    def test_bad_published_at_is_skipped(self):
        # One release with a date GitHub would never send must not stop the
        # feed (and with it every Pages deploy).
        rels = [release("v6.1.0", date="21 Dec 2026"),
                release("v6.2.0", date=12345),
                release("v6.3.0", date=None),
                release("v6.0.0")]
        sigs = {r["tag_name"]: sig_line(1, 1000) for r in rels}
        self.assertEqual(["6.0.0"], versions(build(rels, sigs)))

    def test_item_fields(self):
        sig = base64.b64encode(bytes([7]) * 64).decode()
        rels = [release("v6.10.0", date="2026-12-20T18:30:05Z", size=4242)]
        xml = build(rels, {"v6.10.0": sig_line(7, 4242)})
        (item,) = items(xml)
        page = "https://github.com/ikari-pl/konCePCja/releases/tag/v6.10.0"
        self.assertEqual("konCePCja 6.10.0", item.find("title").text)
        self.assertEqual(page, item.find("link").text)
        self.assertEqual(page, item.find(SPARKLE + "releaseNotesLink").text)
        self.assertEqual("6.10.0", item.find(SPARKLE + "version").text)
        self.assertEqual("6.10.0",
                         item.find(SPARKLE + "shortVersionString").text)
        self.assertEqual("Sun, 20 Dec 2026 18:30:05 +0000",
                         item.find("pubDate").text)
        self.assertEqual("13.0",
                         item.find(SPARKLE + "minimumSystemVersion").text)
        enc = item.find("enclosure")
        self.assertEqual("https://github.com/ikari-pl/konCePCja/releases/"
                         "download/v6.10.0/konCePCja.dmg", enc.get("url"))
        self.assertEqual("application/octet-stream", enc.get("type"))
        self.assertEqual("macos", enc.get(SPARKLE + "os"))
        self.assertEqual(sig, enc.get(SPARKLE + "edSignature"))
        self.assertEqual("4242", enc.get("length"))

    def test_links_pass_safe_link(self):
        xml = make_appcast.build_feed(self.fixture(),
                                      os.path.join(DATA, "sigs"))
        for item in items(xml):
            for link in (item.find("link").text,
                         item.find(SPARKLE + "releaseNotesLink").text):
                self.assertTrue(safe_link(link), link)
        # The restated rules do reject what update::safe_link rejects.
        for bad in ("https://evil.example/", ALLOWED[0] + "../x",
                    ALLOWED[0] + "a?b", ALLOWED[0] + "%2e%2e/x",
                    ALLOWED[1] + "a//b", ALLOWED[1] + "a b"):
            self.assertFalse(safe_link(bad), bad)

    def test_minimum_system_version(self):
        rels = [release("v6.1.0"), release("v6.2.0")]
        sigs = {"v6.1.0": sig_line(1, 1000),
                "v6.2.0": sig_line(1, 1000,
                                   ' sparkle:minimumSystemVersion="14.2"')}
        got = [i.find(SPARKLE + "minimumSystemVersion").text
               for i in items(build(rels, sigs, min_macos="12.0"))]
        # The release's own (from its bundle) wins over --min-macos.
        self.assertEqual(["14.2", "12.0"], got)
        with self.assertRaises(ValueError):
            build(rels, sigs, min_macos="13; rm")

    def test_xml_is_well_formed_and_escaped(self):
        self.assertEqual("a&amp;b&lt;c&gt;&quot;&apos;",
                         make_appcast.esc("a&b<c>\"'"))
        xml = make_appcast.build_feed(self.fixture(),
                                      os.path.join(DATA, "sigs"))
        root = ET.fromstring(xml)  # raises if not well formed
        self.assertEqual("rss", root.tag)
        self.assertTrue(xml.startswith('<?xml version="1.0" '
                                       'encoding="utf-8"?>\n<rss'))
        self.assertLess(xml.find("<rss"), 512)  # parse_appcast's sniff

    def test_empty_feed_is_still_a_feed(self):
        xml = build([], {})
        self.assertEqual([], items(xml))
        self.assertEqual("rss", ET.fromstring(xml).tag)

    def test_expected_feed_is_current(self):
        xml = make_appcast.build_feed(self.fixture(),
                                      os.path.join(DATA, "sigs"))
        with open(os.path.join(DATA, "expected.xml"), encoding="utf-8",
                  newline="") as f:
            self.assertEqual(f.read(), xml,
                             "regenerate expected.xml (see this file's "
                             "docstring)")

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "appcast.xml")
            rc = make_appcast.main(["--releases",
                                    os.path.join(DATA, "releases.json"),
                                    "--sigs", os.path.join(DATA, "sigs"),
                                    "--out", out, "--max-items", "1"])
            self.assertEqual(0, rc)
            with open(out, encoding="utf-8") as f:
                self.assertEqual(["6.10.0"], versions(f.read()))


if __name__ == "__main__":
    unittest.main()
