#pragma once
#include <cerrno>
#include <cstdio>
#include <cstdarg>
#include <sys/stat.h>
#include <unistd.h>

namespace MonoMesh {
namespace StorageIO {

enum class Line { Ok, Invalid, Error };

// Drain overlong rows. A failed read with bytes outstanding must stop the
// caller, even if the driver returned a valid prefix before the failure.
template<class File, class Text>
Line readLineBounded(File& f, Text& out, size_t maxLen, bool requireNewline = false) {
    out = "";
    bool overflow = false;
    while (f.available()) {
        const int c = f.read();
        if (c < 0) return Line::Error;
        if (c == '\n') return overflow ? Line::Invalid : Line::Ok;
        if (c == '\r') continue;
        if (out.length() >= maxLen) overflow = true;
        else out += (char)c;
    }
    return requireNewline || overflow ? Line::Invalid : Line::Ok;
}

inline bool absent(const char* path) {
    struct stat st;
    return stat(path, &st) < 0 && errno == ENOENT;
}

// Retain a confirmed incomplete first write without blocking future saves.
// Never overwrite a previous partial copy.
inline bool keepPartial(const char* tmp) {
    char path[96];
    const int n = snprintf(path, sizeof(path), "%s.partial", tmp);
    return n > 0 && size_t(n) < sizeof(path) && absent(path) && rename(tmp, path) == 0;
}

// Paths are absolute VFS paths. Leave an unreadable or unpromotable file
// untouched and block writes to that dataset until the next mount.
inline bool recover(const char* tmp, const char* final, size_t limit) {
    struct stat st;
    if (stat(tmp, &st) != 0) return errno == ENOENT;
    const auto size = st.st_size;
    if (stat(final, &st) == 0) return unlink(tmp) == 0;
    if (errno != ENOENT || size < 0 || size_t(size) > limit) return false;
    if (size == 0) return keepPartial(tmp);
    FILE* f = fopen(tmp, "rb");
    if (!f) return false;
    const int last = fseek(f, size - 1, SEEK_SET) == 0 ? fgetc(f) : EOF;
    if (fclose(f) != 0 || last == EOF) return false;
    if (last != '\n') return keepPartial(tmp);
    return rename(tmp, final) == 0;
}

// Keep the requested length independent of the number of bytes accepted.
inline bool __attribute__((format(printf, 2, 3))) writeRow(FILE* f, const char* format, ...) {
    char row[512];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(row, sizeof(row), format, args);
    va_end(args);
    return n > 0 && size_t(n) < sizeof(row) && fwrite(row, 1, n, f) == size_t(n);
}

inline bool publish(FILE* f, bool ok, const char* tmp, const char* final) {
    const long expected = ok ? ftell(f) : -1;
    ok = expected > 0 && !ferror(f) && fflush(f) == 0 && fsync(fileno(f)) == 0;
    struct stat st;
    if (fclose(f) != 0 || !ok || stat(tmp, &st) != 0 || st.st_size != expected) {
        unlink(tmp);
        return false;
    }
    if (unlink(final) != 0 && errno != ENOENT) return false;
    return rename(tmp, final) == 0;
}

} // namespace StorageIO
} // namespace MonoMesh
