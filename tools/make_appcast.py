#!/usr/bin/env python3
"""Build appcast.xml, the update feed served at the address in
`update::kFeedUrl` (src/update_core.h).

  make_appcast.py --releases releases.json --sigs DIR --out appcast.xml
                  [--max-items 10] [--min-macos 13.0] [--zsync-list FILE]

--releases is the JSON of GitHub's releases API
(`gh api repos/ikari-pl/konCePCja/releases`). --sigs is a directory holding
<tag>.edsig, each release's konCePCja.dmg.edsig asset as downloaded. The
macOS release job uploads that asset only after the DMG is notarized and
stapled, and writes it with Sparkle's sign_update:

  sparkle:edSignature="<base64>" length="<bytes>"
      [sparkle:minimumSystemVersion="<the bundle's LSMinimumSystemVersion>"]

A release is listed when its tag is exactly vX.Y.Z, it is neither a draft
nor a prerelease, all platform downloads and the Mac signature are uploaded,
and its signature file is there, well formed, and gives the DMG asset's own
size as its length. Anything else is left out (with a note on stderr), so
the feed never offers a release that is not finished. Newest version first,
at most --max-items.

The feed is what update::parse_appcast (src/update_core.cpp) and Sparkle 2
read; the links are the release page, which update::safe_link accepts.
--min-macos (default 13.0, the makefile's MACOSX_DEPLOYMENT_TARGET) is the
sparkle:minimumSystemVersion of a release whose signature file names none.

No network: the caller downloads both inputs (see .github/workflows/pages.yml).
"""

import argparse
import base64
import binascii
import datetime
import email.utils
import json
import os
import re
import sys

REPO_URL = "https://github.com/ikari-pl/konCePCja"
SITE_URL = "https://koncepcja.link/"
DMG = "konCePCja.dmg"
EDSIG = DMG + ".edsig"
WINDOWS = {"Win32": "windows-x86", "x64": "windows-x64", "ARM64": "windows-arm64"}


def installer(arch):
    return f"koncepcja-windows-{arch}-setup.exe"


SPARKLE_NS = "http://www.andymatuschak.org/xml-namespaces/sparkle"

TAG_RE = re.compile(r"v(\d+)\.(\d+)\.(\d+)")
MACOS_RE = re.compile(r"\d+(\.\d+){0,2}")
SIG_FIELD_RE = re.compile(r'\s*([A-Za-z:]+)="([^"]*)"')
SIG_FIELDS = ("sparkle:edSignature", "length", "sparkle:minimumSystemVersion")


def esc(s):
    """`s` safe as XML text or as a double- or single-quoted attribute."""
    return (s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
            .replace('"', "&quot;").replace("'", "&apos;"))


def note(msg):
    print(f"make_appcast: {msg}", file=sys.stderr)


def parse_sig(text):
    """The fields of one .edsig file, or None when it is not exactly what
    sign_update writes (plus the optional minimum macOS)."""
    text = text.strip()
    fields = {}
    pos = 0
    while pos < len(text):
        m = SIG_FIELD_RE.match(text, pos)
        if not m or m.group(1) not in SIG_FIELDS or m.group(1) in fields:
            return None
        fields[m.group(1)] = m.group(2)
        pos = m.end()
    sig = fields.get("sparkle:edSignature")
    length = fields.get("length")
    if sig is None or length is None:
        return None
    try:
        if len(base64.b64decode(sig, validate=True)) != 64:  # Ed25519
            return None
    except (binascii.Error, ValueError):
        return None
    if not re.fullmatch(r"[1-9]\d*", length):
        return None
    minos = fields.get("sparkle:minimumSystemVersion")
    if minos is not None and not MACOS_RE.fullmatch(minos):
        return None
    return {"signature": sig, "length": int(length), "min_macos": minos}


def pub_date(iso):
    """GitHub's "2026-12-20T18:30:05Z" as RFC 822, the date RSS wants."""
    when = datetime.datetime.strptime(iso, "%Y-%m-%dT%H:%M:%SZ")
    return email.utils.format_datetime(
        when.replace(tzinfo=datetime.timezone.utc))


