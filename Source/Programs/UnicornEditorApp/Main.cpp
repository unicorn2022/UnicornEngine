#include "EditorEngine.h"
#include "Misc/Paths.h"

int main(int Argc, char** Argv)
{
    FPaths::InitializeRuntimeRoot();
    UEditorEngine Editor;
    return Editor.Run(UEngine::ParseCommandLine(Argc, Argv, /*bIsEditor=*/true));
}
