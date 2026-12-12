// storage: the file system in flash is used only when it mounts and every block of it can be read; an empty area (a
// new card) is formatted; anything else is left as it is, with a RAM stand-in for Bluefruit, until 'storage format
// yes' erases the area and restarts the card.
#include <unity.h>

#include "fake_flash.h"
#include "fake_fs.h"
#include "fake_log.h"
#include "storage.h"

using fake_fs::Mounted;

namespace {

constexpr uint32_t AREA_START = 0xED000;

// The card at start: nothing mounted; the area holds the data of a file system unless a test erases it.
void startCard()
{
    fake_fs::restart();
    *fake_flash::at(AREA_START) = 0x00;
}

} // namespace

void test_a_good_file_system_is_used()
{
    startCard();
    fake_fs::files["/gpxcam/settings.bin"] = {1, 2, 3};
    storage::begin();
    TEST_ASSERT_TRUE(storage::ready());
    TEST_ASSERT_TRUE(storage::safeForBluefruit());
    TEST_ASSERT_EQUAL_STRING("ok", storage::stateName());
    TEST_ASSERT_TRUE(fake_fs::mounted == Mounted::Flash);
    TEST_ASSERT_EQUAL(0, fake_fs::flashFormats);
    storage::logStart();
    TEST_ASSERT_FALSE(fake_log::kept("storage:"));
}

// It mounts (lfs_mount() reads only the superblock), but a block it points to is past the end or the metadata loops:
// taken as damaged, left as it is, and Bluefruit gets the RAM stand-in.
void test_a_file_system_with_a_damaged_block_is_left_as_it_is()
{
    const std::vector<uint32_t> DAMAGE[] = {{0, 1, 0xFFFFFFFF}, std::vector<uint32_t>(4 * fake_fs::BLOCK_COUNT + 1, 5)};
    for (const std::vector<uint32_t> &blocks : DAMAGE) {
        fake_fs::reset();
        fake_log::clear();
        startCard();
        fake_fs::blocks = blocks;
        fake_fs::files["/gpxcam/settings.bin"] = {1, 2, 3};
        storage::begin();
        TEST_ASSERT_FALSE(storage::ready());
        TEST_ASSERT_TRUE(storage::safeForBluefruit());
        TEST_ASSERT_EQUAL_STRING("damaged", storage::stateName());
        TEST_ASSERT_TRUE(fake_fs::mounted == Mounted::Ram);
        TEST_ASSERT_EQUAL(1, (int)fake_fs::files.count("/gpxcam/settings.bin"));
        storage::logStart();
        TEST_ASSERT_TRUE(fake_log::kept("storage: DAMAGED - the file system 0xED000-0xF4000 has a damaged block; left as "
                                        "it is"));
        TEST_ASSERT_TRUE(fake_log::kept("'storage format yes' erases it"));
        // The one place that says how to get the time zone back (tz_store.h: it is lost meanwhile).
        TEST_ASSERT_TRUE(fake_log::kept("storage: the card uses the defaults and leaves the camera's clock "
                                        "alone; the pairing comes from its copy, if any;"));
        TEST_ASSERT_TRUE(fake_log::kept("storage: then choose the time zone ('tz <zone>' or the card page)"));
    }
}

// A new card: the area is all 0xFF; formatting loses nothing.
void test_an_empty_area_is_formatted()
{
    startCard();
    *fake_flash::at(AREA_START) = 0xFF;
    fake_fs::flashMounts = false;
    storage::begin();
    TEST_ASSERT_TRUE(storage::ready());
    TEST_ASSERT_EQUAL(1, fake_fs::flashFormats);
    TEST_ASSERT_TRUE(fake_fs::mounted == Mounted::Flash);
    storage::logStart();
    TEST_ASSERT_TRUE(fake_log::kept("storage: the file system area was empty - formatted"));
}

