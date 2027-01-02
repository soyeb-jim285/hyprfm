add_library(hyprfm_metadata STATIC ${PROJECT_SOURCE_DIR}/src/services/metadataextractor.cpp)
target_include_directories(hyprfm_metadata PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_metadata PUBLIC Qt6::Gui)
target_compile_definitions(hyprfm_metadata PUBLIC HYPRFM_METADATA)
