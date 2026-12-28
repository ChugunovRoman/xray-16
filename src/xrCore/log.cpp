#include "stdafx.h"
#pragma hdrstop

#include <time.h>
#include "resource.h"
#include "log.h"
#include "xrCore/Threading/Lock.hpp"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "xrCore/Profiling/StartupMarks.hpp"

#if defined(XR_PLATFORM_WINDOWS)
#   include "xrCore/Text/Utf8Utils.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace
{
// One log file keeps the last few runs, separated by these markers. A run without the "finished"
// marker ended in a crash or a kill, which is visible at a glance when reading a player's log.
constexpr pcstr kSessionStartMarker = "========== Game started: ";
constexpr pcstr kSessionEndMarker = "========== Game finished: ";
constexpr pcstr kSessionMarkerTail = " ==========";

constexpr u32 kDefaultLogHistory = 5;
constexpr u32 kMaxLogHistory = 50;
// Cap carried-over history to 8 MiB (newest tail) so startup never allocates, reads, or rewrites
// huge legacy/verbose logs (e.g. 100+ MB on a drive with limited free space).
constexpr size_t kMaxLogHistoryBytes = 8 * 1024 * 1024;
// Bound in-memory LogFile (used only for the in-game console; disk logging writes directly to
// LogWriter). Trim in batches so AddOne() stays amortized O(1) while keeping console RAM < ~1 MB.
constexpr size_t kLogFileMaxLines = 8192;
constexpr size_t kLogFileTrimTarget = 4096;

void FormatLogTimestamp(pstr buffer, size_t bufferSize)
{
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto time = system_clock::to_time_t(now);

    // localtime returns null for an out-of-range time_t or broken TZ settings; strftime would
    // then dereference it. The marker is still written, just without a usable timestamp.
    const std::tm* local = std::localtime(&time);
    if (!local || !std::strftime(buffer, bufferSize, "%Y-%m-%d %H:%M:%S", local))
        xr_strcpy(buffer, bufferSize, "unknown");
}

u32 ParseLogHistoryParam()
{
    constexpr pcstr key = "-log_history";
    cpcstr param = strstr(Core.Params, key);
    if (!param)
        return kDefaultLogHistory;

    pcstr value_text = param + xr_strlen(key);
    // Guard against another switch that merely starts the same way.
    if (*value_text && *value_text != ' ' && *value_text != '\t')
        return kDefaultLogHistory;

    while (*value_text == ' ' || *value_text == '\t')
        ++value_text;

    // No number after the key (typo, or the key ends the command line): the user asked for history,
    // so fall back to the default instead of silently disabling it.
    if (*value_text < '0' || *value_text > '9')
        return kDefaultLogHistory;

    const int value = std::atoi(value_text);
    if (value <= 0)
        return 1; // an explicit 0: keep just the current run, as it used to be
    return std::min<u32>(static_cast<u32>(value), kMaxLogHistory);
}

// Not w_printf: IWriter::VPrintf truncates everything past 1023 bytes, and stack trace frames
// or long resource paths go over that.
void WriteLogLine(IWriter* writer, pcstr line)
{
    writer->w(line, xr_strlen(line));
    writer->w("\r\n", 2);
}

// Previous sessions, kept as one raw block so the whole carry-over costs a single allocation.
// The caller writes `text` to the fresh log and releases `block`.
struct LogHistory
{
    void* block{};      // allocation to release, null when there is nothing to carry over
    pcstr text{};       // points inside block
    size_t size{};
    bool needsHeader{}; // previous log predates session markers, so it gets a synthetic one
};

// True when the marker starts a line, which is the only place a real session header can be.
// A script is free to log a line that merely contains the marker text.
bool IsSessionStartAt(pcstr data, size_t size, size_t pos, size_t markerLength)
{
    if (pos + markerLength > size)
        return false;
    if (pos != 0 && data[pos - 1] != '\n')
        return false;
    return std::memcmp(data + pos, kSessionStartMarker, markerLength) == 0;
}

// Reads back the last `keep` sessions of the previous log. CFileWriter can only truncate, so the
// history is carried over by writing it into the fresh file before the new session starts.
void ReadPreviousSessions(pcstr path, u32 keep, LogHistory& out)
{
    out = {};
    if (!keep)
        return;

    // FS paths carry backslashes on every platform, so the separators have to be converted like
    // CFileWriter does before opening. Without this the file is never found on POSIX and the
    // history silently resets on every run. On Windows the conversion is a no-op.
    string_path openPath;
    xr_strcpy(openPath, sizeof(openPath), path);
    convert_path_separators(openPath);

#if defined(XR_PLATFORM_WINDOWS)
    FILE* file = _wfopen(XRay::Utf8::ToWide(openPath).c_str(), L"rb");
#else
    FILE* file = fopen(openPath, "rb");
#endif
    if (!file)
    {
        // First run, a new logs folder, or a path we cannot open. Diagnosing "my history is gone"
        // without this line means guessing, so every branch that drops history says why.
        Msg("~ [log] history: no previous log to carry over [%s]", openPath);
        return;
    }

    // 64-bit offsets: seek directly to the capped tail when the previous log exceeds kMaxLogHistoryBytes.
#if defined(XR_PLATFORM_WINDOWS)
    _fseeki64(file, 0, SEEK_END);
    const s64 size = _ftelli64(file);
#else
    fseeko(file, 0, SEEK_END);
    const s64 size = static_cast<s64>(ftello(file));
#endif

    if (size <= 0)
    {
        std::fclose(file);
        if (size < 0)
            Msg("~ [log] history: cannot measure previous log [%s]", openPath);
        return; // an empty previous log is normal and needs no message
    }

    const bool capped = size > static_cast<s64>(kMaxLogHistoryBytes);
    const size_t byteCount = capped ? kMaxLogHistoryBytes : static_cast<size_t>(size);
    const s64 readOffset = capped ? (size - static_cast<s64>(byteCount)) : 0;

#if defined(XR_PLATFORM_WINDOWS)
    const int seekRes = _fseeki64(file, readOffset, SEEK_SET);
#else
    const int seekRes = fseeko(file, static_cast<off_t>(readOffset), SEEK_SET);
#endif
    if (seekRes != 0)
    {
        std::fclose(file);
        Msg("~ [log] history: cannot seek previous log [%s]", openPath);
        return;
    }

    // Deliberately not xr_string: the engine allocator returns null instead of throwing, and
    // std::basic_string does not check that, so a failed allocation would be a null write inside
    // CreateLog. A raw nothrow block is checked here and costs exactly one allocation.
    void* block = Memory.mem_alloc(byteCount, std::nothrow);
    if (!block)
    {
        std::fclose(file);
        Msg("~ [log] history: not enough memory for the previous log of %zu bytes", byteCount);
        return;
    }

    const size_t read = std::fread(block, 1, byteCount, file);
    std::fclose(file);

    if (!read)
    {
        Memory.mem_free(block);
        return;
    }

    pcstr data = static_cast<pcstr>(block);
    const size_t markerLength = xr_strlen(kSessionStartMarker);

    // Offset of the oldest session to keep. Scanning backwards stops as soon as enough are found,
    // so a long history is not walked in full. When reading a capped tail (readOffset > 0), skip
    // index 0 because we do not know whether the preceding byte in the file was '\n'.
    const size_t minScanIdx = capped ? 1 : 0;
    size_t offset = 0;
    bool found = false;
    u32 seen = 0;
    for (size_t i = read; i-- > minScanIdx;)
    {
        if (!IsSessionStartAt(data, read, i, markerLength))
            continue;

        offset = i;
        found = true;
        if (++seen == keep)
            break;
    }

    if (!found && capped)
    {
        // Even the single newest session exceeded kMaxLogHistoryBytes: align the kept tail to the
        // first complete line boundary so we never start mid-line.
        const void* nl = std::memchr(data, '\n', read);
        if (!nl)
        {
            Memory.mem_free(block);
            Msg("~ [log] history: previous log (%lld bytes) exceeds %zu-byte cap with no newline in tail; dropping",
                static_cast<long long>(size), kMaxLogHistoryBytes);
            return;
        }
        offset = static_cast<size_t>(static_cast<pcstr>(nl) - data) + 1;
        if (offset >= read)
        {
            Memory.mem_free(block);
            return;
        }
    }

    out.block = block;
    out.text = data + offset;
    out.size = read - offset;
    out.needsHeader = !found;

    if (found)
        Msg("~ [log] history: carrying over %u previous session(s), %zu bytes%s", seen, out.size,
            capped ? " (capped to 8 MiB tail)" : "");
    else if (capped)
        Msg("~ [log] history: previous log (%lld bytes) exceeds %zu-byte cap, carrying over newest %zu bytes",
            static_cast<long long>(size), kMaxLogHistoryBytes, out.size);
    else
        Msg("~ [log] history: previous log has no session markers, carrying it over as one session, %zu bytes",
            out.size);
}

} // namespace

