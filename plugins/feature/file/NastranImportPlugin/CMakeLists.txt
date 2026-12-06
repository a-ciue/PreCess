precess_add_feature_plugin(NastranImportPlugin
    SOURCES NastranReader.cpp
    PLUGIN_H NastranImportPlugin.h
)
target_include_directories(NastranImportPlugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")

add_subdirectory(test)
