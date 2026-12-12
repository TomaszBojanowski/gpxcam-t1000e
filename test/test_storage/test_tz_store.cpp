// tz_store: the time zone and the clock setting come from their file, or the default zone with the clock on; a
// change is in effect only once it is saved.
#include <unity.h>

#include <string.h>

#include <vector>

#include "fake_flash.h"
#include "fake_fs.h"
#include "fake_log.h"
#include "pairing_copy_record.h"
#include "pairing_store.h"
#include "posix_tz.h"
#include "storage.h"
#include "tz_record.h"
#include "tz_store.h"

using fake_fs::Call;
using tz_store::SetResult;

namespace {

constexpr const char *PATH = "/gpxcam/timezone.bin";
constexpr int64_t JULY_2027 = 1814443200; // 2027-07-01 12:00 UTC: summer time in Europe
constexpr int32_t HOUR = 3600;

void saveFile(const char *name, const char *rule, bool clockOff = false)
{
    tz_record::Record record = {};
    strcpy(record.name, name);
    strcpy(record.rule, rule);
    record.clockOff = clockOff;
    uint8_t data[tz_record::SIZE];
    tz_record::encode(record, data);
    fake_fs::directories.insert("/gpxcam");
    fake_fs::files[PATH].assign(data, data + sizeof(data));
}

void expectDefault()
{
    TEST_ASSERT_EQUAL_STRING(tz_record::DEFAULT_NAME, tz_store::zoneText());
    TEST_ASSERT_EQUAL(2 * HOUR, posix_tz::utcOffsetSeconds(tz_store::rule(), JULY_2027));
    TEST_ASSERT_TRUE(tz_store::clockOn());
    TEST_ASSERT_FALSE(tz_store::lost());
    TEST_ASSERT_TRUE(tz_store::setsClock());
}

// A damaged file, or a rule that cannot be used: the zone is lost, and the card leaves the camera's clock alone
// until a zone is chosen; the clock setting shows as on, the default it then takes.
void expectLost()
{
    TEST_ASSERT_TRUE(tz_store::lost());
    TEST_ASSERT_FALSE(tz_store::setsClock());
    TEST_ASSERT_TRUE(tz_store::clockOn());
    TEST_ASSERT_EQUAL_STRING("damaged", tz_store::zoneText());
    TEST_ASSERT_TRUE(fake_log::kept("tz: the time zone was lost - the camera's clock is left alone until one is chosen "
                                    "('tz <zone>' or the card page)"));
}

// A start of the card in the order of setup(): the file system, the pairing, then the zone.
void startCard()
{
    fake_fs::restart();
    *fake_flash::at(storage::AREA_START) = 0x00; // data in the area: never formatted at start
    storage::begin();
    TEST_ASSERT_TRUE(pairing_store::begin());
    tz_store::begin(storage::ready(), pairing_store::restoredMissingFile());
}

} // namespace

void test_the_zone_without_a_file_system_is_the_default_and_not_saved()
{
    tz_store::begin(false, false);
    expectDefault();
    TEST_ASSERT_TRUE(fake_log::kept("tz: file system not available - using Europe/Warsaw"));
    TEST_ASSERT_TRUE(tz_store::set("Europe/London") == SetResult::NotSaved);
    expectDefault();
    TEST_ASSERT_TRUE(fake_fs::files.empty());
}

void test_the_zone_without_a_file_is_the_default()
{
    tz_store::begin(true, false);
    expectDefault();
    TEST_ASSERT_FALSE(fake_log::kept("tz:"));
}

// A name from the tz table in any case, as the table spells it, or a POSIX rule given directly.
void test_a_zone_is_saved_and_read_at_the_next_start()
{
    tz_store::begin(true, false);
    TEST_ASSERT_TRUE(tz_store::set("europe/london") == SetResult::Saved);
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText()); // in effect at once
    TEST_ASSERT_EQUAL(1 * HOUR, posix_tz::utcOffsetSeconds(tz_store::rule(), JULY_2027));
    tz_store::begin(true, false);
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText());
    TEST_ASSERT_EQUAL(1 * HOUR, posix_tz::utcOffsetSeconds(tz_store::rule(), JULY_2027));
    TEST_ASSERT_TRUE(tz_store::set("EST5EDT,M3.2.0,M11.1.0") == SetResult::Saved);
    tz_store::begin(true, false);
    TEST_ASSERT_EQUAL_STRING("EST5EDT,M3.2.0,M11.1.0", tz_store::zoneText());
    TEST_ASSERT_EQUAL(-4 * HOUR, posix_tz::utcOffsetSeconds(tz_store::rule(), JULY_2027));
}

