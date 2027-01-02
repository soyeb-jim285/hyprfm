add_library(hyprfm_cloud STATIC ${PROJECT_SOURCE_DIR}/src/services/rcloneservice.cpp)
target_include_directories(hyprfm_cloud PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_cloud PUBLIC Qt6::Core)
target_compile_definitions(hyprfm_cloud PUBLIC HYPRFM_CLOUD)