APPIMAGE_ARCHES = ("x86_64", "aarch64")
LAST_WITHOUT_ZSYNC = (6, 14, 0)


def required_assets(version):
    """Match the filenames in the three platform publish jobs."""
    # Releases through 6.14.0 predate AppImageUpdate.
    suffixes = ("", ".zsync") if tuple(map(int, version.split("."))) > LAST_WITHOUT_ZSYNC else ("",)
    return {
        DMG, EDSIG,
        *(f"koncepcja-windows-{arch}.zip" for arch in ("Win32", "x64", "ARM64")),
        *(f"konCePCja-{version}-{arch}.AppImage{suffix}"
          for arch in APPIMAGE_ARCHES for suffix in suffixes),
        *(f"koncepcja_{version}-1_{arch}.deb" for arch in ("amd64", "arm64")),
    }


def candidates(releases, sigs_dir):
    """(version tuple, release, signature fields, RFC 822 date) for every
    listable release."""
    out = []
    for rel in releases:
        tag = rel.get("tag_name")
        if not isinstance(tag, str):
            continue
        m = TAG_RE.fullmatch(tag)
        if not m or rel.get("draft") or rel.get("prerelease"):
            continue
        assets = {a.get("name"): a for a in rel.get("assets") or []
                  if a.get("state") == "uploaded"
                  and isinstance(a.get("size"), int) and a["size"] > 0}
        if EDSIG not in assets:
            continue
        missing = required_assets(tag[1:]) - assets.keys()
        if missing:
            note(f"{tag}: awaiting {', '.join(sorted(missing))}")
            continue
        path = os.path.join(sigs_dir, tag + ".edsig")
        try:
            with open(path, encoding="utf-8") as f:
                sig = parse_sig(f.read())
        except (OSError, UnicodeDecodeError) as e:
            note(f"{tag}: left out, cannot read {path}: {e}")
            continue
        if sig is None:
            note(f"{tag}: left out, {EDSIG} is not what sign_update writes")
            continue
        if sig["length"] != assets[DMG].get("size"):
            note(f"{tag}: left out, {EDSIG} signs {sig['length']} bytes but "
                 f"{DMG} is {assets[DMG].get('size')}")
            continue
        # The Windows job uploads the installers and signatures before
        # the ZIPs. Older, ZIP-only releases keep their original feed item.
        windows = {}
        if any(installer(a) in assets for a in WINDOWS):
            for arch, platform in WINDOWS.items():
                filename = installer(arch)
                if filename not in assets or filename + ".edsig" not in assets:
                    break
                try:
                    path = os.path.join(sigs_dir, tag + "." + arch + ".edsig")
                    with open(path, encoding="utf-8") as f:
                        signed = parse_sig(f.read())
                except (OSError, UnicodeDecodeError):
                    break
                if not signed or signed["length"] != assets[filename]["size"]:
                    break
                windows[platform] = (filename, signed)
            if len(windows) != len(WINDOWS):
                note(f"{tag}: awaiting complete signed Windows installers")
                continue
        sig["windows"] = windows
        try:
            date = pub_date(rel.get("published_at"))
        except (TypeError, ValueError) as e:
            note(f"{tag}: left out, bad published_at "
                 f"{rel.get('published_at')!r}: {e}")
            continue
        out.append((tuple(int(g) for g in m.groups()), rel, sig, date))
    out.sort(key=lambda c: c[0], reverse=True)
    return out


def build_feed(releases, sigs_dir, max_items=10, min_macos="13.0"):
    return render_feed(candidates(releases, sigs_dir)[:max_items], min_macos)


def zsync_list(selected):
    """Pages downloads only the control files for the first feed item."""
    if not selected or selected[0][0] <= LAST_WITHOUT_ZSYNC:
        return ""
    tag = selected[0][1]["tag_name"]
    return "".join(f"{tag} konCePCja-{tag[1:]}-{arch}.AppImage.zsync "
                   f"konCePCja-{arch}.AppImage.zsync\n"
                   for arch in APPIMAGE_ARCHES)


