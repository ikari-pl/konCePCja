// The licence text a release carries must be the project's own.
//
// WHY THIS TEST EXISTS: the tree kept the stock GPLv2 text as COPYING.txt from
// its Caprice32 origin long after the clean-room cutover moved the project to
// the konCePCja Source License (LICENSE.md), and the archive targets in the
// makefile copied that COPYING.txt into every release and source package —
// GPLv2 text shipped next to binaries licensed under something else
// (beads-7hcq). debian/copyright likewise still described the caprice32
// package as GPL-2.0+. Nothing compiled or ran differently, so nothing
// noticed. This pins the artefacts a release is built from.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

namespace {

std::string source_dir() {
#ifdef KONCPC_SOURCE_DIR
  return KONCPC_SOURCE_DIR;
#else
  return ".";
#endif
}

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return "";
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

}  // namespace

TEST(LicenceFiles, TheGplTextIsGoneFromTheTree) {
  EXPECT_FALSE(std::filesystem::exists(source_dir() + "/COPYING.txt"))
      << "COPYING.txt was the stock GPLv2 text inherited from Caprice32; the "
         "project's licence is LICENSE.md (see NOTICE.md for the provenance)";
  EXPECT_TRUE(std::filesystem::exists(source_dir() + "/LICENSE.md"));
  EXPECT_TRUE(std::filesystem::exists(source_dir() + "/NOTICE.md"));
}

TEST(LicenceFiles, EveryArchiveTargetShipsTheProjectLicenceAndNotice) {
  std::string const makefile = read_file(source_dir() + "/makefile");
  ASSERT_FALSE(makefile.empty()) << "could not read the makefile";
  EXPECT_FALSE(contains(makefile, "COPYING.txt"))
      << "an archive target still copies the GPLv2 text into a release";

  // Every `cp` that stages README.md into an archive stages the licence and
  // the notice beside it: the MinGW zip, the macOS zip, the source package.
  std::istringstream lines(makefile);
  std::string line;
  int archive_copies = 0;
  while (std::getline(lines, line)) {
    if (!contains(line, "cp ") || !contains(line, "README.md")) continue;
    if (!contains(line, "ARCHIVE_DIR") && !contains(line, "SRC_PACKAGE_DIR"))
      continue;
    ++archive_copies;
    EXPECT_TRUE(contains(line, "LICENSE.md")) << line;
    EXPECT_TRUE(contains(line, "NOTICE.md")) << line;
  }
  EXPECT_EQ(3, archive_copies)
      << "expected the MinGW, macOS and source-package targets";

  // The macOS .app bundle is packaged by its own target, not an archive cp:
  // it carried the ROMs and resources and no licence at all.
  EXPECT_TRUE(contains(
      makefile,
      "cp LICENSE.md NOTICE.md README.md $(BUNDLE_DIR)/Contents/Resources/"))
      << "the app bundle must carry the project's licence and notice";
}

// The packages carry the files tools/runtime_files.txt lists and no others
// (beads-pfwk): they copied resources/ and rom/ whole before, Linux menu
// entries into the Windows zip included. So the list has to follow the
// tree: a file it names must exist, and a keymap added to the tree must be
// named, or no package will have it.
TEST(PackageContents, TheRuntimeFileListMatchesTheTree) {
  std::istringstream lines(
      read_file(source_dir() + "/tools/runtime_files.txt"));
  std::set<std::string> listed;
  std::string line;
  while (std::getline(lines, line)) {
    // A Windows checkout may give this file CRLF line endings.
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    const std::string macos = "macos: ";
    if (line.compare(0, macos.size(), macos) == 0) line.erase(0, macos.size());
    EXPECT_TRUE(std::filesystem::is_regular_file(source_dir() + "/" + line))
        << "listed, but not in the tree: " << line;
    listed.insert(line);
  }
  ASSERT_FALSE(listed.empty()) << "could not read tools/runtime_files.txt";

  // Keymaps only: rom/ is also where people put ROMs of their own.
  int in_tree = 0;
  for (const auto& entry : std::filesystem::directory_iterator(
           source_dir() + "/resources/keymaps")) {
    if (entry.path().extension() != ".map") continue;
    ++in_tree;
    std::string const name =
        "resources/keymaps/" + entry.path().filename().string();
    EXPECT_TRUE(listed.count(name)) << "in the tree, but not listed: " << name;
  }
  EXPECT_GT(in_tree, 0);
}

