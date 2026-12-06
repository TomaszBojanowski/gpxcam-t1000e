// settings_store: the card's own settings come from their file, or the defaults; a change is in effect only once
// it is saved.
#include <unity.h>

#include "fake_fs.h"
#include "fake_log.h"
#include "settings_record.h"
#include "settings_store.h"

using fake_fs::Call;
using settings_store::SetResult;

namespace {

constexpr const char *PATH = "/gpxcam/settings.bin";

void saveFile(const settings_record::Record &record)
{
    uint8_t data[settings_record::SIZE];
    settings_record::encode(record, data);
    fake_fs::directories.insert("/gpxcam");
    fake_fs::files[PATH].assign(data, data + sizeof(data));
}

void expectDefaults()
{
    TEST_ASSERT_TRUE(settings_store::sound() == settings_record::DEFAULTS.sound);
    TEST_ASSERT_TRUE(settings_store::updates() == settings_record::DEFAULTS.updates);
    TEST_ASSERT_EQUAL(settings_record::DEFAULTS.shutter, settings_store::shutter());
}

} // namespace

void test_settings_without_a_file_system_are_the_defaults_and_not_saved()
{
    settings_store::begin(false);
    expectDefaults();
    TEST_ASSERT_TRUE(fake_log::kept("settings: file system not available - using the defaults"));
    TEST_ASSERT_TRUE(settings_store::setSound(sound_rules::Setting::Quiet) == SetResult::NotSaved);
    expectDefaults();
    TEST_ASSERT_TRUE(fake_fs::files.empty());
}

void test_settings_without_a_file_are_the_defaults()
{
    settings_store::begin(true);
    expectDefaults();
    TEST_ASSERT_FALSE(fake_log::kept("settings:"));
}

void test_settings_are_saved_and_read_at_the_next_start()
{
    settings_store::begin(true);
    TEST_ASSERT_TRUE(settings_store::setSound(sound_rules::Setting::Quiet) == SetResult::Saved);
    TEST_ASSERT_TRUE(settings_store::setUpdates(link_policy::Updates::Frequent) == SetResult::Saved);
    TEST_ASSERT_TRUE(settings_store::setShutter(true) == SetResult::Saved);
    TEST_ASSERT_TRUE(settings_store::sound() == sound_rules::Setting::Quiet); // in effect at once
    TEST_ASSERT_TRUE(settings_store::updates() == link_policy::Updates::Frequent);
    TEST_ASSERT_TRUE(settings_store::shutter());
    settings_store::begin(true);
    TEST_ASSERT_TRUE(settings_store::sound() == sound_rules::Setting::Quiet);
    TEST_ASSERT_TRUE(settings_store::updates() == link_policy::Updates::Frequent);
    TEST_ASSERT_TRUE(settings_store::shutter());
}

// A setting the file already holds is not written again; a default not in a file yet is.
void test_a_setting_already_saved_is_not_written_again()
{
    settings_store::begin(true);
    TEST_ASSERT_TRUE(settings_store::setSound(settings_record::DEFAULTS.sound) == SetResult::Saved);
    const int writes = fake_fs::calls(Call::Write);
    TEST_ASSERT_TRUE(settings_store::setSound(settings_record::DEFAULTS.sound) == SetResult::Unchanged);
    settings_store::begin(true); // read from the file at the next start
    TEST_ASSERT_TRUE(settings_store::setSound(settings_record::DEFAULTS.sound) == SetResult::Unchanged);
    TEST_ASSERT_EQUAL(writes, fake_fs::calls(Call::Write));
}

void test_a_damaged_settings_file_gives_the_defaults()
{
    settings_record::Record saved = settings_record::DEFAULTS;
    saved.sound = sound_rules::Setting::Off;
    saveFile(saved);
    fake_fs::files[PATH][2] ^= 0x01;
    settings_store::begin(true);
    expectDefaults();
    TEST_ASSERT_TRUE(fake_log::kept("settings: /gpxcam/settings.bin is damaged ("));
    saveFile(saved);
    fake_fs::files[PATH].push_back(0);
    fake_log::clear();
    settings_store::begin(true);
    expectDefaults();
    TEST_ASSERT_TRUE(fake_log::kept("is damaged ("));
    TEST_ASSERT_TRUE(settings_store::setSound(sound_rules::Setting::Off) == SetResult::Saved); // writes it anew
    settings_store::begin(true);
    TEST_ASSERT_TRUE(settings_store::sound() == sound_rules::Setting::Off);
}

void test_a_setting_that_cannot_be_written_stays_as_it_was()
{
    settings_store::begin(true);
    TEST_ASSERT_TRUE(settings_store::setSound(sound_rules::Setting::Quiet) == SetResult::Saved);
    fake_fs::failNext(Call::OpenWrite);
    TEST_ASSERT_TRUE(settings_store::setSound(sound_rules::Setting::Off) == SetResult::NotSaved);
    TEST_ASSERT_TRUE(settings_store::sound() == sound_rules::Setting::Quiet);
    settings_store::begin(true);
    TEST_ASSERT_TRUE(settings_store::sound() == sound_rules::Setting::Quiet);
}

void runSettingsStoreTests()
{
    RUN_TEST(test_settings_without_a_file_system_are_the_defaults_and_not_saved);
    RUN_TEST(test_settings_without_a_file_are_the_defaults);
    RUN_TEST(test_settings_are_saved_and_read_at_the_next_start);
    RUN_TEST(test_a_setting_already_saved_is_not_written_again);
    RUN_TEST(test_a_damaged_settings_file_gives_the_defaults);
    RUN_TEST(test_a_setting_that_cannot_be_written_stays_as_it_was);
}