bool LogExecCB = true;
string_path log_file_name{};
bool no_log = true;
#ifdef CONFIG_PROFILE_LOCKS
Lock logCS(MUTEX_PROFILE_ID(log));
#else // CONFIG_PROFILE_LOCKS
Lock logCS;
#endif // CONFIG_PROFILE_LOCKS
xr_vector<xr_string> LogFile;
LogCallback LogCB = nullptr;

bool ForceFlushLog = false;
IWriter* LogWriter = nullptr;
// Set once CreateLog() finishes handing initial buffered lines over to LogWriter (or in -nolog mode).
// Protected by logCS; before this point LogFile holds pre-CreateLog lines waiting to be flushed to disk.
static bool LogCreated = false;
// 50z1: -log_time - every line of the log file starts with the seconds since the process started ("[+12.345] ").
// Only the file: the console and the log callbacks get the lines as they are. Set under logCS with LogWriter.
static bool LogTimePrefix = false;
// P19b: Tracy zones of AddOne only between CreateLog and CloseLog - a log line written during static initialization or
// destruction must not touch the profiler.
std::atomic<bool> s_log_tracy_zones{false};

void FlushLog()
{
    if (no_log)
        return;

    ScopeLock scope{ &logCS };
    if (LogWriter)
        LogWriter->flush();
}

