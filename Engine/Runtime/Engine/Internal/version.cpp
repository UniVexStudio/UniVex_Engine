//                                      AE
//                                AfterlightEngine
//
// AfterlightEngine (AE) — Proprietary Game Engine
// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// Unauthorized copying, modification, distribution, or use of this code
// in whole or in part is strictly prohibited without express written
// permission from Westward Studio.
// Violators will be prosecuted to the fullest extent of the law.


#include "engine_version.h"

namespace AE::Core {

std::string Version::ToString() const {
    return std::to_string(major) + '.' + std::to_string(minor) + '.' + std::to_string(patch) +
           "+build." + std::to_string(build);
}

} // namespace AE::Core
