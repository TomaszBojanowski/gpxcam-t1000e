// pairing_store: the card id and the paired camera live in /gpxcam/pairing.bin and in a copy on a flash page of its
// own (pairing_copy.h), which brings the pairing back when the file is missing or damaged or the file system cannot
// be used; the copy follows the file.
#include <unity.h>

#include <string.h>

#include "fake_flash.h"
#include "fake_fs.h"
#include "fake_log.h"
#include "fake_soc.h"
#include "pairing_copy_record.h"
#include "pairing_store.h"
#include "storage.h"

using fake_fs::Call;
using pairing_copy_record::Kind;

namespace {

constexpr const char *PATH = "/gpxcam/pairing.bin";
constexpr uint32_t FIRST_PAGE = 0xEC000; // pairing_copy.cpp: where the first copy goes
constexpr uint32_t SECOND_PAGE = 0xEB000;
const uint8_t CAMERA[lumix::SERIAL_LENGTH] = {0x12, 0x34, 0x56, 0x78, 0x9a}; // made up

// A made-up pairing; first: the first byte of its card id.
pairing_record::Record madeUp(bool paired, uint8_t first = 0xa0)
{
    pairing_record::Record record = {};
    for (size_t i = 0; i < sizeof(record.uuid); i++)
        record.uuid[i] = (uint8_t)(first + i);
    record.paired = paired;
    if (paired)
        memcpy(record.serial, CAMERA, sizeof(record.serial));
    return record;
}

void saveFile(const pairing_record::Record &record)
{
    uint8_t data[pairing_record::SIZE];
    pairing_record::encode(record, data);
    fake_fs::directories.insert("/gpxcam");
    fake_fs::files[PATH].assign(data, data + sizeof(data));
}

void saveCopy(uint32_t page, const pairing_record::Record &record, uint32_t sequence)
{
    pairing_copy_record::encode(record, sequence, fake_flash::at(page));
}

pairing_copy_record::Page pageAt(uint32_t page)
{
    return pairing_copy_record::classify(fake_flash::at(page), 4096);
}

bool fileHolds(const pairing_record::Record &record)
{
    pairing_record::Record read;
    const auto file = fake_fs::files.find(PATH);
    return file != fake_fs::files.end() &&
           pairing_record::decode(file->second.data(), file->second.size(), &read) == pairing_record::Status::Ok &&
           memcmp(&read.uuid, &record.uuid, sizeof(read.uuid)) == 0 && read.paired == record.paired &&
           memcmp(read.serial, record.serial, sizeof(read.serial)) == 0 && read.dialect == record.dialect;
}

bool same(const pairing_record::Record &a, const pairing_record::Record &b)
{
    return memcmp(a.uuid, b.uuid, sizeof(a.uuid)) == 0 && a.paired == b.paired &&
           memcmp(a.serial, b.serial, sizeof(a.serial)) == 0 && a.dialect == b.dialect;
}

// A start of the card: storage first (a good file system, or one that does not mount), then the pairing.
bool start(bool fileSystemGood = true)
{
    fake_fs::restart();
    fake_fs::flashMounts = fileSystemGood;
    *fake_flash::at(0xED000) = 0x00; // data in the area: never formatted at start
    storage::begin();
    return pairing_store::begin();
}

} // namespace

void test_a_new_card_makes_its_id_and_a_copy()
{
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(pairing_store::ready() && pairing_store::writable());
    const pairing_record::Record &record = pairing_store::record();
    TEST_ASSERT_FALSE(record.paired);
    TEST_ASSERT_EQUAL_HEX8(0x11, record.uuid[0]); // the SoftDevice's random bytes
    TEST_ASSERT_EQUAL_HEX8(0x40, record.uuid[6] & 0xF0); // a random UUID (RFC 4122 version 4)
    TEST_ASSERT_EQUAL_HEX8(0x80, record.uuid[8] & 0xC0);
    TEST_ASSERT_TRUE(fileHolds(record));
    TEST_ASSERT_FALSE(pairing_store::restoredMissingFile());
    TEST_ASSERT_TRUE(pageAt(FIRST_PAGE).kind == Kind::Copy);
    TEST_ASSERT_TRUE(same(record, pageAt(FIRST_PAGE).record));
    TEST_ASSERT_TRUE(fake_log::kept("pair: new card id 11121314-1516-4718-991a-1b1c1d1e1f20 saved in /gpxcam/pairing.bin"));
    TEST_ASSERT_TRUE(fake_log::logged("pair copy: 0xEC000 empty, 0xEB000 empty"));
    TEST_ASSERT_FALSE(fake_log::kept("pair copy: 0xEC000 empty")); // nothing unusual: the console only
}

