add_library(Export STATIC
    Common/GameManifest.cpp
    Common/AssetCooker.cpp
    Common/GameExporter.cpp
    Windows/WindowsGameExporter.cpp
    Android/AndroidGameExporter.cpp
    Web/WebGameExporter.cpp
)
add_library(Unicorn::Export ALIAS Export)

target_include_directories(Export PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/Common"
    "${CMAKE_CURRENT_SOURCE_DIR}/Windows"
    "${CMAKE_CURRENT_SOURCE_DIR}/Android"
    "${CMAKE_CURRENT_SOURCE_DIR}/Web"
)

target_link_libraries(Export PUBLIC
    Unicorn::Core
    Unicorn::RenderCore
    Unicorn::AssetCore
)
