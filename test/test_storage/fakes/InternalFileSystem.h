// Fake of the core's InternalFileSystem.h for the host tests of the card's records (test/test_storage): the
// calls the card makes, on files in memory (fake_fs.h). As the core's Adafruit_LittleFS: FILE_O_WRITE creates the
// file and appends to it (Adafruit_LittleFS_File.cpp, _open_file()), close() reports nothing, rename() replaces
// its target, and a file can be created only in an existing directory (littlefs: LFS_ERR_NOENT).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Adafruit_LittleFS_Namespace {

enum { FILE_O_READ = 0, FILE_O_WRITE = 1 };

class Adafruit_LittleFS {
public:
    bool begin();
    bool exists(const char *path);
    bool mkdir(const char *path);
    bool remove(const char *path);
    bool rename(const char *from, const char *to);
};

class File {
public:
    explicit File(Adafruit_LittleFS &) {}
    bool open(const char *path, uint8_t mode);
    int read(void *buffer, uint16_t count);
    size_t write(const uint8_t *data, size_t size);
    void close();
    operator bool() const { return isOpen; }

private:
    bool isOpen = false;
    bool writing = false;
    char path[64] = {};
    size_t position = 0;
};

} // namespace Adafruit_LittleFS_Namespace

class InternalFileSystem : public Adafruit_LittleFS_Namespace::Adafruit_LittleFS {};
extern InternalFileSystem InternalFS;