void ClearLog()
{
    ScopeLock scope{ &logCS };
    LogFile.clear();
}

void LockLog() { logCS.Enter(); }
void UnlockLog() { logCS.Leave(); }

void AddOne(pcstr split)
{
    // P19b (plans/optimization_mt/14-spike-instrumentation.md): every log line - log/lines, log/add (with the logCS wait)
    // and a Tracy zone. OutputDebugString below: with a debugger attached each line is a debug event that suspends all
    // threads of the process (log/debugger_attached = 1), the threads that do not log are stopped too.
    [[maybe_unused]] const bool tracy_zones = s_log_tracy_zones.load(std::memory_order_relaxed);
    ZoneNamedN(log_add_zone, "Log::AddOne", tracy_zones);
    PERF_SCOPE(log_add);
    // 26-framemove-game-next.md, M13: the same time by the thread that logs
    PERF_SCOPE_BY_THREAD(log_add_main, log_add_game, log_add_worker);
    PERF_INC(log_lines);
#if defined(XR_PLATFORM_WINDOWS) && XR_PERF_METRICS
    if (xray::perf::g_perf_metrics_active)
        xray::perf::SetGauge(xray::perf::Metric::log_debugger, IsDebuggerPresent() ? 1 : 0);
#endif
    ScopeLock scope{ &logCS };

    {
        ZoneNamedN(log_ods_zone, "Log::OutputDebugString", tracy_zones);
#if defined(XR_PLATFORM_WINDOWS)
        if (IsDebuggerPresent())
        {
            OutputDebugString(split);
            OutputDebugString("\n");
        }
#else
        OutputDebugString(split);
        OutputDebugString("\n");
#endif
    }

    LogFile.push_back(split);
    if (LogCreated && LogFile.size() > kLogFileMaxLines)
    {
        const size_t drop = LogFile.size() - kLogFileTrimTarget;
        LogFile.erase(LogFile.begin(), LogFile.begin() + drop);
    }

    // exec CallBack
    if (LogExecCB && LogCB)
        LogCB(split);

    if (LogWriter)
    {
        if (LogTimePrefix)
        {
            char prefix[32];
            const int length = std::snprintf(prefix, sizeof(prefix), "[+%.3f] ", xray::StartupElapsedMs() / 1000.0);
            if (length > 0)
                LogWriter->w(prefix, std::min<size_t>(size_t(length), sizeof(prefix) - 1));
        }
        WriteLogLine(LogWriter, split);

        if (ForceFlushLog)
            FlushLog();
    }
}

