#pragma once

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>

#include "turismo/types.h"

namespace turismo::test {

inline std::string findRetailDiscPath() {
    const char* envPath = std::getenv("TURISMO_DISC_BIN");
    if (envPath && std::filesystem::exists(envPath)) {
        return envPath;
    }
    const char* kCandidates[] = {
        "/mnt/c/Users/flowp/gan turismo/Gran Turismo (USA) (Rev 1)/Gran Turismo (USA) (Rev 1)/Gran Turismo (USA) (Rev 1).bin",
        "C:/Users/flowp/gan turismo/Gran Turismo (USA) (Rev 1)/Gran Turismo (USA) (Rev 1)/Gran Turismo (USA) (Rev 1).bin",
    };
    for (const char* path : kCandidates) {
        if (std::filesystem::exists(path)) {
            return path;
        }
    }
    return {};
}

inline bool isFiniteVec3(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool isFiniteQuat(const Quat& q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

inline bool isFinitePose(const Pose& p) {
    return isFiniteVec3(p.position) && isFiniteQuat(p.orientation);
}

inline int& failureCount() {
    static int count = 0;
    return count;
}

#define TVR_CHECK(cond)                                                              \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" #cond ")\n"; \
            ++::turismo::test::failureCount();                                       \
        }                                                                            \
    } while (false)

#define TVR_CHECK_MSG(cond, msg)                                                     \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" #cond "): " \
                      << (msg) << "\n";                                              \
            ++::turismo::test::failureCount();                                       \
        }                                                                            \
    } while (false)

#define TVR_REQUIRE(cond)                                                            \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::cerr << "[FATAL] " << __FILE__ << ":" << __LINE__ << " (" #cond ")\n"; \
            std::exit(1);                                                            \
        }                                                                            \
    } while (false)

}  // namespace turismo::test