// The first start with a copy writes it; later starts with the same copy write nothing.
void test_a_saved_pairing_is_read_and_its_copy_made_once()
{
    saveFile(madeUp(true));
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(same(madeUp(true), pairing_store::record()));
    TEST_ASSERT_TRUE(fake_log::kept("pair copy: copy 1 written to 0xEC000"));
    fake_log::clear();
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_FALSE(fake_log::logged("written to"));
}

void test_a_copy_older_than_the_file_is_replaced()
{
    saveFile(madeUp(true));
    saveCopy(FIRST_PAGE, madeUp(false), 3);
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(same(madeUp(true), pairing_store::record()));
    TEST_ASSERT_TRUE(pageAt(SECOND_PAGE).kind == Kind::Copy);
    TEST_ASSERT_EQUAL(4, pageAt(SECOND_PAGE).sequence);
    TEST_ASSERT_TRUE(same(madeUp(true), pageAt(SECOND_PAGE).record));
}

// After 'storage format yes' the file is missing; a damaged file is as missing: the copy brings the pairing back.
void test_a_missing_or_damaged_file_comes_back_from_the_copy()
{
    for (const bool damaged : {false, true}) {
        fake_fs::reset();
        fake_flash::reset();
        fake_log::clear();
        if (damaged) {
            saveFile(madeUp(false));
            fake_fs::files[PATH][20] ^= 0x01;
        }
        saveCopy(FIRST_PAGE, madeUp(true, 0xc0), 2); // a card id no other test leaves in memory
        TEST_ASSERT_TRUE(start());
        TEST_ASSERT_TRUE(same(madeUp(true, 0xc0), pairing_store::record()));
        TEST_ASSERT_TRUE(fileHolds(madeUp(true, 0xc0)));
        TEST_ASSERT_TRUE(fake_log::kept(damaged ? "pair: /gpxcam/pairing.bin " : "pairing.bin missing - restored"));
        TEST_ASSERT_TRUE(fake_log::kept(" - restored from its copy"));
        TEST_ASSERT_EQUAL(!damaged, pairing_store::restoredMissingFile()); // a damaged file: not an erased file system
        TEST_ASSERT_TRUE(start()); // the file is there from now on
        TEST_ASSERT_FALSE(pairing_store::restoredMissingFile());
    }
}

void test_a_damaged_file_without_a_copy_gives_a_new_card_id()
{
    saveFile(madeUp(true));
    fake_fs::files[PATH][20] ^= 0x01;
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_FALSE(pairing_store::record().paired);
    TEST_ASSERT_EQUAL_HEX8(0x11, pairing_store::record().uuid[0]);
    TEST_ASSERT_TRUE(fake_log::kept(" - new card id, pair the camera again"));
}

// The file system cannot be used: the pairing from the copy, read only.
void test_a_damaged_file_system_uses_the_copy_read_only()
{
    saveCopy(FIRST_PAGE, madeUp(true), 5);
    TEST_ASSERT_TRUE(start(false));
    TEST_ASSERT_TRUE(pairing_store::ready());
    TEST_ASSERT_FALSE(pairing_store::writable());
    TEST_ASSERT_TRUE(same(madeUp(true), pairing_store::record()));
    TEST_ASSERT_TRUE(fake_log::kept("pair: the file system is damaged - the pairing comes from its copy"));
    TEST_ASSERT_FALSE(pairing_store::restoredMissingFile()); // nothing restored into the file system
    TEST_ASSERT_FALSE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_OLDER));
    TEST_ASSERT_FALSE(pairing_store::forgetCamera());
    TEST_ASSERT_EQUAL(5, pageAt(FIRST_PAGE).sequence);
}

void test_a_damaged_file_system_without_a_copy_has_no_pairing()
{
    TEST_ASSERT_FALSE(start(false));
    TEST_ASSERT_FALSE(pairing_store::ready());
    TEST_ASSERT_FALSE(pairing_store::writable());
    TEST_ASSERT_TRUE(fake_log::kept("pair: no pairing - the file system is damaged and there is no copy"));
}

void test_a_card_id_needs_random_numbers_and_its_file()
{
    fake_soc::randomAvailable = false;
    TEST_ASSERT_FALSE(start());
    TEST_ASSERT_TRUE(fake_log::kept("pair: no random numbers from the SoftDevice"));
    fake_soc::randomAvailable = true;
    fake_fs::failNext(Call::OpenWrite);
    TEST_ASSERT_FALSE(start());
    TEST_ASSERT_FALSE(pairing_store::ready());
    TEST_ASSERT_TRUE(fake_log::kept("pair: could not write /gpxcam/pairing.bin"));
    TEST_ASSERT_TRUE(pageAt(FIRST_PAGE).kind == Kind::Empty);
}

