// Copyright BattleDash. All Rights Reserved.

#pragma once

#include <Base/Platform.h>

#include <cassert>
#include <iostream>
#include <share.h>
#include <sstream>
#include <stdio.h>
#include <string>

namespace Kyber
{
enum class LogLevel
{
    DebugPlusPlus,
    Debug,
    Info,
    Warning,
    Error,
    Fatal,

    Current = Debug
};

// We need this because we can't use X Macros for LogLevel (#level), or else the output will be "LogLevel::Info",
// instead of just "Info". If you have a better solution, feel free to make a PR or an issue.
// clang-format off
#define KYBER_LOG_LEVEL_TO_STRING(level)                                                                                                   \
    ((level == Kyber::LogLevel::Debug || level == Kyber::LogLevel::DebugPlusPlus) ? "Debug" :                                              \
    (level == Kyber::LogLevel::Info ? "Info" :                                                                                             \
    (level == Kyber::LogLevel::Warning ? "Warning" :                                                                                       \
    (level == Kyber::LogLevel::Error ? "Error" :                                                                                           \
    (level == Kyber::LogLevel::Fatal ? "Fatal" : "Unknown")))))

#define KYBER_LOG_LEVEL_COLOR(level)                                                                                                       \
    ((level == Kyber::LogLevel::Debug || level == Kyber::LogLevel::DebugPlusPlus) ? "\x1B[36m" :                                           \
    (level == Kyber::LogLevel::Info ? "" :                                                                                                 \
    (level == Kyber::LogLevel::Warning ? "\x1B[33m" :                                                                                      \
    (level == Kyber::LogLevel::Error ? "\x1B[31m" :                                                                                        \
    (level == Kyber::LogLevel::Fatal ? "\x1B[31m" : "")))))
// clang-format on

#define SHOULD_LOG(level) (level >= Kyber::LogLevel::Current)

// LOCAL PATCH (test rig): also tee every log line to %TEMP%\auric_<pid>.log so the
// trace survives even when the console window dies with the process.
// One private file per process (fresh on each load).
// - _fsopen(_SH_DENYWR), NOT fopen_s: fopen_s opens files non-sharable, which made the log
//   unreadable to every other process while the game ran (the "lock mystery").
// - plain `inline`, NOT `static inline`: static gave each .cpp its own FILE*, so every TU but
//   the first failed to open the file and its log lines were silently lost.
// - the lambda-initialised static is thread-safe (C++11 magic statics).
extern "C" unsigned long GetCurrentProcessId(void);
inline void LocalFileTee(const char* line)
{
    static FILE* f = [] {
        const char* temp = getenv("TEMP");
        if (!temp || !*temp)
        {
            temp = getenv("TMP");
        }
        char path[640] = {};
        sprintf_s(path, sizeof(path), "%s\\auric_%lu.log", (temp && *temp) ? temp : ".",
                  GetCurrentProcessId());
        return _fsopen(path, "w", _SH_DENYWR);
    }();
    if (f)
    {
        fputs(line, f);
        fflush(f);
    }
}

// We could one-line this, but operator<< here returns an ostream, which doesn't have a str() method, and gcc doesn't
// like that.
#define STREAM_MESSAGE(message)                                                                                                            \
    std::stringstream ss;                                                                                                                  \
    ss << message << std::endl;                                                                                                            \
    std::cout << ss.str();                                                                                                                 \
    ::Kyber::LocalFileTee(ss.str().c_str());

#define KYBER_LOG_INTERNAL_DEBUG(level, message)                                                                                           \
    if (Kyber::BuildChannel::Current == Kyber::BuildChannel::Debug)                                                                        \
    {                                                                                                                                      \
        STREAM_MESSAGE(KYBER_LOG_LEVEL_COLOR(level) << "[Kyber-" << KYBER_BUILD_CHANNEL_NAME << "] [" << KYBER_LOG_LEVEL_TO_STRING(level)  \
                                                    << "] [" << __FILE__ << ":" << __LINE__ << "] " << message << "\x1B[0m");              \
    }                                                                                                                                      \
    else                                                                                                                                   \
    {                                                                                                                                      \
        STREAM_MESSAGE(KYBER_LOG_LEVEL_COLOR(level) << "[Kyber-" << KYBER_BUILD_CHANNEL_NAME << "] [" << KYBER_LOG_LEVEL_TO_STRING(level)  \
                                                    << "] [" << __FUNCTION__ << "] " << message << "\x1B[0m");                             \
    }

#define KYBER_LOG_INTERNAL(level, message)                                                                                                 \
    STREAM_MESSAGE(KYBER_LOG_LEVEL_COLOR(level)                                                                                            \
                   << "[Kyber-" << KYBER_BUILD_CHANNEL_NAME << "] [" << KYBER_LOG_LEVEL_TO_STRING(level) << "] " << message << "\x1B[0m");

#ifndef KYBER_FORCE_DEBUG_LOGS
    #define KYBER_FORCE_DEBUG_LOGS 0
#endif

#define KYBER_LOG(level, message)                                                                                                          \
    if (SHOULD_LOG(level))                                                                                                                 \
    {                                                                                                                                      \
        if (level == Kyber::LogLevel::Debug || KYBER_FORCE_DEBUG_LOGS)                                                                     \
        {                                                                                                                                  \
            KYBER_LOG_INTERNAL_DEBUG(level, message);                                                                                      \
        }                                                                                                                                  \
        else                                                                                                                               \
        {                                                                                                                                  \
            KYBER_LOG_INTERNAL(level, message);                                                                                            \
        }                                                                                                                                  \
    }

// Assertions
#define KYBER_ASSERT_DESC(condition, message)                                                                                              \
    if (!(condition))                                                                                                                      \
    {                                                                                                                                      \
        KYBER_LOG(Kyber::LogLevel::Fatal, message);                                                                                        \
        assert(condition);                                                                                                                 \
    }

#define KYBER_ASSERT(condition) KYBER_ASSERT_DESC(condition, "Assertion failed: " #condition)
} // namespace Kyber