// README.md sends binary users to docs/ipc-protocol.md, the only full IPC
// reference, and no archive carried it: a dead link in every release
// (beads-x9fk). Each target stages it at docs/ beside README.md, so the
// relative link resolves.
TEST(LicenceFiles, EveryArchiveShipsTheIpcReferenceTheReadmeLinks) {
  std::string const readme = read_file(source_dir() + "/README.md");
  ASSERT_TRUE(contains(readme, "(docs/ipc-protocol.md)"))
      << "README.md no longer links docs/ipc-protocol.md; update this test";
  std::string const makefile = read_file(source_dir() + "/makefile");
  ASSERT_FALSE(makefile.empty());
  auto count = [&](const std::string& needle) {
    int n = 0;
    for (size_t at = makefile.find(needle); at != std::string::npos;
         at = makefile.find(needle, at + 1)) {
      ++n;
    }
    return n;
  };
  EXPECT_EQ(2, count("cp docs/ipc-protocol.md $(ARCHIVE_DIR)/docs/"))
      << "the MinGW and macOS zips";
  EXPECT_EQ(1, count("cp docs/ipc-protocol.md $(SRC_PACKAGE_DIR)/docs/"))
      << "the source package";
  EXPECT_EQ(1, count("cp docs/ipc-protocol.md "
                     "$(BUNDLE_DIR)/Contents/Resources/docs/"))
      << "the app bundle, beside its README.md";
  std::string const msvc =
      read_file(source_dir() + "/.github/workflows/msvc.yml");
  EXPECT_TRUE(contains(msvc, "Copy-Item docs/ipc-protocol.md \"$stage/docs/\""))
      << "the MSVC zip";
}

TEST(LicenceFiles, TheWindowsZipShipsTheProjectLicenceAndNotice) {
  // The MSVC workflow packages its own zip (not via the makefile); it copied
  // the third-party licences and none of the program's own.
  std::string const msvc =
      read_file(source_dir() + "/.github/workflows/msvc.yml");
  ASSERT_FALSE(msvc.empty()) << "could not read the MSVC workflow";
  EXPECT_TRUE(
      contains(msvc, "Copy-Item LICENSE.md, NOTICE.md, README.md $stage"))
      << "the Windows release zip must stage LICENSE.md and NOTICE.md";
  EXPECT_FALSE(contains(msvc, "COPYING.txt"));
}

TEST(LicenceFiles, DebianCopyrightDescribesThisProjectNotCaprice32) {
  std::string const copyright = read_file(source_dir() + "/debian/copyright");
  ASSERT_FALSE(copyright.empty());
  EXPECT_TRUE(contains(copyright, "Upstream-Name: konCePCja"));
  EXPECT_TRUE(contains(copyright, "konCePCja-Source-1.0.0"));
  EXPECT_FALSE(contains(copyright, "License: GPL-2.0+"))
      << "the project's files are not GPL";
  EXPECT_FALSE(contains(copyright, "caprice32"));
}

// The Debian recipe was Caprice32's from 2017 — package name, homepage, SDL2
// build-dependency, a debian/menu entry — shipped untouched in every Linux
// source archive. It must describe this project and its current build.
TEST(DebianPackaging, TheRecipeDescribesKoncepcja) {
  std::string const control = read_file(source_dir() + "/debian/control");
  ASSERT_FALSE(control.empty());
  EXPECT_TRUE(contains(control, "Source: koncepcja"));
  EXPECT_TRUE(contains(control, "Package: koncepcja"));
  EXPECT_TRUE(
      contains(control, "Homepage: https://github.com/ikari-pl/konCePCja"));
  EXPECT_FALSE(contains(control, "caprice"));
  EXPECT_FALSE(contains(control, "libsdl2")) << "the build vendors SDL3";
  EXPECT_TRUE(contains(control, "debhelper-compat"))
      << "compat level lives in Build-Depends, not a debian/compat file";

  std::string const changelog = read_file(source_dir() + "/debian/changelog");
  ASSERT_FALSE(changelog.empty());
  EXPECT_EQ(0u, changelog.find("koncepcja ("))
      << "the changelog names the package; the version comes from "
         "`make debian-changelog` (release-please manifest)";
  EXPECT_FALSE(contains(changelog, "caprice32 ("));

  std::string const rules = read_file(source_dir() + "/debian/rules");
  ASSERT_FALSE(rules.empty());
  EXPECT_FALSE(contains(rules, "caprice"));
  EXPECT_TRUE(contains(rules, "vendor/SDL") || contains(rules, "SDL_SRC"))
      << "the package must build the vendored SDL3 it links";

  // Obsolete since Debian 9 / debhelper 13 respectively.
  EXPECT_FALSE(std::filesystem::exists(source_dir() + "/debian/menu"));
  EXPECT_FALSE(std::filesystem::exists(source_dir() + "/debian/compat"));
}

