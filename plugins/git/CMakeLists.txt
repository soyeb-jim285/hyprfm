add_library(hyprfm_git STATIC gitstatusservice.cpp gitstatusservice.h)
target_include_directories(hyprfm_git PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_git PUBLIC Qt6::Core)
target_compile_definitions(hyprfm_git PUBLIC HYPRFM_GIT)
