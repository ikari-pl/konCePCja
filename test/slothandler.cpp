#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "koncepcja.h"
#include "slotshandler.h"

extern t_drive driveA;

TEST(SlotHandlerTest, slotsInitializedWithProperDriveTypes) {
  t_CPC CPC;

  ASSERT_EQ(DRIVE::DSK_A, CPC.driveA.drive);
  ASSERT_EQ(DRIVE::DSK_B, CPC.driveB.drive);
  ASSERT_EQ(DRIVE::TAPE, CPC.tape.drive);
  ASSERT_EQ(DRIVE::SNAPSHOT, CPC.snapshot.drive);
  ASSERT_EQ(DRIVE::CARTRIDGE, CPC.cartridge.drive);
}

TEST(SlotHandlerTest, fillSlotsNoArg) {
  std::vector<std::string> slot_list;
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsOneLocalDskFile) {
  std::vector<std::string> slot_list = {"./test.dsk"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("./test.dsk", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsTwoDskFiles) {
  std::vector<std::string> slot_list = {"/tmp/foo.dsk", "/var/bar.dsk"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("/tmp/foo.dsk", CPC.driveA.file);
  ASSERT_EQ("/var/bar.dsk", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsOneLocalCdtFile) {
  std::vector<std::string> slot_list = {"./test.cdt"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("./test.cdt", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsOneLocalVocFile) {
  std::vector<std::string> slot_list = {"./test.voc"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("./test.voc", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsOneLocalSnaFile) {
  std::vector<std::string> slot_list = {"./test.sna"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("./test.sna", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsOneCprFile) {
  std::vector<std::string> slot_list = {"./test.cpr"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("./test.cpr", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsOneZippedCprFile) {
  std::vector<std::string> slot_list = {"test/cartridge/testplus.zip"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("test/cartridge/testplus.zip", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);
}

unsigned int checksum(const t_drive* drive) {
  unsigned int checksum = 0;
  for (unsigned int track = 0; track < drive->tracks; track++) {
    for (unsigned int side = 0; side <= drive->sides; side++) {
      for (unsigned int byte = 0; byte < drive->track[track][side].size;
           byte++) {
        checksum += drive->track[track][side].data[byte];
      }
    }
  }
  return checksum;
}

// Decides, before the machine is built, that a run needs a cartridge port.
TEST(SlotHandlerTest, slotListHasCartridge) {
  EXPECT_TRUE(slot_list_has_cartridge({"game.dsk", "./test.cpr"}));
  EXPECT_TRUE(slot_list_has_cartridge({"./test.XPR"}));
  EXPECT_TRUE(slot_list_has_cartridge({"test/cartridge/testplus.zip"}));
  EXPECT_FALSE(slot_list_has_cartridge({}));
  EXPECT_FALSE(slot_list_has_cartridge({"game.dsk", "game.cdt", "game.sna"}));
}

TEST(SlotHandlerTest, fillSlotsDiskAZipMultipleFiles) {
  std::vector<std::string> slot_list = {"test/zip/test1.zip"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("test/zip/test1.zip", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("", CPC.snapshot.file);

  // The zip contains 2 files.
  // First file is empty.dsk
  file_load(CPC.driveA);
  auto checksum1 = checksum(&driveA);
  // Second file is hello.dsk
  CPC.driveA.zip_index += 1;
  file_load(CPC.driveA);
  auto checksum2 = checksum(&driveA);
  // Switching again should loop back to empty.dsk
  CPC.driveA.zip_index += 1;
  file_load(CPC.driveA);
  auto checksum3 = checksum(&driveA);
  // And back to hello.dsk
  CPC.driveA.zip_index += 1;
  file_load(CPC.driveA);
  auto checksum4 = checksum(&driveA);

  // 1 and 3 are both "empty.dsk" so they are equals
  // 2 and 4 are both "hello.dsk" so they are equals
  ASSERT_EQ(checksum1, checksum3);
  ASSERT_EQ(checksum2, checksum4);

  // 1 and 2 are "empty.dsk" and "hello.dsk" so they are different
  ASSERT_NE(checksum1, checksum2);
}

TEST(SlotHandlerTest, fillSlotsOneFileOfEachKind) {
  std::vector<std::string> slot_list = {"/tmp/foo.dsk", "/var/bar.cdt",
                                        "/usr/test.sna", "/home/cart.cpr"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("/home/cart.cpr", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("/tmp/foo.dsk", CPC.driveA.file);
  ASSERT_EQ("", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("/var/bar.cdt", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("/usr/test.sna", CPC.snapshot.file);
}

TEST(SlotHandlerTest, fillSlotsManyFilesOfEachKind) {
  std::vector<std::string> slot_list = {
      "rom/system.cpr", "/tmp/foo.dsk",   "/var/test.dsk",
      "/tmp/other.dsk", "/var/bar.cdt",   "/tmp/test.voc",
      "/usr/test.sna",  "/tmp/other.sna", "test/test.cpr"};
  t_CPC CPC;

  fillSlots(slot_list, CPC);

  ASSERT_EQ("", CPC.cart_path);
  ASSERT_EQ("rom/system.cpr", CPC.cartridge.file);
  ASSERT_EQ("", CPC.dsk_path);
  ASSERT_EQ("/tmp/foo.dsk", CPC.driveA.file);
  ASSERT_EQ("/var/test.dsk", CPC.driveB.file);
  ASSERT_EQ("", CPC.tape_path);
  ASSERT_EQ("/var/bar.cdt", CPC.tape.file);
  ASSERT_EQ("", CPC.snap_path);
  ASSERT_EQ("/usr/test.sna", CPC.snapshot.file);
}

TEST(SlotHandlerTest, serializeDiskFormat) {
  t_disk_format fmt;
  fmt.label = "test";
  fmt.tracks = 42;
  fmt.sides = 2;
  fmt.sectors = 4;
  fmt.sector_size = 1;
  fmt.gap3_length = 82;
  fmt.filler_byte = 229;
  fmt.sector_ids[0][0] = 193;
  fmt.sector_ids[0][1] = 198;
  fmt.sector_ids[0][2] = 194;
  fmt.sector_ids[0][3] = 199;
  fmt.sector_ids[1][0] = 195;
  fmt.sector_ids[1][1] = 200;
  fmt.sector_ids[1][2] = 196;
  fmt.sector_ids[1][3] = 201;

  auto result = serializeDiskFormat(fmt);

  ASSERT_EQ("test,42,2,4,1,82,229,193,198,194,199,195,200,196,201", result);
}

TEST(SlotHandlerTest, serializeUnnamedDiskFormatReturnsEmptyString) {
  t_disk_format fmt;
  fmt.tracks = 42;
  fmt.sides = 2;
  fmt.sectors = 4;
  fmt.sector_size = 1;
  fmt.gap3_length = 82;
  fmt.filler_byte = 229;
  fmt.sector_ids[0][0] = 193;
  fmt.sector_ids[0][1] = 198;
  fmt.sector_ids[0][2] = 194;
  fmt.sector_ids[0][3] = 199;
  fmt.sector_ids[1][0] = 195;
  fmt.sector_ids[1][1] = 200;
  fmt.sector_ids[1][2] = 196;
  fmt.sector_ids[1][3] = 201;

  auto result = serializeDiskFormat(fmt);

  ASSERT_EQ("", result);
}

// The PicoGX names its save file after the zip member file_load() took, so
// both must count the same members: a zip with a.cpr and b.xpr has two.
// Every sector a track header has room for, on both sides.
TEST(SlotHandlerTest, diskFormatKeepsTheIdsOfTheLongestTrack) {
  std::string text = "big,40,2,29,1,82,229";
  for (int id = 1; id <= 2 * DSK_SECTORMAX; ++id)
    text += "," + std::to_string(id);
  const t_disk_format format = parseDiskFormat(text);
  ASSERT_EQ("big", format.label);
  EXPECT_EQ(17, format.sector_ids[0][16]);
  EXPECT_EQ(30, format.sector_ids[1][0]);
  EXPECT_EQ(58, format.sector_ids[1][28]);
  EXPECT_EQ(text, serializeDiskFormat(format));
}

// An archive member comes as an open file. The disc it replaces must go whole.
TEST(SlotHandlerTest, loadingADiscFromAnOpenFileDropsTheOldOne) {
  const auto image = [](int tracks) {
    std::vector<uint8_t> dsk(0x100, 0);
    std::memcpy(dsk.data(), "MV - CPCEMU Disk-File\r\nDisk-Info\r\n", 34);
    dsk[0x30] = static_cast<uint8_t>(tracks);
    dsk[0x31] = 1;
    dsk[0x33] = 3;
    for (int t = 0; t < tracks; ++t) {
      std::vector<uint8_t> track(0x300, 0xE5);
      std::memset(track.data(), 0, 0x100);
      std::memcpy(track.data(), "Track-Info\r\n", 12);
      track[0x14] = 2;
      track[0x15] = 1;
      track[0x1B] = 2;
      dsk.insert(dsk.end(), track.begin(), track.end());
    }
    return dsk;
  };
  auto drive = std::make_unique<t_drive>();
  for (const int tracks : {42, 40}) {
    const std::vector<uint8_t> dsk = image(tracks);
    FILE* file = tmpfile();
    if (file == nullptr) GTEST_SKIP() << "no temporary file here";
    ASSERT_EQ(dsk.size(), fwrite(dsk.data(), 1, dsk.size(), file));
    rewind(file);
    EXPECT_EQ(0, dsk_load(file, drive.get()));
    fclose(file);
  }
  EXPECT_EQ(40u, drive->tracks);
  EXPECT_NE(nullptr, drive->track[39][0].data);
  EXPECT_EQ(nullptr, drive->track[41][0].data);
  dsk_eject_host(drive.get());
}

TEST(SlotHandlerTest, slotArchiveEntryCountsEveryCartridgeMember) {
  t_slot slot{DRIVE::CARTRIDGE, "test/cartridge/cpr_and_xpr.zip", 0};
  EXPECT_EQ("a.cpr", slot_archive_entry(slot));
  slot.zip_index = 1;
  EXPECT_EQ("b.xpr", slot_archive_entry(slot));
  EXPECT_EQ("only.xpr",
            slot_archive_entry(
                t_slot{DRIVE::CARTRIDGE, "test/cartridge/xpr_only.zip", 0}));
  EXPECT_EQ("testplus.cpr",
            slot_archive_entry(
                t_slot{DRIVE::CARTRIDGE, "test/cartridge/testplus.zip", 0}));
  EXPECT_EQ("", slot_archive_entry(
                    t_slot{DRIVE::CARTRIDGE, "test/cartridge/dummy.cpr", 0}));
  EXPECT_EQ("", slot_archive_entry(
                    t_slot{DRIVE::DSK_A, "test/cartridge/xpr_only.zip", 0}));
}
