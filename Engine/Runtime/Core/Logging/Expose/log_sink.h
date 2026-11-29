// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "log_level.h"

namespace AE::Debug {

/// A single formatted log record, passed to every ILogSink::Write() call.
/// `sourceFile` points at a string literal (always the __FILE__ expansion
/// at a AE_LOG-family call site) and is therefore valid for the lifetime
/// of the program without needing to be copied; `sourceLine` is 0 and
/// `sourceFile` is nullptr for messages that did not originate from a
/// source-location-aware macro.
/// Thread-safety: value type. Safe to copy/move freely; holds no shared
/// mutable state.
struct LogMessage {
    LogLevel level = LogLevel::Trace;
    std::string category;
    std::string message;
    const char* sourceFile = nullptr;
    int sourceLine = 0;
    std::chrono::system_clock::time_point timestamp{};
    std::thread::id threadId{};
};

/// ILogSink is the destination interface for formatted log records.
/// Logger fans every accepted message out to every registered sink.
/// Thread-safety: implementations must make Write()/Flush() safe to call
/// concurrently from multiple threads, since Logger may be logged to
/// from any thread.
class ILogSink {
public:
    virtual ~ILogSink() = default;

    /// Records one log message. Must not throw.
    virtual void Write(const LogMessage& message) = 0;

    /// Forces any buffered output to be written out immediately.
    virtual void Flush() = 0;
};

/// Writes log messages as human-readable lines to stdout
/// (Trace/Debug/Info) or stderr (Warning/Error/Fatal).
///
/// On Android there is no console to write to - a process's stdout does not reach logcat - so the
/// same lines are written through __android_log_write under the tag "AfterlightEngine" instead, with the
/// message level mapped to the matching logcat priority. That is the only place a device's engine
/// logs can be read, so it is not optional there: `adb logcat -s AfterlightEngine:V` is the whole diagnostic
/// surface of a phone build.
///
/// Thread-safety: thread-safe. Writes are serialized by an internal mutex
/// so concurrent log calls never interleave mid-line.
class ConsoleSink final : public ILogSink {
public:
    void Write(const LogMessage& message) override;
    void Flush() override;

private:
    std::mutex m_mutex;
};

/// Appends log messages as timestamped text lines to a file on disk.
/// Flushes immediately after any Fatal-level message so a crash never loses
/// the last recorded line; other levels rely on normal stream buffering
/// until an explicit Flush() call. If the file cannot be opened, the sink
/// remains functional but silently discards writes (queryable only via
/// AE_ASSERT firing in debug builds at construction time) — a deliberate,
/// documented trade-off for this increment rather than introducing an
/// exception-based failure path this early in the engine.
/// Thread-safety: thread-safe. Writes are serialized by an internal mutex.
class FileSink final : public ILogSink {
public:
    explicit FileSink(const std::filesystem::path& filePath);
    ~FileSink() override;

    FileSink(const FileSink&) = delete;
    FileSink& operator=(const FileSink&) = delete;

    void Write(const LogMessage& message) override;
    void Flush() override;

private:
    std::mutex m_mutex;
    std::ofstream m_file;
};

/// Captures log messages in memory instead of writing them anywhere
/// external. Exists for unit tests (assert against captured messages
/// instead of parsing stdout/files) and as the foundation for a future
/// in-editor console window that needs recent history in memory.
/// Thread-safety: thread-safe. Writes and reads are serialized by an
/// internal mutex; GetMessages() returns a snapshot copy so callers
/// never observe the message list being mutated concurrently.
class MemorySink final : public ILogSink {
public:
    void Write(const LogMessage& message) override;
    void Flush() override;

    /// Returns a copy of every message captured so far, in write order.
    [[nodiscard]] std::vector<LogMessage> GetMessages() const;

    /// Removes all captured messages.
    void Clear();

private:
    mutable std::mutex m_mutex;
    std::vector<LogMessage> m_messages;
};

} // namespace AE::Debug
