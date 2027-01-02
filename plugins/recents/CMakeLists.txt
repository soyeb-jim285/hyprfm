add_library(hyprfm_recents STATIC ${PROJECT_SOURCE_DIR}/src/models/recentfilesmodel.cpp)
target_include_directories(hyprfm_recents PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_recents PUBLIC Qt6::Concurrent)
target_compile_definitions(hyprfm_recents PUBLIC HYPRFM_RECENTS)
