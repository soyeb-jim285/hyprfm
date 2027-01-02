add_library(hyprfm_bookmarks STATIC ${PROJECT_SOURCE_DIR}/src/models/bookmarkmodel.cpp)
target_include_directories(hyprfm_bookmarks PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_bookmarks PUBLIC Qt6::Core)
target_compile_definitions(hyprfm_bookmarks PUBLIC HYPRFM_BOOKMARKS)
