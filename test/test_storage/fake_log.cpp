#include "fake_log.h"

#include "log.h" // before the system headers: their LINE_MAX macro would break logger::LINE_MAX

#include <stdarg.h>
#include <stdio.h>

#include <vector>

namespace fake_log {

namespace {

struct Line {
    std::string text;
    bool kept;
};
std::vector<Line> lines;

void add(const char *fmt, va_list args, bool kept)
{
    char text[logger::LINE_MAX];
    vsnprintf(text, sizeof(text), fmt, args);
    lines.push_back({text, kept});
}

} // namespace

bool logged(const char *part)
{
    for (const Line &line : lines)
        if (line.text.find(part) != std::string::npos)
            return true;
    return false;
}

bool kept(const char *part)
{
    for (const Line &line : lines)
        if (line.kept && line.text.find(part) != std::string::npos)
            return true;
    return false;
}

void clear()
{
    lines.clear();
}

void print()
{
    for (const Line &line : lines)
        printf("%s %s\n", line.kept ? "[log]" : "[   ]", line.text.c_str());
}

} // namespace fake_log

namespace logger {

void line(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    fake_log::add(fmt, args, true);
    va_end(args);
}

void transient(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    fake_log::add(fmt, args, false);
    va_end(args);
}

} // namespace logger
