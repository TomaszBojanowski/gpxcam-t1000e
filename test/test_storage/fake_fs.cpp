#include "fake_fs.h"

#include <string.h>

#include <InternalFileSystem.h>

InternalFileSystem InternalFS;

namespace fake_fs {

std::map<std::string, std::vector<uint8_t>> files;
std::set<std::string> directories;
bool flashMounts = true;
std::vector<uint32_t> blocks;
bool formatWorks = true;
Mounted mounted = Mounted::Flash;
int flashFormats = 0;
int openFiles = 0;

namespace {

const lfs_config flashConfig = {nullptr, nullptr, nullptr, nullptr, nullptr, BLOCK_SIZE, BLOCK_SIZE, BLOCK_SIZE,
                                 BLOCK_COUNT, 128};
const lfs_config *lastConfig = &flashConfig; // kept by a failed mount too (lfs_init())
lfs_t lfs = {&flashConfig};
const lfs_config *otherConfig = nullptr; // _getOther()
const lfs_config *ramConfig = nullptr;   // the last config given for a file system in RAM

// A superblock of the fake RAM file system, at an offset in its first block (littlefs 1.7 puts "littlefs" there).
const uint8_t SUPERBLOCK[] = {'l', 'i', 't', 't', 'l', 'e', 'f', 's'};
constexpr lfs_off_t SUPERBLOCK_OFFSET = 8;

bool usableConfig(const lfs_config *c)
{
    return c->read != nullptr && c->prog != nullptr && c->erase != nullptr && c->sync != nullptr && c->read_size > 0 &&
           c->prog_size > 0 && c->block_size >= SUPERBLOCK_OFFSET + sizeof(SUPERBLOCK) && c->block_count >= 2 &&
           c->lookahead > 0 && c->lookahead % 32 == 0; // littlefs 1.7: a multiple of 32
}

bool ramHoldsFileSystem(const lfs_config *c)
{
    uint8_t read[sizeof(SUPERBLOCK)] = {};
    return usableConfig(c) && c->read(c, 0, SUPERBLOCK_OFFSET, read, sizeof(read)) == 0 &&
           memcmp(read, SUPERBLOCK, sizeof(read)) == 0;
}

bool formatRam(const lfs_config *c)
{
    if (!usableConfig(c))
        return false;
    for (lfs_block_t block = 0; block < c->block_count; block++)
        if (c->erase(c, block) != 0)
            return false;
    return c->prog(c, 0, SUPERBLOCK_OFFSET, SUPERBLOCK, sizeof(SUPERBLOCK)) == 0 && c->sync(c) == 0;
}

// The configuration the core gives InternalFS: the flash file system, or another one (_getOther()).
const lfs_config *coreConfig()
{
    return otherConfig != nullptr ? otherConfig : &flashConfig;
}
std::map<Call, int> failAfter; // the calls of each kind that still go through before one fails
std::map<Call, int> counts;
bool shortWrite = false;
bool corruptWrite = false;

// Counts the call; true if it is to fail.
bool fails(Call call)
{
    counts[call]++;
    const auto pending = failAfter.find(call);
    if (pending == failAfter.end())
        return false;
    if (pending->second > 0) {
        pending->second--;
        return false;
    }
    failAfter.erase(pending);
    return true;
}

std::string parentOf(const std::string &path)
{
    const size_t slash = path.rfind('/');
    return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
}

bool directoryExists(const std::string &path)
{
    return path == "/" || directories.count(path) != 0;
}

} // namespace

void failNext(Call call, int skip)
{
    failAfter[call] = skip;
}

void shortNextWrite()
{
    shortWrite = true;
}

void corruptNextWrite()
{
    corruptWrite = true;
}

void restart()
{
    mounted = Mounted::None;
    if (ramConfig != nullptr)
        ramConfig->erase(ramConfig, 0);
}

void _getOther(const lfs_config *config)
{
    otherConfig = config;
    lastConfig = config;
    lfs.cfg = config;
}

int calls(Call call)
{
    return counts[call];
}

void reset()
{
    files.clear();
    directories.clear();
    flashMounts = true;
    blocks = {0, 1};
    formatWorks = true;
    mounted = Mounted::Flash; // as after storage::begin() on a good card
    flashFormats = 0;
    openFiles = 0;
    lastConfig = &flashConfig;
    lfs.cfg = &flashConfig;
    otherConfig = nullptr;
    failAfter.clear();
    counts.clear();
    shortWrite = false;
    corruptWrite = false;
}

} // namespace fake_fs

