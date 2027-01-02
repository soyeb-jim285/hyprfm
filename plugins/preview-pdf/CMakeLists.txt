add_library(hyprfm_preview-pdf STATIC ${PROJECT_SOURCE_DIR}/src/providers/pdfpreviewprovider.cpp)
target_include_directories(hyprfm_preview-pdf PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(hyprfm_preview-pdf PUBLIC Qt6::Quick)
target_compile_definitions(hyprfm_preview-pdf PUBLIC HYPRFM_PREVIEW_PDF)
