// The card's log (log.h) in the storage tests: the lines, and whether each is kept in the history.
#pragma once

#include <string>

namespace fake_log {

bool logged(const char *part);
bool kept(const char *part); // logger::line: in the history
void clear();
void print(); // for a failing test

} // namespace fake_log
