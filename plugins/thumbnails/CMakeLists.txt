add_library(hyprfm_thumbnails STATIC ${PROJECT_SOURCE_DIR}/src/providers/thumbnailprovider.cpp)
target_include_directories(hyprfm_thumbnails PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_thumbnails PUBLIC Qt6::Quick PRIVATE Qt6::Svg PkgConfig::GIO)
target_compile_definitions(hyprfm_thumbnails PUBLIC HYPRFM_THUMBNAILS)
