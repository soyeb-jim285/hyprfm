add_library(hyprfm_remote STATIC ${PROJECT_SOURCE_DIR}/src/services/remoteaccessservice.cpp)
target_include_directories(hyprfm_remote PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_remote PUBLIC Qt6::Core)
target_compile_definitions(hyprfm_remote PUBLIC HYPRFM_REMOTE)
