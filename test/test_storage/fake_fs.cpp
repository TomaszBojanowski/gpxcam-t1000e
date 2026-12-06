#include "fake_fs.h"

#include <string.h>

#include <InternalFileSystem.h>

InternalFileSystem InternalFS;

namespace fake_fs {

std::map<std::string, std::vector<uint8_t>> files;
std::set<std::string> directories;

namespace {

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

int calls(Call call)
{
    return counts[call];
}

void reset()
{
    files.clear();
    directories.clear();
    failAfter.clear();
    counts.clear();
    shortWrite = false;
    corruptWrite = false;
}

} // namespace fake_fs

namespace Adafruit_LittleFS_Namespace {

using fake_fs::Call;

bool Adafruit_LittleFS::begin()
{
    return true; // mounted already (storage::begin())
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
        fake_fs::files[name]; // created when missing
    } else if (fake_fs::files.count(name) == 0) {
        return false;
    }
    strncpy(path, name, sizeof(path) - 1);
    position = writing ? fake_fs::files[name].size() : 0; // a write appends
    isOpen = true;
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
    std::vector<uint8_t> &file = fake_fs::files[path];
    file.insert(file.end(), data, data + stored);
    if (fake_fs::corruptWrite && stored > 0)
        file[file.size() - stored] ^= 0x01;
    fake_fs::corruptWrite = false;
    position = file.size();
    return stored;
}

void File::close()
{
    isOpen = false;
}

} // namespace Adafruit_LittleFS_Namespace