// The SoftDevice fills its pool within milliseconds: the card waits up to 100 ms for the 16 bytes of an id.
void test_a_card_id_waits_for_the_random_numbers()
{
    fake_flash::nowMs = 1000;
    fake_soc::availableAtMs = 1080;
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_EQUAL_HEX8(0x11, pairing_store::record().uuid[0]);
    fake_fs::reset();
    fake_flash::reset();
    fake_flash::nowMs = 1000;
    fake_soc::availableAtMs = 1200;
    TEST_ASSERT_FALSE(start());
    TEST_ASSERT_TRUE(fake_flash::nowMs >= 1100);
}

// The copy brings the pairing back also when the file cannot be written again: the copy is used.
void test_a_pairing_from_its_copy_is_used_when_its_file_cannot_be_written()
{
    saveCopy(FIRST_PAGE, madeUp(true, 0xd0), 7);
    fake_fs::failNext(Call::OpenWrite);
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(pairing_store::ready());
    TEST_ASSERT_TRUE(same(madeUp(true, 0xd0), pairing_store::record()));
    TEST_ASSERT_TRUE(fake_log::kept("pair: could not write /gpxcam/pairing.bin - the copy is used"));
}

// A copy the flash does not take (its bytes, or the erased rest of its page): reported, the file is the pairing.
void test_a_copy_the_flash_does_not_take_is_reported()
{
    for (const int skip : {0, 1}) {
        fake_fs::reset();
        fake_flash::reset();
        fake_log::clear();
        saveFile(madeUp(false));
        TEST_ASSERT_TRUE(start());
        fake_flash::failNextWrite(skip);
        TEST_ASSERT_TRUE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_NEWER));
        TEST_ASSERT_TRUE(fake_log::kept("pair copy: writing copy 2 to 0xEB000 failed"));
        TEST_ASSERT_TRUE(fileHolds(madeUp(true)));
    }
}

// An unusual page (a broken copy, a page left alone, Meshtastic's cache) puts the pages' line into the history.
void test_an_unusual_copy_page_is_kept_in_the_history()
{
    saveFile(madeUp(false));
    saveCopy(FIRST_PAGE, madeUp(false), 1);
    *fake_flash::at(FIRST_PAGE + 20) ^= 0x01; // a copy cut off: our magic, a wrong CRC
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(fake_log::kept("pair copy: 0xEC000 broken copy, 0xEB000 empty"));
}

void test_a_camera_is_saved_and_forgotten_in_the_file_and_its_copy()
{
    saveFile(madeUp(false));
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_OLDER));
    pairing_record::Record paired = madeUp(true);
    paired.dialect = pairing_record::DIALECT_OLDER;
    TEST_ASSERT_TRUE(same(paired, pairing_store::record()));
    TEST_ASSERT_TRUE(fileHolds(paired));
    TEST_ASSERT_TRUE(same(paired, pageAt(SECOND_PAGE).record));
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(same(paired, pairing_store::record()));
    TEST_ASSERT_TRUE(pairing_store::forgetCamera());
    pairing_record::Record forgotten = madeUp(false);
    forgotten.dialect = pairing_record::DIALECT_OLDER;
    TEST_ASSERT_TRUE(same(forgotten, pairing_store::record()));
    TEST_ASSERT_TRUE(fileHolds(forgotten));
    TEST_ASSERT_TRUE(same(forgotten, pageAt(FIRST_PAGE).record));
}

// A file that cannot be written: the pairing and its copy stay as they were.
void test_a_camera_that_cannot_be_saved_leaves_the_pairing()
{
    saveFile(madeUp(false));
    TEST_ASSERT_TRUE(start());
    fake_fs::failNext(Call::Rename);
    TEST_ASSERT_FALSE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_NEWER));
    TEST_ASSERT_TRUE(same(madeUp(false), pairing_store::record()));
    TEST_ASSERT_TRUE(fileHolds(madeUp(false)));
    TEST_ASSERT_TRUE(pageAt(SECOND_PAGE).kind == Kind::Empty);
    fake_fs::failNext(Call::OpenWrite);
    TEST_ASSERT_FALSE(pairing_store::forgetCamera());
}

