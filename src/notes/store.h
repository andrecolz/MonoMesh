#pragma once
#include "editor.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>

namespace MonoMesh {
namespace Notes {
struct Entry {
    std::string id, title;
};
inline bool valid(const std::string& s) {
    for (size_t p = 0; p < s.size();) {
        unsigned c = uint8_t(s[p++]);
        if (c < 128) {
            if (c < 32 && c != '\n')
                return false;
            continue;
        }
        if (c < 194 || c > 244)
            return false;
        int n = c < 224 ? 1 : c < 240 ? 2 : 3;
        if (p + n > s.size())
            return false;
        unsigned b = uint8_t(s[p]);
        if ((c == 224 && b < 160) || (c == 237 && b >= 160) || (c == 240 && b < 144) ||
            (c == 244 && b >= 144))
            return false;
        while (n--)
            if (!trail(s[p++]))
                return false;
    }
    return true;
}
inline uint32_t fingerprint(const std::string& data) {
    uint32_t h = 2166136261U;
    for (unsigned char c : data)
        h = (h ^ c) * 16777619U;
    return h;
}
struct Store {
    std::string root;
    explicit Store(std::string dir = "/sdcard/monomesh/notes") : root(dir + "/") {}
    bool absent(const std::string& file) const {
        struct stat st;
        return stat(file.c_str(), &st) < 0 && errno == ENOENT;
    }
    bool unused(const std::string& id) const {
        return absent(root + id + ".txt") && absent(root + id + ".bak") && absent(root + id + ".tmp");
    }
    bool read(const std::string& path, std::string& data) const {
        struct stat st;
        if (stat(path.c_str(), &st) || st.st_size <= 0 || size_t(st.st_size) > MaxTitle + 1 + MaxBody)
            return false;
        FILE* file = fopen(path.c_str(), "rb");
        if (!file)
            return false;
        data.resize(st.st_size);
        bool ok = fread(&data[0], 1, data.size(), file) == data.size() && fgetc(file) == EOF && !ferror(file);
        return fclose(file) == 0 && ok;
    }
    bool list(std::vector<Entry>& out) const {
        out.clear();
        std::string dir = root.substr(0, root.size() - 1);
        if (mkdir(dir.c_str(), 0755) && errno != EEXIST)
            return false;
        DIR* d = opendir(dir.c_str());
        if (!d)
            return false;
        std::vector<std::string> ids;
        errno = 0;
        while (auto e = readdir(d)) {
            std::string name = e->d_name;
            if (name.size() != 20 || (name.substr(16) != ".txt" && name.substr(16) != ".bak"))
                continue;
            if (name.find_first_not_of("0123456789abcdef") == 16)
                ids.push_back(name.substr(0, 16));
        }
        bool ok = !errno;
        if (closedir(d) || !ok)
            return false;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (auto& id : ids) {
            std::string path = root + id + ".txt";
            // A power cut between renames leaves only the previous committed version.
            if (absent(path) && rename((root + id + ".bak").c_str(), path.c_str())) {
                ok = false;
                continue;
            }
            FILE* f = fopen(path.c_str(), "rb");
            if (!f) {
                ok = false;
                continue;
            }
            char line[MaxTitle + 2] = {};
            bool good = fgets(line, sizeof line, f) && strchr(line, '\n');
            if (fclose(f) || !good) {
                ok = false;
                continue;
            }
            *strchr(line, '\n') = 0;
            if (!valid(line)) {
                ok = false;
                continue;
            }
            out.push_back({id, line});
        }
        std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.title < b.title; });
        return ok;
    }
    bool load(const std::string& id, std::string& data) const {
        if (!read(root + id + ".txt", data) || !valid(data))
            return false;
        size_t split = data.find('\n');
        return split <= MaxTitle && data.size() - split - 1 <= MaxBody;
    }
    bool removeIfPresent(const std::string& path) const {
        return unlink(path.c_str()) == 0 || errno == ENOENT;
    }
    // Cursor metadata is optional. Reject stale, torn and non-UTF-8-boundary offsets.
    bool remember(const std::string& id, uint32_t version, size_t body, size_t title, bool heading) const {
        auto path = root + id + ".pos";
        FILE* file = fopen(path.c_str(), "wb");
        if (!file)
            return false;
        bool ok = fprintf(file, "%08lx %lu %lu %d!\n", (unsigned long)version, (unsigned long)body,
                          (unsigned long)title, int(heading)) > 0;
        return fclose(file) == 0 && ok;
    }
    void restore(const std::string& id, uint32_t version, Editor& e) const {
        FILE* file = fopen((root + id + ".pos").c_str(), "rb");
        if (!file)
            return;
        unsigned long hash, b, t;
        int focus;
        char marker;
        bool ok = fscanf(file, "%lx %lu %lu %d%c", &hash, &b, &t, &focus, &marker) == 5;
        fclose(file);
        if (!ok || marker != '!' || hash != version || b > e.body.text.size() || t > e.title.text.size() ||
            trail(e.body.text[b]) || trail(e.title.text[t]) || (focus != 0 && focus != 1))
            return;
        e.body.move(b);
        e.title.move(t);
        e.heading = focus;
    }
    bool erase(const std::string& id) const {
        return removeIfPresent(root + id + ".pos") && removeIfPresent(root + id + ".tmp") &&
               removeIfPresent(root + id + ".bak") && unlink((root + id + ".txt").c_str()) == 0;
    }
    bool save(const std::string& id, const std::string& data, bool fresh, uint32_t expected) const {
        auto base = root + id, txt = base + ".txt", tmp = base + ".tmp", bak = base + ".bak";
        std::string check;
        if (fresh) {
            if (!absent(txt) || !absent(bak))
                return false;
        } else if (!read(txt, check) || fingerprint(check) != expected)
            return false;
        int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0)
            return false;
        bool ok = write(fd, data.data(), data.size()) == ssize_t(data.size()) && fsync(fd) == 0;
        if (close(fd) || !ok || !read(tmp, check) || check != data)
            return false;
        if (!fresh && (!removeIfPresent(bak) || rename(txt.c_str(), bak.c_str())))
            return false;
        if (rename(tmp.c_str(), txt.c_str())) {
            if (!fresh)
                rename(bak.c_str(), txt.c_str());
            return false;
        }
        return true;
    }
};
} // namespace Notes
} // namespace MonoMesh
