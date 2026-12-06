// Fake of the core's InternalFileSystem.h for the host tests of the card's records (test/test_storage): the
// calls the card makes, on files in memory (fake_fs.h). As the core's Adafruit_LittleFS: FILE_O_WRITE creates the
// file and appends to it (Adafruit_LittleFS_File.cpp, _open_file()); what is written counts only once close()
// commits it (lfs_file_close()), and close() reports nothing; a File not closed keeps its memory (no destructor);
// rename() replaces its target; a file can be created only in an existing directory (littlefs: LFS_ERR_NOENT).
#pragma once

#include <stddef.h>
#include <stdint.h>

// What storage.cpp uses of littlefs 1.7 (lfs.h): the configuration, the mounted file system and its traversal.
typedef uint32_t lfs_size_t;
typedef uint32_t lfs_off_t;
typedef uint32_t lfs_block_t;
enum { LFS_ERR_CORRUPT = -52 };
struct lfs_config {
    void *context;
    int (*read)(const lfs_config *c, lfs_block_t block, lfs_off_t off, void *buffer, lfs_size_t size);
    int (*prog)(const lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buffer, lfs_size_t size);
    int (*erase)(const lfs_config *c, lfs_block_t block);
    int (*sync)(const lfs_config *c);
    lfs_size_t read_size;
    lfs_size_t prog_size;
    lfs_size_t block_size;
    lfs_size_t block_count;
    lfs_size_t lookahead;
};
struct lfs_t {
    const lfs_config *cfg;
};
// Passes each block of every directory and file to cb before reading it (fake_fs::blocks), and stops at cb's error.
int lfs_traverse(lfs_t *lfs, int (*cb)(void *, lfs_block_t), void *data);

namespace Adafruit_LittleFS_Namespace {

enum { FILE_O_READ = 0, FILE_O_WRITE = 1 };

class Adafruit_LittleFS {
public:
    // Mounts, and never formats: the flash file system (fake_fs::flashMounts), or with a config the RAM one.
    bool begin(lfs_config *config = nullptr);
    void end();
    bool format(); // the file system begin() last used, or will use
    lfs_t *_getFS();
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
    void *pending = nullptr; // what a write adds before close() commits it (a std::vector<uint8_t>)
};

} // namespace Adafruit_LittleFS_Namespace

// As the core's InternalFileSystem::begin(): mounts the flash file system and, when it does not mount, formats it.
class InternalFileSystem : public Adafruit_LittleFS_Namespace::Adafruit_LittleFS {
public:
    bool begin();
};
extern InternalFileSystem InternalFS;
