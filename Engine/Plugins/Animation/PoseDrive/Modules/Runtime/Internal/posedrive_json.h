// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

// Strict JSON readers shared by PoseDrive's data files (the config and the pose schema). Each reader returns an
// error naming the offending field, or nothing when the value was read. Unknown fields, wrong types and out-of-range
// numbers are errors; an absent optional field leaves the caller's default untouched.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace AE::PoseDrive::Json {

using Value = nlohmann::json;

enum class ErrorKind : std::uint8_t {
    Missing,
    WrongType,
    OutOfRange,
    Unknown,
};

struct Error final {
    ErrorKind kind = ErrorKind::WrongType;
    std::string field;
    std::string message;
};

/// No value means success.
using Status = std::optional<Error>;

[[nodiscard]] inline Status MakeError(ErrorKind kind, std::string field, std::string message) {
    return Error{kind, std::move(field), std::move(message)};
}

[[nodiscard]] inline std::string Join(const std::string_view path, const std::string_view key) {
    return path.empty() ? std::string(key) : std::string(path) + "." + std::string(key);
}

[[nodiscard]] inline Status RejectUnknownFields(const Value& object, const std::string_view path,
                                                  const std::initializer_list<std::string_view> allowed) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        const std::string_view key = it.key();
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            return MakeError(ErrorKind::Unknown, Join(path, key), "Unknown field \"" + std::string(key) + "\".");
        }
    }
    return std::nullopt;
}

/// The member `key` of `object`, or null when absent. An absent required member is the error.
[[nodiscard]] inline Status Find(const Value& object, const std::string_view path, const char* key, const bool required,
                                   const Value*& outValue) {
    outValue = nullptr;
    const auto found = object.find(key);
    if (found == object.end()) {
        return required ? MakeError(ErrorKind::Missing, Join(path, key), "Required field is missing.") : std::nullopt;
    }
    outValue = &*found;
    return std::nullopt;
}

[[nodiscard]] inline Status ReadUnsigned(const Value& object, const std::string_view path, const char* key,
                                           const bool required, std::uint64_t& out) {
    const Value* value = nullptr;
    if (Status status = Find(object, path, key, required, value); status) {
        return status;
    }
    if (value == nullptr) {
        return std::nullopt;
    }
    if (!value->is_number_unsigned()) {
        return MakeError(ErrorKind::WrongType, Join(path, key), "Expected a non-negative whole number.");
    }
    out = value->get<std::uint64_t>();
    return std::nullopt;
}

[[nodiscard]] inline Status ReadUnsigned32(const Value& object, const std::string_view path, const char* key,
                                             const bool required, std::uint32_t& out) {
    std::uint64_t wide = out;
    if (Status status = ReadUnsigned(object, path, key, required, wide); status) {
        return status;
    }
    if (wide > std::numeric_limits<std::uint32_t>::max()) {
        return MakeError(ErrorKind::OutOfRange, Join(path, key), "The value is too large.");
    }
    out = static_cast<std::uint32_t>(wide);
    return std::nullopt;
}

[[nodiscard]] inline Status ReadString(const Value& object, const std::string_view path, const char* key,
                                         const bool required, std::string& out) {
    const Value* value = nullptr;
    if (Status status = Find(object, path, key, required, value); status) {
        return status;
    }
    if (value == nullptr) {
        return std::nullopt;
    }
    if (!value->is_string()) {
        return MakeError(ErrorKind::WrongType, Join(path, key), "Expected a string.");
    }
    out = value->get<std::string>();
    return std::nullopt;
}

/// A finite number within `[lower, upper]` (or `(lower, upper]` when `lowerInclusive` is false).
[[nodiscard]] inline Status ReadNumber(const Value& object, const std::string_view path, const char* key,
                                         const bool required, const double lower, const bool lowerInclusive,
                                         const double upper, double& out) {
    const Value* value = nullptr;
    if (Status status = Find(object, path, key, required, value); status) {
        return status;
    }
    if (value == nullptr) {
        return std::nullopt;
    }
    if (!value->is_number()) {
        return MakeError(ErrorKind::WrongType, Join(path, key), "Expected a number.");
    }
    const double number = value->get<double>();
    const bool aboveLower = lowerInclusive ? number >= lower : number > lower;
    if (!std::isfinite(number) || !aboveLower || number > upper) {
        return MakeError(ErrorKind::OutOfRange, Join(path, key),
                         "Expected a number " + std::string(lowerInclusive ? "from " : "above ") + std::to_string(lower) +
                             " to " + std::to_string(upper) + ".");
    }
    out = number;
    return std::nullopt;
}

/// An optional member that must be an object; null when absent.
[[nodiscard]] inline Status ReadObject(const Value& object, const std::string_view path, const char* key,
                                         const Value*& outObject) {
    const Value* value = nullptr;
    if (Status status = Find(object, path, key, false, value); status) {
        return status;
    }
    if (value != nullptr && !value->is_object()) {
        return MakeError(ErrorKind::WrongType, Join(path, key), "Expected an object.");
    }
    outObject = value;
    return std::nullopt;
}

/// A member that must be an array; null when absent and not required.
[[nodiscard]] inline Status ReadArray(const Value& object, const std::string_view path, const char* key,
                                        const bool required, const Value*& outArray) {
    const Value* value = nullptr;
    if (Status status = Find(object, path, key, required, value); status) {
        return status;
    }
    if (value != nullptr && !value->is_array()) {
        return MakeError(ErrorKind::WrongType, Join(path, key), "Expected an array.");
    }
    outArray = value;
    return std::nullopt;
}

} // namespace AE::PoseDrive::Json