TEST(DebianPackaging, TheDesktopEntryIsKoncepcjas) {
  std::string const desktop =
      read_file(source_dir() + "/resources/freedesktop/koncepcja.desktop");
  ASSERT_FALSE(desktop.empty());
  EXPECT_TRUE(contains(desktop, "Name=konCePCja"));
  EXPECT_TRUE(contains(desktop, "Icon=koncepcja"));
  EXPECT_TRUE(contains(desktop, "Exec=koncepcja"));
  EXPECT_FALSE(contains(desktop, "Caprice"));
  EXPECT_FALSE(contains(desktop, "caprice32"));
  // The hicolor theme wants square renditions per size; these are rendered
  // from the 1024x1024 .icns master (the marketing PNG is 850x759).
  for (const char* size : {"16x16", "24x24", "32x32", "48x48", "64x64",
                           "128x128", "256x256", "512x512"}) {
    EXPECT_TRUE(std::filesystem::exists(
        source_dir() + "/resources/freedesktop/icons/hicolor/" + size +
        "/apps/koncepcja.png"))
        << size;
  }
}

TEST(DebianPackaging, TheDesktopEntryNamesOnlyFileTypesThePackageDefines) {
  std::string const freedesktop = source_dir() + "/resources/freedesktop/";
  std::string const desktop = read_file(freedesktop + "koncepcja.desktop");
  std::string const types = read_file(freedesktop + "koncepcja.xml");
  size_t at = desktop.find("\nMimeType=");
  ASSERT_NE(std::string::npos, at);
  at += 10;
  int named = 0;
  for (size_t end; (end = desktop.find(';', at)) != std::string::npos;
       at = end + 1, ++named) {
    std::string const type = desktop.substr(at, end - at);
    EXPECT_TRUE(contains(types, "<mime-type type=\"" + type + "\">"))
        << "no file belongs to " << type;
  }
  EXPECT_EQ(5, named);
  EXPECT_TRUE(contains(read_file(source_dir() + "/makefile"),
                       "share/mime/packages/koncepcja.xml"));
}

TEST(DebianPackaging,
     InstallStagesTheDesktopEntryAndDoesNotBakeDestdirIntoEtc) {
  std::string const makefile = read_file(source_dir() + "/makefile");
  ASSERT_FALSE(makefile.empty());
  EXPECT_TRUE(contains(makefile, "share/applications/koncepcja.desktop"));
  EXPECT_TRUE(contains(makefile, "share/pixmaps/koncepcja.png"));
  EXPECT_TRUE(
      contains(makefile, "share/icons/hicolor/$$size/apps/koncepcja.png"))
      << "the square hicolor set must be installed per size";
  EXPECT_TRUE(contains(makefile, "s,__SHARE_PATH__,$(SHARE_PATH),"))
      << "a package build passes SHARE_PATH so /etc/koncepcja.cfg does not "
         "point into the staging directory";
  EXPECT_TRUE(contains(makefile, "debian-changelog:"));
}

TEST(LicenceFiles, RomLicenceDoesNotNameAGplProject) {
  std::string const rom = read_file(source_dir() + "/rom/ROM-LICENSE.txt");
  ASSERT_FALSE(rom.empty());
  EXPECT_FALSE(contains(rom, "GPLv2"))
      << "the ROMs are excluded from the konCePCja Source License, not from "
         "a GPLv2 licence the project no longer uses";
}

TEST(LicenceFiles, BundledLicencesCoverOnlyWhatIsStillShipped) {
  // wGui (LGPL) left with the old GUI; its licence text kept shipping.
  EXPECT_FALSE(
      std::filesystem::exists(source_dir() + "/licenses/wGui License.txt"));
}
