// SPDX-License-Identifier: GPL-3.0-or-later
// On-disk cache of compiled GLSL program binaries (GL_ARB_get_program_binary).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lterm {

// Directory: $XDG_CACHE_HOME/lunduke-term/shaders or ~/.cache/lunduke-term/shaders.
std::string shaderCacheDir();
// Keyed by shader source hash + GL renderer / driver version.
std::string shaderCacheKey(const std::string& vertexSrc, const std::string& fragmentSrc, const std::string& renderer,
                           const std::string& version);
std::string shaderCachePath(const std::string& key);

bool shaderCacheLoad(const std::string& key, unsigned& format, std::vector<uint8_t>& binary);
bool shaderCacheSave(const std::string& key, unsigned format, const uint8_t* data, size_t n);
void shaderCacheInvalidate(const std::string& key);

// Test helpers: override the cache directory (empty restores the default).
void shaderCacheSetDirForTest(const std::string& dir);

}  // namespace lterm
