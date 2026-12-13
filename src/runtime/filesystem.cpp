#include "filesystem.h"

#include <algorithm>

namespace rt {
namespace fs {

namespace {
// Serialises writers (Balatro's save thread vs. deletes from the game
// thread). Reads, stats and listings take no lock: the platform calls are
// thread safe, and a read must never wait for another thread's file I/O.
// (A global lock here made the game thread wait whenever the sound thread
// loaded a multi-megabyte music track from USB.)
plat::Mutex& writeMutex() {
    static plat::Mutex m;
    return m;
}
}  // namespace

void init() { plat::dirCreate(plat::saveRoot()); }

bool normalize(const std::string& in, std::string& out) {
    std::vector<std::string> parts;
    std::string cur;
    for (size_t i = 0; i <= in.size(); ++i) {
        char c = i < in.size() ? in[i] : '/';
        if (c == '\\') c = '/';
        if (c == '/') {
            if (cur == "..") return false;
            if (!cur.empty() && cur != ".") parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.clear();
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += '/';
        out += parts[i];
    }
    return true;
}

static std::string savePath(const std::string& p) { return plat::joinPath(plat::saveRoot(), p); }
static std::string sourcePath(const std::string& p) { return plat::joinPath(plat::sourceRoot(), p); }

// love.filesystem.mount: folders mapped into the game's paths (mods' assets).
struct Mount {
    std::string dir;     // native folder
    std::string point;   // normalised game path ("" = the root)
};

plat::Mutex& mountMutex() {
    static plat::Mutex m;
    return m;
}

std::vector<Mount>& mounts() {
    static std::vector<Mount> m;
    return m;
}

// Native paths for game path p in the mounted folders, in search order.
static void mountedPaths(const std::string& p, std::vector<std::string>& out) {
    plat::Lock lock(mountMutex());
    const std::vector<Mount>& ms = mounts();
    for (size_t i = 0; i < ms.size(); ++i) {
        const std::string& m = ms[i].point;
        if (m.empty()) out.push_back(plat::joinPath(ms[i].dir, p));
        else if (p == m) out.push_back(ms[i].dir);
        else if (p.size() > m.size() && p.compare(0, m.size(), m) == 0 && p[m.size()] == '/')
            out.push_back(plat::joinPath(ms[i].dir, p.substr(m.size() + 1)));
    }
}

bool mount(const std::string& nativeDir, const std::string& point, bool append) {
    plat::PathInfo info;
    if (!plat::pathInfo(nativeDir, info) || info.type != plat::PATH_DIR) return false;
    std::string p;
    if (!normalize(point, p)) return false;
    plat::Lock lock(mountMutex());
    std::vector<Mount>& ms = mounts();
    for (size_t i = 0; i < ms.size(); ++i)
        if (ms[i].dir == nativeDir) return true;
    Mount m;
    m.dir = nativeDir;
    m.point = p;
    if (append) ms.push_back(m);
    else ms.insert(ms.begin(), m);
    return true;
}

bool unmount(const std::string& nativeDir) {
    plat::Lock lock(mountMutex());
    std::vector<Mount>& ms = mounts();
    for (size_t i = 0; i < ms.size(); ++i) {
        if (ms[i].dir == nativeDir) {
            ms.erase(ms.begin() + i);
            return true;
        }
    }
    return false;
}

std::string mountPoint(const std::string& nativeDir) {
    plat::Lock lock(mountMutex());
    const std::vector<Mount>& ms = mounts();
    for (size_t i = 0; i < ms.size(); ++i)
        if (ms[i].dir == nativeDir) return ms[i].point;
    return std::string();
}

// Logs file operations slow enough to cause a visible hitch if they happen
// on the game thread (the log names the file, so hitches can be traced).
struct SlowOpLog {
    const char* what;
    const std::string& path;
    double t0;
    SlowOpLog(const char* w, const std::string& p) : what(w), path(p), t0(plat::getTime()) {}
    ~SlowOpLog() {
        double ms = (plat::getTime() - t0) * 1000.0;
        if (ms >= 50.0) plat::log("[fs] %s %s took %.0f ms", what, path.c_str(), ms);
    }
};

bool read(const std::string& path, std::vector<u8>& out) {
    std::string p;
    if (!normalize(path, p) || p.empty()) return false;
    SlowOpLog slow("reading", p);
    if (plat::fileRead(savePath(p), out)) return true;
    if (plat::fileRead(sourcePath(p), out)) return true;
    std::vector<std::string> extra;
    mountedPaths(p, extra);
    for (size_t i = 0; i < extra.size(); ++i)
        if (plat::fileRead(extra[i], out)) return true;
    return false;
}

bool read(const std::string& path, std::string& out) {
    std::vector<u8> data;
    if (!read(path, data)) return false;
    out.assign(data.begin(), data.end());
    return true;
}

bool write(const std::string& path, const void* data, size_t size, bool append) {
    std::string p;
    if (!normalize(path, p) || p.empty()) return false;
    SlowOpLog slow("writing", p);
    plat::Lock lock(writeMutex());
    size_t slash = p.rfind('/');
    if (slash != std::string::npos) plat::dirCreate(savePath(p.substr(0, slash)));
    return plat::fileWrite(savePath(p), data, size, append);
}

bool remove(const std::string& path) {
    std::string p;
    if (!normalize(path, p) || p.empty()) return false;
    plat::Lock lock(writeMutex());
    return plat::fileRemove(savePath(p));
}

bool createDirectory(const std::string& path) {
    std::string p;
    if (!normalize(path, p)) return false;
    plat::Lock lock(writeMutex());
    return plat::dirCreate(savePath(p));
}

bool info(const std::string& path, plat::PathInfo& out) {
    std::string p;
    if (!normalize(path, p)) return false;
    if (p.empty()) {
        out.type = plat::PATH_DIR;
        out.size = 0;
        out.modtime = 0;
        return true;
    }
    if (plat::pathInfo(savePath(p), out)) return true;
    if (plat::pathInfo(sourcePath(p), out)) return true;
    std::vector<std::string> extra;
    mountedPaths(p, extra);
    for (size_t i = 0; i < extra.size(); ++i)
        if (plat::pathInfo(extra[i], out)) return true;
    // a mount point's parents are folders too
    plat::Lock lock(mountMutex());
    const std::vector<Mount>& ms = mounts();
    for (size_t i = 0; i < ms.size(); ++i) {
        const std::string& m = ms[i].point;
        if (m.size() > p.size() && m.compare(0, p.size(), p) == 0 && m[p.size()] == '/') {
            out.type = plat::PATH_DIR;
            out.size = 0;
            out.modtime = 0;
            return true;
        }
    }
    return false;
}

void list(const std::string& path, std::vector<std::string>& names) {
    std::string p;
    if (!normalize(path, p)) return;
    std::vector<std::string> a, b;
    plat::dirList(savePath(p), a);
    plat::dirList(sourcePath(p), b);
    std::vector<std::string> extra;
    mountedPaths(p, extra);
    for (size_t i = 0; i < extra.size(); ++i) plat::dirList(extra[i], b);
    {
        // a mount point shows up in its parent's listing
        plat::Lock lock(mountMutex());
        const std::vector<Mount>& ms = mounts();
        for (size_t i = 0; i < ms.size(); ++i) {
            const std::string& m = ms[i].point;
            std::string rest;
            if (p.empty()) rest = m;
            else if (m.size() > p.size() && m.compare(0, p.size(), p) == 0 && m[p.size()] == '/')
                rest = m.substr(p.size() + 1);
            if (!rest.empty()) b.push_back(rest.substr(0, rest.find('/')));
        }
    }
    names = a;
    for (size_t i = 0; i < b.size(); ++i)
        if (std::find(names.begin(), names.end(), b[i]) == names.end()) names.push_back(b[i]);
    // LÖVE (PhysFS) returns entries sorted; Balatro relies on a stable order.
    std::sort(names.begin(), names.end());
}

std::string saveDirectory() { return plat::saveRoot(); }
std::string sourceDirectory() { return plat::sourceRoot(); }

}  // namespace fs
}  // namespace rt
