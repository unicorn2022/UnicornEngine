#include "CoreMinimal.h"
#include "Logging/LogMacros.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

DEFINE_LOG_CATEGORY(LogCore);
DEFINE_LOG_CATEGORY(LogTemp);

namespace
{
    thread_local FString GCurrentThreadName = "UnknownThread";
    std::mutex GLogMutex;
    std::atomic<uint8> GMinVerbosity{ static_cast<uint8>(ELogVerbosity::Log) };

    const char* VerbosityToString(ELogVerbosity V)
    {
        switch (V)
        {
        case ELogVerbosity::Trace:   return "Trace";
        case ELogVerbosity::Verbose: return "Verbose";
        case ELogVerbosity::Log:     return "Log";
        case ELogVerbosity::Display: return "Display";
        case ELogVerbosity::Warning: return "Warning";
        case ELogVerbosity::Error:   return "Error";
        case ELogVerbosity::Fatal:   return "Fatal";
        default:                     return "Log";
        }
    }
}

void SetCurrentThreadName(const char* Name)
{
    GCurrentThreadName = Name ? Name : "UnknownThread";
    // Also set OS thread name for debugger / Tracy / profiling clarity
    if (Name)
    {
#ifdef _WIN32
        const int WideLen = MultiByteToWideChar(CP_UTF8, 0, Name, -1, nullptr, 0);
        if (WideLen > 0)
        {
            std::wstring WideName(static_cast<size_t>(WideLen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, Name, -1, WideName.data(), WideLen);
            SetThreadDescription(GetCurrentThread(), WideName.c_str());
        }
#elif defined(__linux__)
        char ShortName[16]{};
        std::strncpy(ShortName, Name, sizeof(ShortName) - 1);
        pthread_setname_np(pthread_self(), ShortName);
#endif
    }
}

const char* GetCurrentThreadName()
{
    return GCurrentThreadName.c_str();
}

// FName & FNamePool
FName::FName(FStringView Text)
{
    *this = FNamePool::Get().FindOrAdd(Text);
}

FString FName::ToString() const
{
    return FNamePool::Get().Resolve(*this);
}

FNamePool& FNamePool::Get()
{
    static FNamePool Instance;
    return Instance;
}

uint64 FNamePool::HashString(FStringView Text)
{
    // FNV-1a 64-bit hash
    uint64 Hash = 14695981039346656037ULL;
    for (unsigned char C : Text)
    {
        Hash ^= static_cast<uint64>(C);
        Hash *= 1099511628211ULL;
    }
    return Hash == 0 ? 1 : Hash;
}

FName FNamePool::FindOrAdd(FStringView Text)
{
    if (Text.empty())
    {
        return FName(0);
    }
    const uint64 H = HashString(Text);
    {
        std::shared_lock Lock(Mutex);
        if (Entries.find(H) != Entries.end())
        {
            return FName(H);
        }
    }
    std::unique_lock Lock(Mutex);
    Entries.emplace(H, FString(Text));
    return FName(H);
}

FString FNamePool::Resolve(FName Name) const
{
    if (Name.IsNone())
    {
        return "None";
    }
    std::shared_lock Lock(Mutex);
    const auto It = Entries.find(Name.Hash);
    return (It != Entries.end()) ? It->second : "<InvalidFName>";
}

namespace
{
    void EnsureConsoleUtf8()
    {
#ifdef _WIN32
        static std::once_flag Once;
        std::call_once(Once, []() {
            SetConsoleOutputCP(CP_UTF8);
            SetConsoleCP(CP_UTF8);
        });
#endif
    }
}

// FLogSystem
void FLogSystem::SetMinVerbosity(ELogVerbosity InMinVerbosity)
{
    GMinVerbosity.store(static_cast<uint8>(InMinVerbosity), std::memory_order_relaxed);
}

void FLogSystem::LogMessage(const FLogCategoryBase& Category, ELogVerbosity Verbosity, const char* Format, ...)
{
    if (static_cast<uint8>(Verbosity) < GMinVerbosity.load(std::memory_order_relaxed))
    {
        return;
    }

    EnsureConsoleUtf8();

    char Buffer[2048];
    va_list Args;
    va_start(Args, Format);
    std::vsnprintf(Buffer, sizeof(Buffer), Format, Args);
    va_end(Args);

    const auto Now = std::chrono::system_clock::now();
    const auto TimeT = std::chrono::system_clock::to_time_t(Now);
    const auto Ms = std::chrono::duration_cast<std::chrono::milliseconds>(Now.time_since_epoch()) % 1000;
    std::tm LocalTm{};
#ifdef _WIN32
    localtime_s(&LocalTm, &TimeT);
#else
    localtime_r(&TimeT, &LocalTm);
#endif

    char FullLine[2304];
    const int LineLen = std::snprintf(FullLine, sizeof(FullLine),
        "[%02d:%02d:%02d.%03d][%s][%s][%s] %s\n",
        LocalTm.tm_hour, LocalTm.tm_min, LocalTm.tm_sec, static_cast<int>(Ms.count()),
        GetCurrentThreadName(), Category.CategoryName, VerbosityToString(Verbosity), Buffer);

    if (LineLen > 0)
    {
        const size_t SafeLen = std::min(static_cast<size_t>(LineLen), sizeof(FullLine) - 1);
        const bool bIsError = (Verbosity >= ELogVerbosity::Error);
#ifdef _WIN32
        HANDLE ConsoleHandle = GetStdHandle(bIsError ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
        DWORD ConsoleMode = 0;

        std::lock_guard Lock(GLogMutex);
        if (ConsoleHandle && ConsoleHandle != INVALID_HANDLE_VALUE && GetConsoleMode(ConsoleHandle, &ConsoleMode))
        {
            // Interactive Windows console: write UTF-16 directly to bypass legacy CP936/GBK quirks
            const int WideLen = MultiByteToWideChar(CP_UTF8, 0, FullLine, static_cast<int>(SafeLen), nullptr, 0);
            if (WideLen > 0)
            {
                std::wstring WideLine(static_cast<size_t>(WideLen), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, FullLine, static_cast<int>(SafeLen), WideLine.data(), WideLen);
                DWORD Written = 0;
                WriteConsoleW(ConsoleHandle, WideLine.data(), static_cast<DWORD>(WideLine.size()), &Written, nullptr);
            }
        }
        else
        {
            // Redirected pipe/file: emit raw UTF-8 bytes
            FILE* Out = bIsError ? stderr : stdout;
            std::fwrite(FullLine, 1, SafeLen, Out);
            std::fflush(Out);
        }
#else
        FILE* Out = bIsError ? stderr : stdout;
        std::lock_guard Lock(GLogMutex);
        if (isatty(fileno(Out)))
        {
            const char* Color = "";
            if (Verbosity == ELogVerbosity::Warning) Color = "\033[33m";
            else if (Verbosity >= ELogVerbosity::Error) Color = "\033[31m";
            if (Color[0] != '\0')
            {
                std::fputs(Color, Out);
                std::fwrite(FullLine, 1, SafeLen, Out);
                std::fputs("\033[0m", Out);
            }
            else
            {
                std::fwrite(FullLine, 1, SafeLen, Out);
            }
        }
        else
        {
            std::fwrite(FullLine, 1, SafeLen, Out);
        }
        std::fflush(Out);
#endif
    }

    if (Verbosity == ELogVerbosity::Fatal)
    {
        std::abort();
    }
}