void test_an_unknown_zone_is_not_saved()
{
    tz_store::begin(true, false);
    TEST_ASSERT_TRUE(tz_store::set("Mars/Olympus") == SetResult::Unknown);
    expectDefault();
    TEST_ASSERT_TRUE(fake_fs::files.empty());
}

void test_a_zone_already_saved_is_not_written_again()
{
    tz_store::begin(true, false);
    TEST_ASSERT_TRUE(tz_store::set("Europe/Warsaw") == SetResult::Saved); // the default, not in a file yet
    const int writes = fake_fs::calls(Call::Write);
    TEST_ASSERT_TRUE(tz_store::set("Europe/Warsaw") == SetResult::Unchanged);
    tz_store::begin(true, false); // read from the file at the next start
    TEST_ASSERT_TRUE(tz_store::set("Europe/Warsaw") == SetResult::Unchanged);
    TEST_ASSERT_TRUE(tz_store::setClock(true) == SetResult::Unchanged);
    TEST_ASSERT_EQUAL(writes, fake_fs::calls(Call::Write));
}

// The clock setting is saved with the zone and stays when the zone changes.
void test_the_clock_setting_is_saved_and_kept_with_a_new_zone()
{
    tz_store::begin(true, false);
    TEST_ASSERT_TRUE(tz_store::setClock(false) == SetResult::Saved);
    TEST_ASSERT_FALSE(tz_store::clockOn()); // in effect at once
    TEST_ASSERT_TRUE(tz_store::setClock(false) == SetResult::Unchanged);
    TEST_ASSERT_TRUE(tz_store::set("Europe/London") == SetResult::Saved);
    tz_store::begin(true, false);
    TEST_ASSERT_FALSE(tz_store::clockOn());
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText());
}

void test_a_damaged_zone_file_loses_the_zone()
{
    saveFile("Europe/London", "GMT0BST,M3.5.0/1,M10.5.0", true);
    fake_fs::files[PATH][10] ^= 0x01;
    tz_store::begin(true, false);
    expectLost();
    TEST_ASSERT_TRUE(fake_log::kept("tz: /gpxcam/timezone.bin is damaged ("));
    fake_log::clear();
    saveFile("Europe/London", "GMT0BST,M3.5.0/1,M10.5.0");
    fake_fs::files[PATH].push_back(0); // one byte too long
    tz_store::begin(true, false);
    expectLost();
}

void test_a_zone_whose_rule_cannot_be_used_is_lost()
{
    saveFile("", "XYZ");
    tz_store::begin(true, false);
    expectLost();
    TEST_ASSERT_TRUE(fake_log::kept("tz: the rule in /gpxcam/timezone.bin cannot be used"));
    saveFile("Europe/London", "GMT0BST,M3.5.0/1,M10.5.0"); // a good file at the next start
    tz_store::begin(true, false);
    TEST_ASSERT_FALSE(tz_store::lost());
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText());
}

// An empty file system with the pairing's copy in flash ('storage format yes', or back from another firmware): the
// pairing comes back from the copy, the zone does not, also after a restart, until one is chosen.
void test_a_zone_erased_with_the_file_system_stays_lost()
{
    pairing_record::Record paired = {};
    paired.uuid[0] = 0xa1;
    paired.paired = true;
    pairing_copy_record::encode(paired, 1, fake_flash::at(0xEC000)); // the first page of the copy (pairing_copy.cpp)
    startCard();
    expectLost();
    TEST_ASSERT_TRUE(pairing_store::record().paired);
    startCard();
    expectLost();
    TEST_ASSERT_TRUE(tz_store::setClock(false) == SetResult::ZoneLost);
    TEST_ASSERT_TRUE(tz_store::set("Europe/Warsaw") == SetResult::Saved); // the zone of the marker, now chosen
    TEST_ASSERT_TRUE(tz_store::setsClock());
    startCard();
    TEST_ASSERT_FALSE(tz_store::lost());
    TEST_ASSERT_EQUAL_STRING("Europe/Warsaw", tz_store::zoneText());
}

