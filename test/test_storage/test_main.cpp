// Host tests of the card's records in its file system against a fake InternalFS (fake_fs.h):
// pio test -e native_storage. Each test starts with an empty file system; a failing test prints the log.
#include <unity.h>

#include "fake_fs.h"
#include "fake_log.h"

void runRecordFileTests();

void setUp()
{
    fake_fs::reset();
    fake_log::clear();
}

void tearDown()
{
    if (Unity.CurrentTestFailed)
        fake_log::print();
}

int main(int, char **)
{
    UNITY_BEGIN();
    runRecordFileTests();
    return UNITY_END();
}
