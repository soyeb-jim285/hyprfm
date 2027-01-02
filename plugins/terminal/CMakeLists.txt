add_library(hyprfm_terminal STATIC terminalview.cpp terminalview.h)
target_include_directories(hyprfm_terminal PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_terminal PUBLIC Qt6::Quick Qt6::DBus ghostty-vt-static PRIVATE util)
target_compile_definitions(hyprfm_terminal PUBLIC HYPRFM_TERMINAL)
# The Ghostty header undefines Qt's emit macro.
set_target_properties(hyprfm_terminal PROPERTIES UNITY_BUILD OFF)
