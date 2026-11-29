// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "sphere.h"

#include <string>

namespace AE::Math {

std::string ToString(const Sphere& sphere) {
    return "Sphere(center=" + ToString(sphere.center) +
           ", radius=" + std::to_string(sphere.radius) + ")";
}

} // namespace AE::Math
