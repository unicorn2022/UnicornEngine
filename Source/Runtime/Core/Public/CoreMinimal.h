#pragma once

#include <cstdint>
#include <cstddef>
#include <cstdarg>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <optional>
#include <functional>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <condition_variable>
#include <queue>
#include <thread>
#include <span>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

// UE-aligned container and smart pointer aliases
template<typename T> using TArray = std::vector<T>;
template<typename K, typename V> using TMap = std::unordered_map<K, V>;
template<typename T> using TSet = std::unordered_set<T>;
template<typename T> using TSharedPtr = std::shared_ptr<T>;
template<typename T> using TWeakPtr = std::weak_ptr<T>;
template<typename T> using TUniquePtr = std::unique_ptr<T>;
template<typename T> using TOptional = std::optional<T>;
template<typename T> using TSpan = std::span<T>;

using FString = std::string;
using FStringView = std::string_view;

using uint8  = std::uint8_t;
using uint16 = std::uint16_t;
using uint32 = std::uint32_t;
using uint64 = std::uint64_t;
using int8   = std::int8_t;
using int16  = std::int16_t;
using int32  = std::int32_t;
using int64  = std::int64_t;

// FName: O(1) hashed string identifier backed by FNamePool
struct FName
{
    uint64 Hash = 0;

    constexpr FName() = default;
    constexpr explicit FName(uint64 InHash) : Hash(InHash) {}
    FName(FStringView Text);

    bool IsNone() const { return Hash == 0; }
    FString ToString() const;

    constexpr bool operator==(const FName& Other) const = default;
};

namespace std
{
    template<>
    struct hash<FName>
    {
        size_t operator()(const FName& Name) const noexcept
        {
            return static_cast<size_t>(Name.Hash);
        }
    };
}

class FNamePool
{
public:
    static FNamePool& Get();
    FName FindOrAdd(FStringView Text);
    FString Resolve(FName Name) const;

private:
    static uint64 HashString(FStringView Text);
    mutable std::shared_mutex Mutex;
    TMap<uint64, FString> Entries;
};

// Assertions (aligned with UE)
#if defined(_MSC_VER)
    #define UNICORN_DEBUG_BREAK() __debugbreak()
#elif defined(__clang__) || defined(__GNUC__)
    #define UNICORN_DEBUG_BREAK() __builtin_trap()
#else
    #define UNICORN_DEBUG_BREAK() std::raise(SIGTRAP)
#endif

inline void UnicornAssertFail(const char* Expr, const char* File, int Line, const char* Format = nullptr, ...)
{
    std::fprintf(stderr, "[ASSERT FAILED] %s (%s:%d)\n", Expr, File, Line);
    if (Format)
    {
        va_list Args;
        va_start(Args, Format);
        std::vfprintf(stderr, Format, Args);
        va_end(Args);
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
    std::abort();
}

#define check(Expr) \
    do { if (!(Expr)) { UnicornAssertFail(#Expr, __FILE__, __LINE__); } } while (0)

#define checkf(Expr, Format, ...) \
    do { if (!(Expr)) { UnicornAssertFail(#Expr, __FILE__, __LINE__, Format, ##__VA_ARGS__); } } while (0)

#define ensure(Expr) (static_cast<bool>(Expr))

#ifndef UNICORN_SOURCE_DIR
#define UNICORN_SOURCE_DIR "."
#endif

// Thread name helper for logging & profiling
void SetCurrentThreadName(const char* Name);
const char* GetCurrentThreadName();
