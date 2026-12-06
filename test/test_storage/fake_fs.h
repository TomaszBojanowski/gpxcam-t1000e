// The files of the fake InternalFS (fakes/InternalFileSystem.h) and the failures a test can make it give, as
// littlefs gives them (no space, an I/O error, a power loss): each call that fails does nothing.
#pragma once

#include <stdint.h>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace fake_fs {

enum class Call { Mkdir, Remove, OpenRead, OpenWrite, Write, Rename };

extern std::map<std::string, std::vector<uint8_t>> files;
extern std::set<std::string> directories;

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