void Log(pcstr s)
{
    int i, j;

    const u32 length = xr_strlen(s);
    pstr split = static_cast<pstr>(xr_alloca((length + 1) * sizeof(char)));
    for (i = 0, j = 0; s[i] != 0; i++)
    {
        if (s[i] == '\n')
        {
            split[j] = 0; // end of line
            if (split[0] == 0)
            {
                split[0] = ' ';
                split[1] = 0;
            }
            AddOne(split);
            j = 0;
        }
        else
        {
            split[j++] = s[i];
        }
    }
    split[j] = 0;
    AddOne(split);
}

void __cdecl Msg(pcstr format, ...)
{
    va_list mark;
    string2048 buf;
    va_start(mark, format);
    const int sz = std::vsnprintf(buf, sizeof(buf) - 1, format, mark);
    buf[sizeof(buf) - 1] = 0;
    va_end(mark);
    if (sz)
        Log(buf);
}

void Log(pcstr msg, pcstr dop)
{
    if (!dop)
    {
        Log(msg);
        return;
    }

    const u32 buffer_size = (xr_strlen(msg) + 1 + xr_strlen(dop) + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));
    strconcat(buffer_size, buf, msg, " ", dop);
    Log(buf);
}

void Log(pcstr msg, int dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 1 + 11 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %i", msg, dop);
    Log(buf);
}

void Log(pcstr msg, unsigned int dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 1 + 10 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %u", msg, dop);
    Log(buf);
}

void Log(pcstr msg, long dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 1 + 64 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %li", msg, dop);
    Log(buf);
}

void Log(pcstr msg, unsigned long dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 1 + 64 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %lu", msg, dop);
    Log(buf);
}

void Log(pcstr msg, long long dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 1 + 64 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %lli", msg, dop);
    Log(buf);
}

void Log(pcstr msg, unsigned long long dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 1 + 64 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %llu", msg, dop);
    Log(buf);
}