// Not mounting with data in the area (a write cut off by a reset): never formatted at start.
void test_an_area_with_data_that_does_not_mount_is_left_as_it_is()
{
    for (const uint32_t dataAt : {AREA_START, (uint32_t)0xF3FFC}) {
        fake_fs::reset();
        fake_log::clear();
        startCard();
        *fake_flash::at(AREA_START) = 0xFF;
        *fake_flash::at(dataAt) = 0x00;
        fake_fs::flashMounts = false;
        storage::begin();
        TEST_ASSERT_FALSE(storage::ready());
        TEST_ASSERT_EQUAL(0, fake_fs::flashFormats);
        TEST_ASSERT_TRUE(fake_fs::mounted == Mounted::Ram);
        TEST_ASSERT_EQUAL(0x00, *fake_flash::at(dataAt));
        storage::logStart();
        TEST_ASSERT_TRUE(fake_log::kept("storage: DAMAGED - the file system 0xED000-0xF4000 does not mount; left as it is"));
    }
}

// The core configured for another size: the area is not the file system's, so it is not formatted.
void test_an_empty_area_of_another_size_is_not_formatted()
{
    static const lfs_config other = {nullptr, nullptr, nullptr, nullptr, nullptr, 128, 128, 128, 256, 128};
    startCard();
    *fake_flash::at(AREA_START) = 0xFF;
    fake_fs::flashMounts = false;
    fake_fs::_getOther(&other);
    storage::begin();
    TEST_ASSERT_FALSE(storage::ready());
    TEST_ASSERT_EQUAL(0, fake_fs::flashFormats);
}

// Not even the RAM stand-in mounts (and its format fails): BLE must not start, as Bluefruit would format the area.
void test_without_a_ram_stand_in_ble_does_not_start()
{
    startCard();
    fake_fs::flashMounts = false;
    fake_fs::formatWorks = false;
    storage::begin();
    TEST_ASSERT_FALSE(storage::ready());
    TEST_ASSERT_FALSE(storage::safeForBluefruit());
    storage::logState();
    TEST_ASSERT_TRUE(fake_log::kept("does not mount; left as it is, BLE not started"));
}

// The RAM stand-in, empty at each start, is formatted (in RAM) and mounted.
void test_the_ram_stand_in_is_formatted_when_it_does_not_mount()
{
    startCard();
    fake_fs::flashMounts = false;
    storage::begin();
    TEST_ASSERT_TRUE(storage::safeForBluefruit());
    TEST_ASSERT_TRUE(fake_fs::mounted == Mounted::Ram);
    TEST_ASSERT_EQUAL(0, fake_fs::flashFormats);
}

// 'storage format yes': all seven pages erased, then a restart; a page that cannot be erased stops it, without one.
void test_the_format_command_erases_the_area_and_restarts()
{
    for (uint32_t page = AREA_START; page < 0xF4000; page += 0x1000)
        *fake_flash::at(page + 8) = 0x00;
    storage::format();
    for (uint32_t page = AREA_START; page < 0xF4000; page += 0x1000)
        TEST_ASSERT_EQUAL(0xFF, *fake_flash::at(page + 8));
    TEST_ASSERT_EQUAL(1, fake_flash::resets);
    TEST_ASSERT_TRUE(fake_flash::resetAtMs >= 100); // the log line has left by then
    fake_flash::reset();
    *fake_flash::at(0xF3008) = 0x00;
    fake_flash::failEraseAt(0xEF000);
    storage::format();
    TEST_ASSERT_EQUAL(0, fake_flash::resets);
    TEST_ASSERT_TRUE(fake_log::kept("storage: erasing 0xEF000 failed - not restarted"));
    TEST_ASSERT_EQUAL(0x00, *fake_flash::at(0xF3008));
}

void runStorageTests()
{
    RUN_TEST(test_a_good_file_system_is_used);
    RUN_TEST(test_a_file_system_with_a_damaged_block_is_left_as_it_is);
    RUN_TEST(test_an_empty_area_is_formatted);
    RUN_TEST(test_an_area_with_data_that_does_not_mount_is_left_as_it_is);
    RUN_TEST(test_an_empty_area_of_another_size_is_not_formatted);
    RUN_TEST(test_without_a_ram_stand_in_ble_does_not_start);
    RUN_TEST(test_the_ram_stand_in_is_formatted_when_it_does_not_mount);
    RUN_TEST(test_the_format_command_erases_the_area_and_restarts);
}
