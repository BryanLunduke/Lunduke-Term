// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_cache.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace lterm {
namespace {

std::string gDirOverride;

uint64_t fnv1a(const std::string& s, uint64_t h = 14695981039346656037ull) {
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

bool mkdirP(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        if (path[i] == '/' || i + 1 == path.size()) {
            if (cur.size() > 1 && cur.back() == '/') continue;
            if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    }
    return true;
}

}  // namespace

void shaderCacheSetDirForTest(const std::string& dir) { gDirOverride = dir; }

std::string shaderCacheDir() {
    if (!gDirOverride.empty()) return gDirOverride;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg)
        return std::string(xdg) + "/lunduke-term/shaders";
    if (const char* home = std::getenv("HOME"); home && *home) return std::string(home) + "/.cache/lunduke-term/shaders";
    return "/tmp/lunduke-term/shaders";
}

std::string shaderCacheKey(const std::string& vertexSrc, const std::string& fragmentSrc, const std::string& renderer,
                           const std::string& version) {
    const uint64_t h = fnv1a(version, fnv1a(renderer, fnv1a(fragmentSrc, fnv1a(vertexSrc))));
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string shaderCachePath(const std::string& key) { return shaderCacheDir() + "/" + key + ".bin"; }

bool shaderCacheLoad(const std::string& key, unsigned& format, std::vector<uint8_t>& binary) {
    std::ifstream f(shaderCachePath(key), std::ios::binary);
    if (!f) return false;
    char magic[8]{};
    f.read(magic, 8);
    if (!f || std::memcmp(magic, "LTSHADER", 8) != 0) return false;
    uint32_t fmt = 0, n = 0;
    f.read(reinterpret_cast<char*>(&fmt), 4);
    f.read(reinterpret_cast<char*>(&n), 4);
    if (!f || n == 0 || n > 16u * 1024u * 1024u) return false;
    binary.resize(n);
    f.read(reinterpret_cast<char*>(binary.data()), static_cast<std::streamsize>(n));
    if (!f) return false;
    format = fmt;
    return true;
}

bool shaderCacheSave(const std::string& key, unsigned format, const uint8_t* data, size_t n) {
    if (!data || n == 0) return false;
    if (!mkdirP(shaderCacheDir())) return false;
    const std::string path = shaderCachePath(key);
    const std::string tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write("LTSHADER", 8);
    const uint32_t fmt = format, len = static_cast<uint32_t>(n);
    f.write(reinterpret_cast<const char*>(&fmt), 4);
    f.write(reinterpret_cast<const char*>(&len), 4);
    f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
    f.close();
    if (!f) {
        ::unlink(tmp.c_str());
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

void shaderCacheInvalidate(const std::string& key) { ::unlink(shaderCachePath(key).c_str()); }

}  // namespace lterm