void Log(pcstr msg, float dop)
{
    // actually, float string representation should be no more, than 40 characters,
    // but we will count with slight overhead
    const u32 buffer_size = (xr_strlen(msg) + 1 + 64 + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s %f", msg, dop);
    Log(buf);
}

void Log(pcstr msg, const Fvector& dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 2 + 3 * (64 + 1) + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s (%f,%f,%f)", msg, VPUSH(dop));
    Log(buf);
}

void Log(pcstr msg, const Fmatrix& dop)
{
    const u32 buffer_size = (xr_strlen(msg) + 2 + 4 * (4 * (64 + 1) + 1) + 1) * sizeof(char);
    pstr buf = static_cast<pstr>(xr_alloca(buffer_size));

    xr_sprintf(buf, buffer_size, "%s:\n%f,%f,%f,%f\n%f,%f,%f,%f\n%f,%f,%f,%f\n%f,%f,%f,%f\n", msg, dop.i.x, dop.i.y,
        dop.i.z, dop._14_, dop.j.x, dop.j.y, dop.j.z, dop._24_, dop.k.x, dop.k.y, dop.k.z, dop._34_, dop.c.x, dop.c.y,
        dop.c.z, dop._44_);
    Log(buf);
}

void LogWinErr(pcstr msg, long err_code) { Msg("%s: %s", msg, xrDebug::ErrorToString(err_code)); }
LogCallback SetLogCB(const LogCallback& cb)
{
    ScopeLock scope{ &logCS };
    const LogCallback result = LogCB;
    LogCB = cb;
    return (result);
}

pcstr log_name() { return (log_file_name); }

void CreateLog(bool nl)
{
    ZoneScoped;
    LogFile.reserve(1000);

    no_log = nl;

    const bool unique_logs = strstr(Core.Params, "-unique_logs");

    if (unique_logs)
    {
        string32 TimeBuf;
        using namespace std::chrono;
        const auto now = system_clock::now();
        const auto time = system_clock::to_time_t(now);
        std::strftime(TimeBuf, sizeof(TimeBuf), "%d-%m-%y_%H-%M-%S", std::localtime(&time));
        strconcat(log_file_name, Core.ApplicationName, "_", Core.UserName, "_", TimeBuf, ".log");
    }
    else
    {
        strconcat(log_file_name, Core.ApplicationName, "_", Core.UserName, ".log");
    }

    if (FS.path_exist("$logs$"))
        FS.update_path(log_file_name, "$logs$", log_file_name);

    if (no_log)
    {
        ScopeLock scope{ &logCS };
        LogCreated = true;
        return;
    }

    // With -unique_logs every run already has its own file, so there is nothing to carry over.
    LogHistory history;
    if (!unique_logs)
    {
        const u32 keep = ParseLogHistoryParam();
        if (keep > 1)
            ReadPreviousSessions(log_file_name, keep - 1, history);
    }

    if (const auto w = FS.w_open(log_file_name))
    {
        // Held across the whole handover: another thread logging while LogFile is being flushed
        // could reallocate the vector under the loop below, and anything appended after the loop
        // passed its index would be lost, because LogWriter is not published yet.
        ScopeLock scope{ &logCS };

        if (history.text && history.size)
        {
            if (history.needsHeader)
                w->w_printf("%s%s%s\r\n", kSessionStartMarker, "unknown", kSessionMarkerTail);

            w->w(history.text, history.size);

            if (history.text[history.size - 1] != '\n')
                w->w("\r\n", 2);
            w->w("\r\n", 2); // blank line between runs
        }

        string64 timestamp;
        FormatLogTimestamp(timestamp, sizeof(timestamp));
        w->w_printf("%s%s%s\r\n", kSessionStartMarker, timestamp, kSessionMarkerTail);

        for (u32 it = 0; it < LogFile.size(); it++)
        {
            cpcstr s = LogFile[it].c_str();
            WriteLogLine(w, s ? s : "");
        }
        w->flush();

        LogTimePrefix = nullptr != strstr(Core.Params, "-log_time"); // the lines above (before the log) have no time
        LogWriter = w;
        LogCreated = true;
        if (LogFile.size() > kLogFileMaxLines)
        {
            const size_t drop = LogFile.size() - kLogFileTrimTarget;
            LogFile.erase(LogFile.begin(), LogFile.begin() + drop);
        }
    }
    else
    {
        ScopeLock scope{ &logCS };
        LogCreated = true;
    }
    s_log_tracy_zones.store(true, std::memory_order_relaxed);

    if (history.block)
        Memory.mem_free(history.block);

    if (strstr(Core.Params, "-force_flushlog"))
        ForceFlushLog = true;
}

void CloseLog(void)
{
    ZoneScoped;
    s_log_tracy_zones.store(false, std::memory_order_relaxed);
    FlushLog();

    ScopeLock scope{ &logCS };
    if (LogWriter)
    {
        // Absence of this marker in the next run's log is what tells a crash from a clean exit.
        string64 timestamp;
        FormatLogTimestamp(timestamp, sizeof(timestamp));
        LogWriter->w_printf("%s%s%s\r\n", kSessionEndMarker, timestamp, kSessionMarkerTail);
        FS.w_close(LogWriter);
    }

    LogFile.clear();
    LogCreated = false;
}