namespace Adafruit_LittleFS_Namespace {

using fake_fs::Call;

// As the library (Adafruit_LittleFS.cpp): mounted already, nothing changes; a config given is kept for the next
// calls; lfs_mount() keeps it in the file system also when it fails.
bool Adafruit_LittleFS::begin(lfs_config *config)
{
    if (fake_fs::mounted != fake_fs::Mounted::None)
        return true;
    if (config != nullptr)
        fake_fs::lastConfig = config;
    fake_fs::lfs.cfg = fake_fs::lastConfig;
    const bool ram = fake_fs::lastConfig != fake_fs::coreConfig();
    if (ram)
        fake_fs::ramConfig = fake_fs::lastConfig;
    if (ram ? fake_fs::ramHoldsFileSystem(fake_fs::lastConfig) : fake_fs::flashMounts)
        fake_fs::mounted = ram ? fake_fs::Mounted::Ram : fake_fs::Mounted::Flash;
    return fake_fs::mounted != fake_fs::Mounted::None;
}

void Adafruit_LittleFS::end()
{
    fake_fs::mounted = fake_fs::Mounted::None;
}

// Formats the file system of the last config, and mounts it again only if it was mounted.
bool Adafruit_LittleFS::format()
{
    if (!fake_fs::formatWorks)
        return false;
    const bool ram = fake_fs::lastConfig != fake_fs::coreConfig();
    if (!ram)
        fake_fs::flashFormats++;
    if (ram) {
        if (!fake_fs::formatRam(fake_fs::lastConfig))
            return false;
    } else {
        fake_fs::files.clear();
        fake_fs::directories.clear();
        fake_fs::flashMounts = true;
        fake_fs::blocks = {0, 1};
    }
    if (fake_fs::mounted != fake_fs::Mounted::None)
        fake_fs::mounted = ram ? fake_fs::Mounted::Ram : fake_fs::Mounted::Flash;
    return true;
}

lfs_t *Adafruit_LittleFS::_getFS()
{
    return &fake_fs::lfs;
}

bool Adafruit_LittleFS::exists(const char *path)
{
    return fake_fs::files.count(path) != 0 || fake_fs::directoryExists(path);
}

bool Adafruit_LittleFS::mkdir(const char *path)
{
    if (fake_fs::fails(Call::Mkdir) || exists(path) || !fake_fs::directoryExists(fake_fs::parentOf(path)))
        return false;
    fake_fs::directories.insert(path);
    return true;
}

bool Adafruit_LittleFS::remove(const char *path)
{
    if (fake_fs::fails(Call::Remove) || fake_fs::files.count(path) == 0)
        return false;
    fake_fs::files.erase(path);
    return true;
}

bool Adafruit_LittleFS::rename(const char *from, const char *to)
{
    if (fake_fs::fails(Call::Rename) || fake_fs::files.count(from) == 0 ||
        !fake_fs::directoryExists(fake_fs::parentOf(to)))
        return false;
    fake_fs::files[to] = fake_fs::files[from]; // replaces the target, as lfs_rename()
    fake_fs::files.erase(from);
    return true;
}

bool File::open(const char *name, uint8_t mode)
{
    writing = mode == FILE_O_WRITE;
    if (fake_fs::fails(writing ? Call::OpenWrite : Call::OpenRead))
        return false;
    if (writing) {
        if (!fake_fs::directoryExists(fake_fs::parentOf(name)))
            return false;
        fake_fs::files[name]; // created when missing, empty until a close commits what is written
    } else if (fake_fs::files.count(name) == 0) {
        return false;
    }
    strncpy(path, name, sizeof(path) - 1);
    pending = writing ? new std::vector<uint8_t>(fake_fs::files[name]) : nullptr; // a write appends
    position = 0;
    isOpen = true;
    fake_fs::openFiles++;
    return true;
}

int File::read(void *buffer, uint16_t count)
{
    if (!isOpen || writing)
        return -1;
    const std::vector<uint8_t> &data = fake_fs::files[path];
    const size_t n = position >= data.size() ? 0 : (data.size() - position < count ? data.size() - position : count);
    memcpy(buffer, data.data() + position, n);
    position += n;
    return (int)n;
}

size_t File::write(const uint8_t *data, size_t size)
{
    if (!isOpen || !writing || fake_fs::fails(Call::Write))
        return 0;
    const size_t stored = fake_fs::shortWrite ? size / 2 : size;
    fake_fs::shortWrite = false;
    std::vector<uint8_t> &file = *static_cast<std::vector<uint8_t> *>(pending);
    file.insert(file.end(), data, data + stored);
    if (fake_fs::corruptWrite && stored > 0)
        file[file.size() - stored] ^= 0x01;
    fake_fs::corruptWrite = false;
    return stored;
}

void File::close()
{
    if (!isOpen)
        return;
    if (writing) {
        std::vector<uint8_t> *written = static_cast<std::vector<uint8_t> *>(pending);
        fake_fs::files[path] = *written; // lfs_file_close() commits
        delete written;
        pending = nullptr;
    }
    isOpen = false;
    fake_fs::openFiles--;
}

} // namespace Adafruit_LittleFS_Namespace

bool InternalFileSystem::begin()
{
    if (Adafruit_LittleFS::begin())
        return true;
    return format() && Adafruit_LittleFS::begin();
}

int lfs_traverse(lfs_t *, int (*cb)(void *, lfs_block_t), void *data)
{
    for (const uint32_t block : fake_fs::blocks) {
        const int error = cb(data, block);
        if (error != 0)
            return error;
    }
    return 0;
}
