add_executable(UnicornEditorApp Main.cpp UnicornEditor.rc)

target_compile_definitions(UnicornEditorApp PRIVATE WITH_EDITOR=1)

target_link_libraries(UnicornEditorApp PRIVATE
    Unicorn::UnicornEditor
)

unicorn_copy_runtime_dlls(UnicornEditorApp)
