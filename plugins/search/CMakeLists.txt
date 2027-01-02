add_library(hyprfm_search STATIC
    ${PROJECT_SOURCE_DIR}/src/services/searchservice.cpp
    ${PROJECT_SOURCE_DIR}/src/models/searchresultsmodel.cpp)
target_include_directories(hyprfm_search PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_search PUBLIC Qt6::Gui)
target_compile_definitions(hyprfm_search PUBLIC HYPRFM_SEARCH)
