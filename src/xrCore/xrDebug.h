#pragma once
#include "xrCore/xr_types.h"
#include "xrCommon/xr_string.h"
#include "xrCommon/xr_vector.h"
#include "Threading/Lock.hpp"

#include <string>
#if defined(XR_PLATFORM_LINUX) || defined(XR_PLATFORM_BSD) || defined(XR_PLATFORM_APPLE)
#include <cstdio>
#endif

struct SDL_Window;

enum class AssertionResult : int
{
    undefined = -1,
    ignore,
    tryAgain,
    abort,
    ok
};

class ErrorLocation
{
public:
    const char* File = nullptr;
    int Line = -1;
    const char* Function = nullptr;

    ErrorLocation(const char* file, int line, const char* function)
    {
        File = file;
        Line = line;
        Function = function;
    }

    ErrorLocation(const ErrorLocation& rhs) : ErrorLocation(rhs.File, rhs.Line, rhs.Function) { }

    ErrorLocation& operator=(const ErrorLocation& rhs)
    {
        File = rhs.File;
        Line = rhs.Line;
        Function = rhs.Function;
        return *this;
    }
};

class XR_NOVTABLE IWindowHandler
{
public:
    virtual ~IWindowHandler() = 0;
    virtual void* GetApplicationWindowHandle() const = 0;
    virtual SDL_Window* GetApplicationWindow() = 0;
    virtual void OnErrorDialog(bool beforeDialog) = 0;
    virtual void OnFatalError() = 0;
};

inline IWindowHandler::~IWindowHandler() = default;

class XR_NOVTABLE IUserConfigHandler
{
public:
    virtual ~IUserConfigHandler() = 0;
    virtual pcstr GetUserConfigFileName() = 0;
};

inline IUserConfigHandler::~IUserConfigHandler() = default;

class XRCORE_API xrDebug
{
public:
    using OutOfMemoryCallbackFunc = void(*)();
    using UnhandledExceptionFilter = LONG(WINAPI*)(EXCEPTION_POINTERS* exPtrs);
    /** Appends the current Lua call stack. Registered by CScriptEngine, used when a crash is logged. */
    using LuaStackProviderFunc = void(*)(xr_string& out);

private:
    static IWindowHandler* windowHandler;
    static IUserConfigHandler* userConfigHandler;
    static UnhandledExceptionFilter PrevFilter;
    static OutOfMemoryCallbackFunc OutOfMemoryCallback;
    static LuaStackProviderFunc LuaStackProvider;
    static string_path BugReportFile;
    static bool ErrorAfterDialog;
    static bool ShowErrorMessage;

public:
    xrDebug() = delete;
    static void Initialize(pcstr commandLine);
    /** When USE_SENTRY: call after the render device exists (e.g. CRenderDevice::Create). If commandLine is null, uses the string passed to Initialize(). */
    static void InitializeSentry(pcstr commandLine = nullptr);
    static void Finalize();
    static void OnThreadSpawn();
    static void OnThreadExit();
    static void OnFilesystemInitialized();

    static bool DebuggerIsPresent();
    static bool ProcessingFailure() { return failLock.IsLocked(); }

    static IWindowHandler* GetWindowHandler() { return windowHandler; }
    /** Call on the thread that owns the window: Fail changes the window only from that thread. */
    static void SetWindowHandler(IWindowHandler* handler);
    static IUserConfigHandler* GetUserConfigHandler() { return userConfigHandler; }
    static void SetUserConfigHandler(IUserConfigHandler* handler) { userConfigHandler = handler; }
    static OutOfMemoryCallbackFunc GetOutOfMemoryCallback() { return OutOfMemoryCallback; }
    static void SetOutOfMemoryCallback(OutOfMemoryCallbackFunc cb) { OutOfMemoryCallback = cb; }
    static LuaStackProviderFunc GetLuaStackProvider() { return LuaStackProvider; }
    static void SetLuaStackProvider(LuaStackProviderFunc fn) { LuaStackProvider = fn; }
    static bool WouldShowErrorMessage() { return ShowErrorMessage; }
    static pcstr ErrorToString(long code);
    static void SetBugReportFile(const char* fileName);
    static void GatherInfo(char* assertionInfo, size_t bufferSize, const ErrorLocation& loc, const char* expr,
                           const char* desc, const char* arg1 = nullptr, const char* arg2 = nullptr);
    static void Fatal(const ErrorLocation& loc, const char* format, ...);
    static AssertionResult Fail(bool& ignoreAlways, const ErrorLocation& loc, const char* expr, long hresult,
                     const char* arg1 = nullptr, const char* arg2 = nullptr);
    static AssertionResult Fail(bool& ignoreAlways, const ErrorLocation& loc, const char* expr,
                     const char* desc = "assertion failed", const char* arg1 = nullptr, const char* arg2 = nullptr);
    static AssertionResult Fail(bool& ignoreAlways, const ErrorLocation& loc, const char* expr, const std::string& desc,
                     const char* arg1 = nullptr, const char* arg2 = nullptr);
    [[noreturn]]
    static void DoExit(const std::string& message);

