// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "rect.h"

#include <cmath>
#include <string>

namespace AE::Math {

bool IsFinite(const Rect& value) noexcept {
    return IsFinite(value.position) && IsFinite(value.size);
}

std::string ToString(const Rect& rect) {
    return "(" + ToString(rect.position) + ", " + ToString(rect.size) + ")";
}

} // namespace AE::Math
