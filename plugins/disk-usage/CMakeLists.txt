add_library(hyprfm_disk-usage STATIC ${PROJECT_SOURCE_DIR}/src/services/diskusageservice.cpp)
target_include_directories(hyprfm_disk-usage PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_disk-usage PUBLIC Qt6::Core)
target_compile_definitions(hyprfm_disk-usage PUBLIC HYPRFM_DISK_USAGE)
