add_library(hyprfm_devices STATIC ${PROJECT_SOURCE_DIR}/src/models/devicemodel.cpp)
target_include_directories(hyprfm_devices PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_devices PUBLIC Qt6::DBus PRIVATE PkgConfig::GIO)
target_compile_definitions(hyprfm_devices PUBLIC HYPRFM_DEVICES)
