// Copyright (c) 2026 UniVex Studios. All Rights Reserved.


#pragma once

#include <string_view>
#include <utility>

#include "log_format.h"
#include "log_level.h"
#include "logger.h"
#include "platform.h"

namespace AE::Debug::Detail {

/// Formats `formatString`/`args` and routes the result to the currently
/// active Logger (see Logger::GetActiveInstance()), tagged with the
/// given severity level and source location. Safely does nothing if no
/// logger is currently active (before engine Init() or after Shutdown()).
/// Not intended to be called directly — use the AE_LOG-family macros below.
/// Thread-safety: safe to call from any thread; delegates entirely to
/// Logger, which is itself thread-safe.
template <typename... TArgs>
AE_INLINE void LogToActiveInstance(
    LogLevel level,
    const char* sourceFile,
    int sourceLine,
#if AE_HAS_STD_FORMAT
    std::format_string<TArgs...> formatString,
#else
    fmt::format_string<TArgs...> formatString,
#endif
    TArgs&&... args) {
    Logger* const activeLogger = Logger::GetActiveInstance();
    if (activeLogger == nullptr) {
        return;
    }
    activeLogger->LogFormatted(level, std::string_view{}, sourceFile, sourceLine,
                                FormatLogMessage(formatString, std::forward<TArgs>(args)...));
}

} // namespace AE::Debug::Detail

/// Logs a formatted message at an explicit LogLevel. `fmt` is a
/// std::format/{fmt}-style format string (compile-time validated against
/// `...`); prefer the AE_TRACE/INFO/WARNING/ERROR/FATAL convenience macros
/// below unless the level is only known at runtime as a variable.
#define AE_LOG(level, fmt, ...) \
    ::AE::Debug::Detail::LogToActiveInstance((level), __FILE__, __LINE__, fmt __VA_OPT__(, ) __VA_ARGS__)

/// Compile-time log stripping.
///
/// In a shipping profile the statements below its runtime threshold are removed by the
/// PREPROCESSOR, not filtered by the logger. The difference is not cosmetic: a runtime filter still
/// puts the format string, its literal fragments and the call in the binary, so a shipping build
/// would carry every INFO message it is guaranteed never to print. Stripping here means the
/// compiler never sees those calls at all.
///
/// The threshold is `AE_COMPILED_LOG_LEVEL`, which the build profile sets from its own runtime
/// default - so nothing that would have been printed disappears, and a build variant cannot
/// disagree with itself about what it emits (build_variant_uve.h turns that into a compile error).
/// Every profile except shipping sets 0, which compiles the macros back to the plain logging
/// call and leaves behaviour exactly as it was.
///
/// A stripped call does not evaluate its arguments. That is the point, but it also means a value
/// computed ONLY for a log line becomes unused in shipping; mark such values `[[maybe_unused]]`
/// rather than reintroducing the call.
#ifndef AE_COMPILED_LOG_LEVEL
#define AE_COMPILED_LOG_LEVEL 0
#endif

/// Logs a formatted message at LogLevel::Trace.
#if AE_COMPILED_LOG_LEVEL > 0
#define AE_TRACE(fmt, ...) ((void)0)
#else
#define AE_TRACE(fmt, ...) AE_LOG(::AE::Debug::LogLevel::Trace, fmt __VA_OPT__(, ) __VA_ARGS__)
#endif
/// Logs a formatted message at LogLevel::Info.
#if AE_COMPILED_LOG_LEVEL > 2
#define AE_INFO(fmt, ...) ((void)0)
#else
#define AE_INFO(fmt, ...) AE_LOG(::AE::Debug::LogLevel::Info, fmt __VA_OPT__(, ) __VA_ARGS__)
#endif
/// Logs a formatted message at LogLevel::Warning.
#if AE_COMPILED_LOG_LEVEL > 3
#define AE_WARNING(fmt, ...) ((void)0)
#else
#define AE_WARNING(fmt, ...) AE_LOG(::AE::Debug::LogLevel::Warning, fmt __VA_OPT__(, ) __VA_ARGS__)
#endif
/// Logs a formatted message at LogLevel::Error.
#if AE_COMPILED_LOG_LEVEL > 4
#define AE_ERROR(fmt, ...) ((void)0)
#else
#define AE_ERROR(fmt, ...) AE_LOG(::AE::Debug::LogLevel::Error, fmt __VA_OPT__(, ) __VA_ARGS__)
#endif
/// Logs a formatted message at LogLevel::Fatal. Fatal messages are
/// guaranteed to be flushed to every sink before LogFormatted() returns.
#define AE_FATAL(fmt, ...) AE_LOG(::AE::Debug::LogLevel::Fatal, fmt __VA_OPT__(, ) __VA_ARGS__)
