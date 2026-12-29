#include "GameManifest.h"
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{
    FString EscapeJson(const FString& S)
    {
        FString Out;
        Out.reserve(S.size() + 8);
        for (char C : S)
        {
            if (C == '\\') Out += "\\\\";
            else if (C == '"') Out += "\\\"";
            else if (C == '\n') Out += "\\n";
            else if (C == '\r') Out += "\\r";
            else if (C == '\t') Out += "\\t";
            else Out += C;
        }
        return Out;
    }

    bool ExtractJsonString(const FString& Text, const char* Key, FString& OutVal)
    {
        const FString Token = FString("\"") + Key + "\"";
        size_t Pos = Text.find(Token);
        if (Pos == FString::npos) return false;
        Pos = Text.find(':', Pos + Token.size());
        if (Pos == FString::npos) return false;
        Pos = Text.find('"', Pos + 1);
        if (Pos == FString::npos) return false;
        ++Pos;
        FString Result;
        while (Pos < Text.size())
        {
            char C = Text[Pos++];
            if (C == '\\' && Pos < Text.size())
            {
                char Next = Text[Pos++];
                if (Next == 'n') Result += '\n';
                else if (Next == 'r') Result += '\r';
                else if (Next == 't') Result += '\t';
                else Result += Next;
            }
            else if (C == '"')
            {
                OutVal = std::move(Result);
                return true;
            }
            else
            {
                Result += C;
            }
        }
        return false;
    }

    bool ExtractJsonUint(const FString& Text, const char* Key, uint32& OutVal)
    {
        const FString Token = FString("\"") + Key + "\"";
        size_t Pos = Text.find(Token);
        if (Pos == FString::npos) return false;
        Pos = Text.find(':', Pos + Token.size());
        if (Pos == FString::npos) return false;
        ++Pos;
        while (Pos < Text.size() && (Text[Pos] == ' ' || Text[Pos] == '\t')) ++Pos;
        size_t End = Pos;
        while (End < Text.size() && Text[End] >= '0' && Text[End] <= '9') ++End;
        if (End == Pos) return false;
        OutVal = static_cast<uint32>(std::strtoul(Text.substr(Pos, End - Pos).c_str(), nullptr, 10));
        return true;
    }

    bool ExtractJsonBool(const FString& Text, const char* Key, bool& OutVal)
    {
        const FString Token = FString("\"") + Key + "\"";
        size_t Pos = Text.find(Token);
        if (Pos == FString::npos) return false;
        Pos = Text.find(':', Pos + Token.size());
        if (Pos == FString::npos) return false;
        ++Pos;
        while (Pos < Text.size() && (Text[Pos] == ' ' || Text[Pos] == '\t')) ++Pos;
        if (Text.compare(Pos, 4, "true") == 0) { OutVal = true; return true; }
        if (Text.compare(Pos, 5, "false") == 0) { OutVal = false; return true; }
        return false;
    }
}

FString FGameManifest::ToJson() const
{
    std::ostringstream OS;
    OS << "{\n"
       << "  \"ManifestVersion\": " << ManifestVersion << ",\n"
       << "  \"GameName\": \"" << EscapeJson(GameName) << "\",\n"
       << "  \"DefaultScene\": \"" << EscapeJson(DefaultScene) << "\",\n"
       << "  \"WindowTitle\": \"" << EscapeJson(WindowTitle) << "\",\n"
       << "  \"RenderGraph\": \"" << EscapeJson(RenderGraph) << "\",\n"
       << "  \"Platform\": \"" << EscapeJson(Platform) << "\",\n"
       << "  \"QualityPreset\": \"" << EscapeJson(QualityPreset) << "\",\n"
       << "  \"Width\": " << Width << ",\n"
       << "  \"Height\": " << Height << ",\n"
       << "  \"bEnableDLSS\": " << (bEnableDLSS ? "true" : "false") << ",\n"
       << "  \"bEnableRayQuery\": " << (bEnableRayQuery ? "true" : "false") << "\n"
       << "}\n";
    return OS.str();
}

bool FGameManifest::FromJson(const FString& JsonText)
{
    if (JsonText.empty()) return false;
    ExtractJsonUint(JsonText, "ManifestVersion", ManifestVersion);
    ExtractJsonString(JsonText, "GameName", GameName);
    ExtractJsonString(JsonText, "DefaultScene", DefaultScene);
    ExtractJsonString(JsonText, "WindowTitle", WindowTitle);
    ExtractJsonString(JsonText, "RenderGraph", RenderGraph);
    ExtractJsonString(JsonText, "Platform", Platform);
    ExtractJsonString(JsonText, "QualityPreset", QualityPreset);
    ExtractJsonUint(JsonText, "Width", Width);
    ExtractJsonUint(JsonText, "Height", Height);
    ExtractJsonBool(JsonText, "bEnableDLSS", bEnableDLSS);
    ExtractJsonBool(JsonText, "bEnableRayQuery", bEnableRayQuery);
    return !GameName.empty();
}

bool FGameManifest::SaveToFile(const FString& FilePath) const
{
    std::error_code Ec;
    const std::filesystem::path P(FilePath);
    if (P.has_parent_path())
    {
        std::filesystem::create_directories(P.parent_path(), Ec);
    }
    std::ofstream Out(P, std::ios::binary | std::ios::trunc);
    if (!Out.is_open()) return false;
    const FString Json = ToJson();
    Out.write(Json.data(), Json.size());
    return Out.good();
}

bool FGameManifest::LoadFromFile(const FString& FilePath)
{
    std::ifstream In(std::filesystem::path(FilePath), std::ios::binary);
    if (!In.is_open()) return false;
    std::ostringstream SS;
    SS << In.rdbuf();
    return FromJson(SS.str());
}