// The marker cannot be written: the zone is lost until the next start all the same.
void test_a_zone_erased_with_the_file_system_is_lost_without_its_marker()
{
    pairing_record::Record paired = {};
    paired.uuid[0] = 0xa2;
    pairing_copy_record::encode(paired, 1, fake_flash::at(0xEC000));
    fake_fs::failNext(Call::Rename, 1); // the pairing file goes through, the time zone file does not
    startCard();
    expectLost();
    TEST_ASSERT_TRUE(fake_log::kept("tz: could not write the time zone file"));
    TEST_ASSERT_EQUAL(0, (int)fake_fs::files.count(PATH));
}

// Choosing a zone saves it with the clock on: all as before. The clock setting alone cannot be saved meanwhile, as it
// is saved with a zone.
void test_a_lost_zone_comes_back_when_one_is_chosen()
{
    saveFile("Europe/London", "GMT0BST,M3.5.0/1,M10.5.0", true);
    fake_fs::files[PATH][10] ^= 0x01;
    const std::vector<uint8_t> damaged = fake_fs::files[PATH];
    tz_store::begin(true, false);
    TEST_ASSERT_TRUE(tz_store::setClock(false) == SetResult::ZoneLost);
    TEST_ASSERT_TRUE(tz_store::setClock(true) == SetResult::ZoneLost);
    TEST_ASSERT_TRUE(fake_fs::files[PATH] == damaged);
    TEST_ASSERT_TRUE(tz_store::set("Europe/London") == SetResult::Saved);
    TEST_ASSERT_FALSE(tz_store::lost());
    TEST_ASSERT_TRUE(tz_store::setsClock());
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText());
    tz_store::begin(true, false);
    TEST_ASSERT_FALSE(tz_store::lost());
    TEST_ASSERT_TRUE(tz_store::clockOn());
    TEST_ASSERT_TRUE(tz_store::setClock(false) == SetResult::Saved);
    TEST_ASSERT_FALSE(tz_store::setsClock());
}

// A newer firmware may bring a newer tz database: a saved name takes the table's rule, the clock setting stays.
void test_a_saved_zone_takes_the_rule_of_the_table()
{
    saveFile("Europe/Warsaw", "CET-1", true); // without summer time, as an old table might have had it
    tz_store::begin(true, false);
    TEST_ASSERT_EQUAL(2 * HOUR, posix_tz::utcOffsetSeconds(tz_store::rule(), JULY_2027));
    TEST_ASSERT_FALSE(tz_store::clockOn());
}

void test_a_zone_that_cannot_be_written_stays_as_it_was()
{
    tz_store::begin(true, false);
    TEST_ASSERT_TRUE(tz_store::set("Europe/London") == SetResult::Saved);
    fake_fs::failNext(Call::Rename);
    TEST_ASSERT_TRUE(tz_store::set("Asia/Tokyo") == SetResult::NotSaved);
    fake_fs::failNext(Call::OpenWrite);
    TEST_ASSERT_TRUE(tz_store::setClock(false) == SetResult::NotSaved);
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText());
    TEST_ASSERT_TRUE(tz_store::clockOn());
    tz_store::begin(true, false);
    TEST_ASSERT_EQUAL_STRING("Europe/London", tz_store::zoneText());
    TEST_ASSERT_TRUE(tz_store::clockOn());
}

void runTzStoreTests()
{
    RUN_TEST(test_the_zone_without_a_file_system_is_the_default_and_not_saved);
    RUN_TEST(test_the_zone_without_a_file_is_the_default);
    RUN_TEST(test_a_zone_is_saved_and_read_at_the_next_start);
    RUN_TEST(test_an_unknown_zone_is_not_saved);
    RUN_TEST(test_a_zone_already_saved_is_not_written_again);
    RUN_TEST(test_the_clock_setting_is_saved_and_kept_with_a_new_zone);
    RUN_TEST(test_a_damaged_zone_file_loses_the_zone);
    RUN_TEST(test_a_zone_whose_rule_cannot_be_used_is_lost);
    RUN_TEST(test_a_zone_erased_with_the_file_system_stays_lost);
    RUN_TEST(test_a_zone_erased_with_the_file_system_is_lost_without_its_marker);
    RUN_TEST(test_a_lost_zone_comes_back_when_one_is_chosen);
    RUN_TEST(test_a_saved_zone_takes_the_rule_of_the_table);
    RUN_TEST(test_a_zone_that_cannot_be_written_stays_as_it_was);
}