// A power loss while the copy's page is programmed (the core's cache erases it first): the other page keeps the
// previous copy, and the next start writes a copy of the file again.
void test_a_copy_lost_in_a_power_cut_is_written_again_at_the_next_start()
{
    saveFile(madeUp(false));
    TEST_ASSERT_TRUE(start()); // copy 1 on the first page
    fake_flash::losePowerInNextFlush();
    TEST_ASSERT_TRUE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_NEWER)); // the file is the pairing
    TEST_ASSERT_TRUE(pageAt(SECOND_PAGE).kind == Kind::Empty);
    TEST_ASSERT_TRUE(fake_log::kept("pair copy: writing copy 2 to 0xEB000 failed"));
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(same(madeUp(true), pairing_store::record()));
    TEST_ASSERT_TRUE(same(madeUp(true), pageAt(SECOND_PAGE).record));
}

// A page of something else's data is never written: the copies take turns on the other page only.
void test_a_page_of_other_data_is_left_alone()
{
    memset(fake_flash::at(SECOND_PAGE), 0x5a, 64);
    saveFile(madeUp(false));
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_NEWER));
    TEST_ASSERT_TRUE(pairing_store::forgetCamera());
    TEST_ASSERT_EQUAL_HEX8(0x5a, *fake_flash::at(SECOND_PAGE));
    TEST_ASSERT_TRUE(pageAt(SECOND_PAGE).kind == Kind::Foreign);
    TEST_ASSERT_TRUE(same(madeUp(false), pageAt(FIRST_PAGE).record));
    TEST_ASSERT_TRUE(fake_log::kept("the other page is left alone"));
}

// Meshtastic 2.8 and later keep a node cache on the copy's pages (pairing_copy_record.h): after a return to gpxcam the
// copy takes such a page back, its whole page written, the rest of it erased.
void test_a_page_of_meshtastic_s_node_cache_is_taken_back()
{
    const uint8_t WARM_RING[] = {0x57, 0x52, 0x4e, 0x47}; // "WRNG", WARM_RING_MAGIC_V1
    memcpy(fake_flash::at(FIRST_PAGE), WARM_RING, sizeof(WARM_RING));
    memset(fake_flash::at(FIRST_PAGE) + sizeof(WARM_RING), 0x00, 4096 - sizeof(WARM_RING));
    saveFile(madeUp(true));
    TEST_ASSERT_TRUE(start());
    TEST_ASSERT_TRUE(fake_log::kept("Meshtastic node cache"));
    TEST_ASSERT_TRUE(pageAt(FIRST_PAGE).kind == Kind::Copy || pageAt(SECOND_PAGE).kind == Kind::Copy);
    TEST_ASSERT_TRUE(pairing_store::saveCamera(CAMERA, pairing_record::DIALECT_NEWER));
    TEST_ASSERT_TRUE(pairing_store::forgetCamera());
    TEST_ASSERT_TRUE(pageAt(FIRST_PAGE).kind == Kind::Copy);
    for (uint32_t offset = pairing_copy_record::SIZE; offset < 4096; offset++)
        TEST_ASSERT_EQUAL_HEX8(0xFF, *fake_flash::at(FIRST_PAGE + offset));
}

void runPairingStoreTests()
{
    RUN_TEST(test_a_new_card_makes_its_id_and_a_copy);
    RUN_TEST(test_a_saved_pairing_is_read_and_its_copy_made_once);
    RUN_TEST(test_a_copy_older_than_the_file_is_replaced);
    RUN_TEST(test_a_missing_or_damaged_file_comes_back_from_the_copy);
    RUN_TEST(test_a_damaged_file_without_a_copy_gives_a_new_card_id);
    RUN_TEST(test_a_damaged_file_system_uses_the_copy_read_only);
    RUN_TEST(test_a_damaged_file_system_without_a_copy_has_no_pairing);
    RUN_TEST(test_a_card_id_needs_random_numbers_and_its_file);
    RUN_TEST(test_a_card_id_waits_for_the_random_numbers);
    RUN_TEST(test_a_pairing_from_its_copy_is_used_when_its_file_cannot_be_written);
    RUN_TEST(test_a_copy_the_flash_does_not_take_is_reported);
    RUN_TEST(test_an_unusual_copy_page_is_kept_in_the_history);
    RUN_TEST(test_a_camera_is_saved_and_forgotten_in_the_file_and_its_copy);
    RUN_TEST(test_a_camera_that_cannot_be_saved_leaves_the_pairing);
    RUN_TEST(test_a_copy_lost_in_a_power_cut_is_written_again_at_the_next_start);
    RUN_TEST(test_a_page_of_other_data_is_left_alone);
    RUN_TEST(test_a_page_of_meshtastic_s_node_cache_is_taken_back);
}
