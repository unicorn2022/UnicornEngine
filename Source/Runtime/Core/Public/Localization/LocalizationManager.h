#pragma once

#include "CoreMinimal.h"

// UE-aligned localizable text handle
class FText
{
public:
    FText() = default;
    FText(FString InKey, FString InDefaultUtf8)
        : Key(std::move(InKey)), DefaultText(std::move(InDefaultUtf8))
    {
    }

    static FText FromString(FString LiteralUtf8)
    {
        return FText("", std::move(LiteralUtf8));
    }

    const FString& GetKey() const { return Key; }
    const FString& GetDefault() const { return DefaultText; }
    const FString& ToString() const;
    const char* c_str() const { return ToString().c_str(); }

private:
    FString Key;
    FString DefaultText;
};

class FLocalizationManager
{
public:
    static FLocalizationManager& Get();

    // Load UTF-8 flat JSON language dictionary (e.g. zh-CN.json / en-US.json)
    bool LoadLanguageFile(const FString& CultureCode, const FString& FilePath);
    bool SetCulture(const FString& CultureCode);
    const FString& GetCurrentCulture() const { return CurrentCulture; }

    const FString& Lookup(const FString& Key, const FString& Fallback) const;
    FString CollectAllLocalizedText() const;
    bool LoadDefaultEngineLanguages();

private:
    FLocalizationManager() = default;

    mutable std::shared_mutex Mutex;
    FString CurrentCulture = "zh-CN";
    TMap<FString, TMap<FString, FString>> Tables;
};

#define LOCTEXT(Key, DefaultUtf8) FText(Key, DefaultUtf8)
