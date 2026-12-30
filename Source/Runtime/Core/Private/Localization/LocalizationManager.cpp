#include "Localization/LocalizationManager.h"
#include "Misc/Paths.h"
#include "Logging/LogMacros.h"

namespace
{
    // Minimal flat JSON object parser for UTF-8 "key": "value" localization tables.
    void SkipWhitespace(FStringView S, size_t& Pos)
    {
        while (Pos < S.size() && (S[Pos] == ' ' || S[Pos] == '\t' || S[Pos] == '\r' || S[Pos] == '\n'))
        {
            ++Pos;
        }
    }

    bool ParseJsonString(FStringView S, size_t& Pos, FString& Out)
    {
        SkipWhitespace(S, Pos);
        if (Pos >= S.size() || S[Pos] != '"')
        {
            return false;
        }
        ++Pos;
        Out.clear();
        while (Pos < S.size())
        {
            char C = S[Pos++];
            if (C == '"')
            {
                return true;
            }
            if (C == '\\' && Pos < S.size())
            {
                char Esc = S[Pos++];
                switch (Esc)
                {
                case '"':  Out.push_back('"'); break;
                case '\\': Out.push_back('\\'); break;
                case '/':  Out.push_back('/'); break;
                case 'n':  Out.push_back('\n'); break;
                case 'r':  Out.push_back('\r'); break;
                case 't':  Out.push_back('\t'); break;
                default:   Out.push_back(Esc); break;
                }
            }
            else
            {
                Out.push_back(C);
            }
        }
        return false;
    }

    bool ParseFlatJsonDict(FStringView Content, TMap<FString, FString>& OutMap)
    {
        size_t Pos = 0;
        // Skip optional UTF-8 BOM
        if (Content.size() >= 3 &&
            static_cast<unsigned char>(Content[0]) == 0xEF &&
            static_cast<unsigned char>(Content[1]) == 0xBB &&
            static_cast<unsigned char>(Content[2]) == 0xBF)
        {
            Pos = 3;
        }

        SkipWhitespace(Content, Pos);
        if (Pos >= Content.size() || Content[Pos] != '{')
        {
            return false;
        }
        ++Pos;

        while (Pos < Content.size())
        {
            SkipWhitespace(Content, Pos);
            if (Pos < Content.size() && Content[Pos] == '}')
            {
                return true;
            }

            FString Key, Value;
            if (!ParseJsonString(Content, Pos, Key))
            {
                return false;
            }
            SkipWhitespace(Content, Pos);
            if (Pos >= Content.size() || Content[Pos] != ':')
            {
                return false;
            }
            ++Pos;
            if (!ParseJsonString(Content, Pos, Value))
            {
                return false;
            }
            OutMap[std::move(Key)] = std::move(Value);

            SkipWhitespace(Content, Pos);
            if (Pos < Content.size() && Content[Pos] == ',')
            {
                ++Pos;
            }
        }
        return false;
    }
}

const FString& FText::ToString() const
{
    if (Key.empty())
    {
        return DefaultText;
    }
    return FLocalizationManager::Get().Lookup(Key, DefaultText);
}

FLocalizationManager& FLocalizationManager::Get()
{
    static FLocalizationManager Instance;
    return Instance;
}

bool FLocalizationManager::LoadLanguageFile(const FString& CultureCode, const FString& FilePath)
{
    std::ifstream File(std::filesystem::u8path(FilePath), std::ios::binary);
    if (!File.is_open())
    {
        UNICORN_LOG(LogCore, Warning, "无法打开语言包文件: %s", FilePath.c_str());
        return false;
    }

    std::ostringstream Ss;
    Ss << File.rdbuf();
    const FString Content = Ss.str();

    TMap<FString, FString> Parsed;
    if (!ParseFlatJsonDict(Content, Parsed))
    {
        UNICORN_LOG(LogCore, Error, "解析语言包 JSON 失败: %s", FilePath.c_str());
        return false;
    }

    {
        std::unique_lock Lock(Mutex);
        Tables[CultureCode] = std::move(Parsed);
    }
    UNICORN_LOG(LogCore, Display, "已加载语言包 [%s]: %s (%zu 条)",
        CultureCode.c_str(), FilePath.c_str(), Tables[CultureCode].size());
    return true;
}

bool FLocalizationManager::SetCulture(const FString& CultureCode)
{
    std::unique_lock Lock(Mutex);
    if (Tables.find(CultureCode) == Tables.end())
    {
        UNICORN_LOG(LogCore, Warning, "未加载的语言区域: %s", CultureCode.c_str());
        return false;
    }
    CurrentCulture = CultureCode;
    return true;
}

const FString& FLocalizationManager::Lookup(const FString& Key, const FString& Fallback) const
{
    std::shared_lock Lock(Mutex);
    const auto TableIt = Tables.find(CurrentCulture);
    if (TableIt != Tables.end())
    {
        const auto EntryIt = TableIt->second.find(Key);
        if (EntryIt != TableIt->second.end())
        {
            return EntryIt->second;
        }
    }
    return Fallback;
}

FString FLocalizationManager::CollectAllLocalizedText() const
{
    std::shared_lock Lock(Mutex);
    FString Result;
    for (const auto& [Culture, Table] : Tables)
    {
        (void)Culture;
        for (const auto& [Key, Value] : Table)
        {
            (void)Key;
            Result.append(Value);
        }
    }
    return Result;
}

bool FLocalizationManager::LoadDefaultEngineLanguages()
{
    const FString Base = FPaths::ContentDir() + "/Engine/Localization/";
    const bool bZh = LoadLanguageFile("zh-CN", Base + "zh-CN.json");
    const bool bEn = LoadLanguageFile("en-US", Base + "en-US.json");
    if (bZh)
    {
        SetCulture("zh-CN");
    }
    return bZh || bEn;
}