def render_feed(selected, min_macos):
    if not MACOS_RE.fullmatch(min_macos):
        raise ValueError(f"--min-macos {min_macos!r} is not a macOS version")
    lines = [
        '<?xml version="1.0" encoding="utf-8"?>',
        f'<rss version="2.0" xmlns:sparkle="{SPARKLE_NS}">',
        "  <channel>",
        "    <title>konCePCja</title>",
        f"    <link>{esc(SITE_URL)}</link>",
        "    <description>konCePCja releases</description>",
        "    <language>en</language>",
    ]
    for version, rel, sig, date in selected:
        v = ".".join(str(n) for n in version)
        tag = rel["tag_name"]
        page = f"{REPO_URL}/releases/tag/{tag}"
        dmg_url = f"{REPO_URL}/releases/download/{tag}/{DMG}"
        lines += [
            "    <item>",
            f"      <title>konCePCja {esc(v)}</title>",
            f"      <link>{esc(page)}</link>",
            f"      <sparkle:version>{esc(v)}</sparkle:version>",
            f"      <sparkle:shortVersionString>{esc(v)}"
            "</sparkle:shortVersionString>",
            f"      <sparkle:releaseNotesLink>{esc(page)}"
            "</sparkle:releaseNotesLink>",
            f"      <pubDate>{esc(date)}</pubDate>",
            "      <sparkle:minimumSystemVersion>"
            f"{esc(sig['min_macos'] or min_macos)}"
            "</sparkle:minimumSystemVersion>",
            f'      <enclosure url="{esc(dmg_url)}"'
            ' type="application/octet-stream" sparkle:os="macos"'
            f' sparkle:edSignature="{esc(sig["signature"])}"'
            f' length="{sig["length"]}"/>',
            "    </item>",
        ]
        # Separate items keep the Mac minimum system version off Windows.
        # WinSparkle chooses the matching enclosure in the Windows item.
        if sig["windows"]:
            lines += [
                "    <item>",
                f"      <title>konCePCja {esc(v)} for Windows</title>",
                f"      <sparkle:version>{esc(v)}</sparkle:version>",
                f"      <sparkle:shortVersionString>{esc(v)}</sparkle:shortVersionString>",
                f"      <pubDate>{esc(date)}</pubDate>",
            ]
            for platform, (filename, signed) in sig["windows"].items():
                url = f"{REPO_URL}/releases/download/{tag}/{filename}"
                lines.append(
                    f'      <enclosure url="{esc(url)}" type="application/octet-stream"'
                    f' sparkle:os="{platform}" length="{signed["length"]}"'
                    f' sparkle:edSignature="{esc(signed["signature"])}"/>')
            lines.append("    </item>")
    lines += ["  </channel>", "</rss>", ""]
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--releases", required=True,
                    help="JSON from the GitHub releases API")
    ap.add_argument("--sigs", required=True,
                    help="directory of <tag>.edsig files")
    ap.add_argument("--out", required=True, help="appcast.xml to write")
    ap.add_argument("--zsync-list", help="write tag, release asset and Pages name per architecture")
    ap.add_argument("--max-items", type=int, default=10)
    ap.add_argument("--min-macos", default="13.0",
                    help="minimum macOS of a release whose .edsig names none")
    args = ap.parse_args(argv)
    with open(args.releases, encoding="utf-8") as f:
        releases = json.load(f)
    if not isinstance(releases, list):
        note(f"{args.releases} is not a list of releases")
        return 1
    try:
        selected = candidates(releases, args.sigs)[:args.max_items]
        xml = render_feed(selected, args.min_macos)
    except ValueError as e:
        note(str(e))
        return 1
    count = xml.count("<item>")
    if count == 0:
        note("no signed release found; the feed lists none")
    tmp = args.out + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(xml)
    os.replace(tmp, args.out)
    if args.zsync_list:
        with open(args.zsync_list, "w", encoding="utf-8") as f:
            f.write(zsync_list(selected))
    print(f"make_appcast: wrote {args.out} with {count} item(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
