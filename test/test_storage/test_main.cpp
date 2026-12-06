// Host tests of the card's records in its file system against a fake InternalFS (fake_fs.h):
// pio test -e native_storage. Each test starts with an empty file system; a failing test prints the log.
#include <unity.h>

#include "fake_flash.h"
#include "fake_fs.h"
#include "fake_gps.h"
#include "fake_log.h"
#include "fake_soc.h"

void runRecordFileTests();
void runSettingsStoreTests();
void runTzStoreTests();
void runStorageTests();
void runPairingStoreTests();

void setUp()
{
    fake_fs::reset();
    fake_flash::reset();
    fake_soc::reset();
    fake_log::clear();
    fake_gps::hasTime = false;
}

void tearDown()
{
    if (Unity.CurrentTestFailed)
        fake_log::print();
    TEST_ASSERT_EQUAL_MESSAGE(0, fake_fs::openFiles, "a file left open");
}

int main(int, char **)
{
    UNITY_BEGIN();
    runRecordFileTests();
    runSettingsStoreTests();
    runTzStoreTests();
    runStorageTests();
    runPairingStoreTests();
    return UNITY_END();
}
