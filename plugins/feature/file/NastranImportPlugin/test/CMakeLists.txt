precess_add_test(TestNastranImport TestNastranImport.cpp)
precess_test_link_libraries(TestNastranImport NastranImportPluginlib Session Qt6::Core)

if (BUILD_TESTING AND NOT EMSCRIPTEN)
    target_compile_definitions(TestNastranImport PRIVATE
        PRECESS_NASTRAN_TEST_PLUGIN="$<TARGET_FILE:NastranImportPlugin>")
    add_dependencies(TestNastranImport NastranImportPlugin)
endif()
