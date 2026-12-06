// The files of the fake InternalFS (fakes/InternalFileSystem.h) and the failures a test can make it give, as
// littlefs gives them (no space, an I/O error, a power loss): each call that fails does nothing.
#pragma once

#include <stdint.h>

#include <InternalFileSystem.h>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fake_fs {

enum class Call { Mkdir, Remove, OpenRead, OpenWrite, Write, Rename };

extern std::map<std::string, std::vector<uint8_t>> files;
extern std::set<std::string> directories;

// The flash file system: whether it mounts, the blocks its traversal visits (a block past the end, or one visited
// far too often, is damage), whether formatting works, and whether the RAM stand-in mounts or formats.
extern bool flashMounts;
extern std::vector<uint32_t> blocks;
extern bool formatWorks;
extern bool ramMounts;
enum class Mounted { None, Flash, Ram };
extern Mounted mounted;
extern int formats;
constexpr uint32_t BLOCK_SIZE = 128;  // the core's LFS_BLOCK_SIZE
// The core configured with another file system: the configuration lfs_mount() keeps until reset().
void _getOther(const struct lfs_config *config);
constexpr uint32_t BLOCK_COUNT = 224; // 7 pages of 4 KB (0xED000-0xF3FFF)

// The next call of this kind fails; skip: the first `skip` of them go through.
void failNext(Call call, int skip = 0);
// The next write stores only half of its bytes (and says so), as on a full file system.
void shortNextWrite();
// The next write stores its bytes with one bit changed, and reports them all written (a bad flash cell).
void corruptNextWrite();
// How many calls of this kind were made since reset().
int calls(Call call);

void reset();

} // namespace fake_fs
