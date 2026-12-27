#pragma once

#include "CoreMinimal.h"

enum class ELogVerbosity : uint8
{
    Trace = 0,
    Verbose,
    Log,
    Display,
    Warning,
    Error,
    Fatal
};

struct FLogCategoryBase
{
    const char* CategoryName;
    ELogVerbosity DefaultVerbosity;

    constexpr FLogCategoryBase(const char* InName, ELogVerbosity InVerbosity)
        : CategoryName(InName), DefaultVerbosity(InVerbosity)
    {
    }
};

#define DECLARE_LOG_CATEGORY_EXTERN(CategoryName, DefaultVerbosity) \
    extern FLogCategoryBase CategoryName

#define DEFINE_LOG_CATEGORY(CategoryName) \
    FLogCategoryBase CategoryName(#CategoryName, ELogVerbosity::Log)

class FLogSystem
{
public:
    static void LogMessage(const FLogCategoryBase& Category, ELogVerbosity Verbosity, const char* Format, ...);
    static void SetMinVerbosity(ELogVerbosity InMinVerbosity);
};

#define UNICORN_LOG(CategoryName, Verbosity, Format, ...) \
    FLogSystem::LogMessage(CategoryName, ELogVerbosity::Verbosity, Format, ##__VA_ARGS__)

DECLARE_LOG_CATEGORY_EXTERN(LogCore, Log);
DECLARE_LOG_CATEGORY_EXTERN(LogTemp, Log);