    /**
     * GW: crash mark. MarkCrash is called by every path that takes the process down with an engine error (Fail with
     * Exit, DoExit, the unhandled exception filters, the Crashpad crash hook, xr_terminate): it writes a small file
     * $app_data_root$/crash.mark once per process, without allocations. OnFilesystemInitialized of the next run reads
     * and removes the file: PreviousSessionCrashTime is then the unix time of that crash, 0 if the previous run did
     * not end with an engine error (a clean exit, a kill from the task manager, a power loss) or the mark is absent.
     */
    static void MarkCrash();
    static u64 PreviousSessionCrashTime();

    static AssertionResult ShowMessage(pcstr title, pcstr message, bool simpleMode = true);

    static void LogStackTrace(const char* header);

    /**
     * Symbols of libraries loaded at run time from outside the game folder (native plugins run from a cache
     * copy): AddSymbolSearchPath puts the folder with their PDB into the dbghelp search path, so stack traces
     * name their functions. ForgetModuleSymbols takes an unloaded library out of dbghelp: a library loaded
     * again later (possibly at the same address) is then not named after the old PDB. No-ops off Windows.
     */
    static void AddSymbolSearchPath(pcstr dir);
    static void ForgetModuleSymbols(const void* moduleBase);

    /**
     * Names of code addresses for diagnostics (not for the crash path): one string per address, in order,
     * "xrGame.dll+0x0012AB34 Foo::Bar()+0x1C [file.cpp:42]" on Windows (dbghelp under its lock; the name and
     * the line only with a PDB), the symbol from dladdr elsewhere.
     */
    static xr_vector<xr_string> SymbolizeAddresses(const xr_vector<const void*>& addresses);

    /**
     * Writes a "! [crash] ..." block (exception code, faulting address, thread, loaded modules,
     * native call stack, Lua call stack) to the log and flushes it. Safe to call from an SEH filter.
     * Only the first call per process produces output: the filter chain would otherwise log twice.
     * Pass exPtrs from the filter; reason describes crashes that carry no exception record.
     * oneShot = false is for handlers that may fire on an exception the process survives: the block
     * is written, but the one-per-process budget is released again for the real crash later on.
     */
    static void LogCrashInfo(EXCEPTION_POINTERS* exPtrs, pcstr reason = nullptr, bool oneShot = true);

    /**
     * LogCrashInfo wrapped in its own SEH frame. Logging allocates and calls back into the engine,
     * so a crash that came from the allocator can fault again here; without this the whole handler
     * (minidump, error dialog, previous filter) would be lost. Use this from exception filters.
     */
    static void LogCrashInfoGuarded(EXCEPTION_POINTERS* exPtrs, pcstr reason = nullptr, bool oneShot = true);

private:
    static Lock failLock;

    static void FormatLastError(char* buffer, const size_t& bufferSize);
    static void SetupExceptionHandler();
    static LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* exPtrs);
    static void WINAPI PreErrorHandler(INT_PTR);
};

// forward declaration
// Definition is in xrCore/_std_extensions.h
inline int __cdecl xr_sprintf(pstr destination, size_t const buffer_size, pcstr format_string, ...);

// for debug purposes only
template<typename... Args>
std::string make_string(cpcstr format, Args... args)
{
    string4096 log;
    xr_sprintf(log, std::size(log), format, std::forward<Args>(args)...);
    return log;
}

#include "xrDebug_macros.h"
