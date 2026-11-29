// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

// AE_HAS_STD_FORMAT is defined by cmake/AeFormatSupport.cmake based on a
// configure-time check of whether the active compiler/standard-library
// combination fully supports std::format. Every AE::Debug::FormatLogMessage
// call site is written against the same signature either way — nothing
// outside this header needs to know which backend is active.
#if !defined(AE_HAS_STD_FORMAT)
#error "AE_HAS_STD_FORMAT must be defined by the build system (see cmake/AeFormatSupport.cmake)"
#endif

#include <string>
#include <utility>

#if AE_HAS_STD_FORMAT
#include <format>
#else
#include <fmt/format.h>
#endif

namespace AE::Debug {

#if AE_HAS_STD_FORMAT

/// Formats `formatString` with `args` using std::format, with compile-time
/// argument/placeholder validation. Identical signature and behavior to the
/// {fmt}-backed overload compiled when AE_HAS_STD_FORMAT is 0.
template <typename... TArgs>
[[nodiscard]] std::string FormatLogMessage(std::format_string<TArgs...> formatString, TArgs&&... args) {
    return std::format(formatString, std::forward<TArgs>(args)...);
}

#else

/// Formats `formatString` with `args` using the {fmt} library (fetched
/// automatically because std::format was not available on this
/// compiler/standard-library combination), with compile-time
/// argument/placeholder validation. Identical signature and behavior to the
/// std::format-backed overload compiled when AE_HAS_STD_FORMAT is 1.
template <typename... TArgs>
[[nodiscard]] std::string FormatLogMessage(fmt::format_string<TArgs...> formatString, TArgs&&... args) {
    return fmt::format(formatString, std::forward<TArgs>(args)...);
}

#endif

} // namespace AE::Debug
