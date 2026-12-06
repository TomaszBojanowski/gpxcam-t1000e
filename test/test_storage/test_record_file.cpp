// record_file: a record replaces the old one only once it is written and read back whole; whatever fails on
// the way (littlefs: no space, an I/O error, a power loss) leaves the old record as it was.
#include <unity.h>

#include <string.h>

#include "fake_fs.h"
#include "record_file.h"

using fake_fs::Call;

namespace {

constexpr const char *PATH = "/gpxcam/test.bin";
constexpr const char *TEMP = "/gpxcam/test.tmp";
const uint8_t OLD[] = {1, 2, 3, 4};
const uint8_t NEW[] = {9, 8, 7, 6, 5};

bool holds(const char *path, const uint8_t *data, size_t size)
{
    const auto file = fake_fs::files.find(path);
    return file != fake_fs::files.end() && file->second.size() == size &&
           memcmp(file->second.data(), data, size) == 0;
}

void writeOld()
{
    TEST_ASSERT_TRUE(record_file::write(PATH, TEMP, OLD, sizeof(OLD)));
}

} // namespace

void test_a_record_is_written_and_read_back()
{
    TEST_ASSERT_TRUE(record_file::write(PATH, TEMP, NEW, sizeof(NEW)));
    TEST_ASSERT_TRUE(holds(PATH, NEW, sizeof(NEW)));
    TEST_ASSERT_EQUAL(0, (int)fake_fs::files.count(TEMP));
    uint8_t data[record_file::MAX_SIZE + 1];
    size_t length = 0;
    TEST_ASSERT_TRUE(record_file::read(PATH, data, sizeof(data), &length));
    TEST_ASSERT_EQUAL(sizeof(NEW), length);
    TEST_ASSERT_EQUAL_MEMORY(NEW, data, sizeof(NEW));
}

void test_a_missing_record_reads_as_missing()
{
    uint8_t data[8];
    size_t length = 99;
    TEST_ASSERT_FALSE(record_file::read(PATH, data, sizeof(data), &length));
}

// A reader that asks for one byte more than its record sees a longer file.
void test_a_longer_file_shows_in_its_length()
{
    fake_fs::directories.insert("/gpxcam");
    fake_fs::files[PATH] = {1, 2, 3, 4, 5, 6};
    uint8_t data[sizeof(OLD) + 1];
    size_t length = 0;
    TEST_ASSERT_TRUE(record_file::read(PATH, data, sizeof(data), &length));
    TEST_ASSERT_EQUAL(sizeof(OLD) + 1, length);
    // Also past a record as long as a block: one byte more is read, never more.
    fake_fs::files[PATH] = std::vector<uint8_t>(record_file::MAX_SIZE + 5, 0x55);
    uint8_t block[record_file::MAX_SIZE + 4];
    TEST_ASSERT_TRUE(record_file::read(PATH, block, sizeof(block), &length));
    TEST_ASSERT_EQUAL(record_file::MAX_SIZE + 1, length);
}

// A record as long as a block (the largest the stores could have) is written and read back whole.
void test_a_record_as_long_as_a_block_is_written()
{
    uint8_t block[record_file::MAX_SIZE];
    for (size_t i = 0; i < sizeof(block); i++)
        block[i] = (uint8_t)i;
    TEST_ASSERT_TRUE(record_file::write(PATH, TEMP, block, sizeof(block)));
    TEST_ASSERT_TRUE(holds(PATH, block, sizeof(block)));
}

void test_a_record_longer_than_a_block_is_not_written()
{
    uint8_t big[record_file::MAX_SIZE + 1] = {};
    TEST_ASSERT_FALSE(record_file::write(PATH, TEMP, big, sizeof(big)));
    TEST_ASSERT_TRUE(fake_fs::files.empty());
}

void test_the_directory_is_made_once()
{
    writeOld();
    TEST_ASSERT_TRUE(record_file::write(PATH, TEMP, NEW, sizeof(NEW)));
    TEST_ASSERT_EQUAL(1, fake_fs::calls(Call::Mkdir));
    fake_fs::reset();
    fake_fs::failNext(Call::Mkdir);
    TEST_ASSERT_FALSE(record_file::write(PATH, TEMP, NEW, sizeof(NEW)));
    TEST_ASSERT_TRUE(fake_fs::files.empty());
}

// Each failure on the way: false, and the old record stays; no temporary file is left behind except by a cut
// before the rename, which the next write clears.
void test_a_failed_write_leaves_the_old_record()
{
    const struct {
        const char *name;
        void (*fail)();
        bool tempLeft;
    } FAILURES[] = {
        {"open", [] { fake_fs::failNext(Call::OpenWrite); }, false},
        {"write", [] { fake_fs::failNext(Call::Write); }, false},
        {"short write", [] { fake_fs::shortNextWrite(); }, false},
        {"changed bytes", [] { fake_fs::corruptNextWrite(); }, false},
        {"read back", [] { fake_fs::failNext(Call::OpenRead); }, false},
        {"rename", [] { fake_fs::failNext(Call::Rename); }, true},
    };
    for (const auto &failure : FAILURES) {
        fake_fs::reset();
        writeOld();
        failure.fail();
        TEST_ASSERT_FALSE_MESSAGE(record_file::write(PATH, TEMP, NEW, sizeof(NEW)), failure.name);
        TEST_ASSERT_TRUE_MESSAGE(holds(PATH, OLD, sizeof(OLD)), failure.name);
        TEST_ASSERT_EQUAL_MESSAGE(failure.tempLeft ? 1 : 0, (int)fake_fs::files.count(TEMP), failure.name);
    }
}

// A temporary file left by a power loss: removed first, so that the new record does not append to it.
void test_a_temporary_file_left_by_a_power_loss_does_not_spoil_the_next_write()
{
    writeOld();
    fake_fs::files[TEMP] = {0xee, 0xee};
    TEST_ASSERT_TRUE(record_file::write(PATH, TEMP, NEW, sizeof(NEW)));
    TEST_ASSERT_TRUE(holds(PATH, NEW, sizeof(NEW)));
    TEST_ASSERT_EQUAL(0, (int)fake_fs::files.count(TEMP));
    fake_fs::files[TEMP] = {0xee};
    fake_fs::failNext(Call::Remove);
    TEST_ASSERT_FALSE(record_file::write(PATH, TEMP, OLD, sizeof(OLD)));
    TEST_ASSERT_TRUE(holds(PATH, NEW, sizeof(NEW)));
}

// The record read back after the rename differs: the write reports it.
void test_a_record_that_reads_back_wrong_after_the_rename_is_reported()
{
    writeOld();
    fake_fs::failNext(Call::OpenRead, 1); // the temporary file reads back, the renamed record does not
    TEST_ASSERT_FALSE(record_file::write(PATH, TEMP, NEW, sizeof(NEW)));
}

void runRecordFileTests()
{
    RUN_TEST(test_a_record_is_written_and_read_back);
    RUN_TEST(test_a_missing_record_reads_as_missing);
    RUN_TEST(test_a_longer_file_shows_in_its_length);
    RUN_TEST(test_a_record_as_long_as_a_block_is_written);
    RUN_TEST(test_a_record_longer_than_a_block_is_not_written);
    RUN_TEST(test_the_directory_is_made_once);
    RUN_TEST(test_a_failed_write_leaves_the_old_record);
    RUN_TEST(test_a_temporary_file_left_by_a_power_loss_does_not_spoil_the_next_write);
    RUN_TEST(test_a_record_that_reads_back_wrong_after_the_rename_is_reported);
}
