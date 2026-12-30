// Linux host: g++ -std=c++11 -O2 tools/tests/test_storage_io.cpp -Wl,--wrap=rename,--wrap=fwrite -o /tmp/test_storage && /tmp/test_storage
#include "../../src/storage_io.h"
#include <cassert>
#include <cstdlib>
#include <string>

using namespace MonoMesh::StorageIO;

static bool failRename, shortWrite;
extern "C" int __real_rename(const char*, const char*);
extern "C" int __wrap_rename(const char* from, const char* to) {
    if (!failRename) return __real_rename(from, to);
    errno = EIO;
    return -1;
}
extern "C" size_t __real_fwrite(const void*, size_t, size_t, FILE*);
extern "C" size_t __wrap_fwrite(const void* data, size_t size, size_t count, FILE* f) {
    return __real_fwrite(data, size, shortWrite ? count / 2 : count, f);
}

struct Reader {
    std::string data;
    size_t pos, failure;
    bool available() const { return pos < data.size(); }
    int read() { return pos == failure ? -1 : data[pos++]; }
};

static std::string content(const char* path) {
    char buf[64];
    FILE* f = fopen(path, "rb");
    assert(f);
    const auto len = fread(buf, 1, sizeof(buf), f);
    assert(!ferror(f) && fclose(f) == 0);
    return std::string(buf, len);
}

int main() {
    std::string line;
    Reader stuck{"abc\n", 0, 0};
    assert(readLineBounded(stuck, line, 16) == Line::Error);
    stuck.failure = 2;
    assert(readLineBounded(stuck, line, 16) == Line::Error);
    Reader rows{"abcd\nxy\r\nz", 0, 100};
    assert(readLineBounded(rows, line, 3) == Line::Invalid);
    assert(readLineBounded(rows, line, 3) == Line::Ok && line == "xy");
    assert(readLineBounded(rows, line, 3) == Line::Ok && line == "z");

    char dir[] = "/tmp/monomesh-io-XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    const char* tmp = "test.tmp";
    const char* final = "test.csv";
    FILE* f = fopen(tmp, "wb");
    assert(f && writeRow(f, "original\n") && publish(f, true, tmp, final));
    for (bool header : {true, false}) {
        f = fopen(tmp, "wb");
        assert(f);
        if (!header) assert(writeRow(f, "header\n"));
        shortWrite = true;
        bool ok = writeRow(f, "%s\n", header ? "header" : "last record");
        shortWrite = false;
        assert(!ok && !publish(f, ok, tmp, final));
        assert(content(final) == "original\n" && absent(tmp));
    }
    f = fopen(tmp, "wb");
    assert(f && writeRow(f, "replacement\n"));
    failRename = true;
    assert(!publish(f, true, tmp, final));
    assert(absent(final) && !recover(tmp, final, 256));
    assert(content(tmp) == "replacement\n");
    failRename = false;
    assert(recover(tmp, final, 256) && absent(tmp));
    assert(content(final) == "replacement\n");
    assert(unlink(final) == 0);
    f = fopen(tmp, "wb");
    assert(f && writeRow(f, "partial") && fclose(f) == 0);
    assert(recover(tmp, final, 256) && absent(final) && absent(tmp));
    assert(content("test.tmp.partial") == "partial");
    assert(unlink("test.tmp.partial") == 0 && chdir("/") == 0 && rmdir(dir) == 0);
}
