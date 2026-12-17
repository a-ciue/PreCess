add_library(TestDeps OBJECT "MakeMeshDataVtk.cpp")
target_include_directories(TestDeps PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(TestDeps PRIVATE 
    vtkPart
    VTK::CommonColor VTK::RenderingCore VTK::RenderingOpenGL2 VTK::IOXML VTK::IOLegacy
)
target_link_libraries(TestDeps PUBLIC DataTest)
vtk_module_autoinit(TARGETS TestDeps MODULES VTK::CommonColor VTK::RenderingCore VTK::RenderingOpenGL2 VTK::IOXML VTK::IOLegacy)

# TestEdgeSelectorHighlight
add_executable(TestEdgeSelectorHighlight TestEdgeSelectorHighlight.cpp)
target_link_libraries(TestEdgeSelectorHighlight PRIVATE 
    vtkPart TestDeps
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestEdgeSelectorHighlight MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# TestFaceSelectorHighlight
add_executable(TestFaceSelectorHighlight "TestFaceSelectorHighlight.cpp")
target_link_libraries(TestFaceSelectorHighlight PRIVATE 
    vtkPart TestDeps
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestFaceSelectorHighlight MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# TestSolidSelectorHighlight
add_executable(TestSolidSelectorHighlight "TestSolidSelectorHighlight.cpp")
target_link_libraries(TestSolidSelectorHighlight PRIVATE 
    vtkPart TestDeps
    spdlog::spdlog
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestSolidSelectorHighlight MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# TestVertexSelectorHighlight
add_executable(TestVertexSelectorHighlight TestVertexSelectorHighlight.cpp)
target_link_libraries(TestVertexSelectorHighlight PRIVATE 
    vtkPart TestDeps
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestVertexSelectorHighlight MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# TestMeshActor
add_executable(TestMeshActor TestMeshActor.cpp)
target_link_libraries(TestMeshActor PRIVATE 
    vtkPart TestDeps
    VTK::RenderingOpenGL2 VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestMeshActor MODULES VTK::RenderingOpenGL2 VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::FiltersGeometry)

# TestMeshData
add_executable(TestMeshData TestMeshData.cpp)
target_link_libraries(TestMeshData PRIVATE 
    vtkPart TestDeps
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestVertexSelectorHighlight MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# TestCadShapePicker (OCCT IVtkTools_ShapePicker)
add_executable(TestCadShapePicker "TestGeometryShapePicker.cpp")
target_link_libraries(TestCadShapePicker PRIVATE
    vtkPart TestDeps
    spdlog::spdlog

    VTK::InteractionStyle VTK::CommonColor
    VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2

    TKIVtk
    TKPrim TKBRep TKGeomBase TKMath TKernel TKTopAlgo
    TKDESTEP
    TKXCAF
    TKVCAF
    TKCAF
    TKLCAF
)
vtk_module_autoinit(TARGETS TestCadShapePicker MODULES
    VTK::InteractionStyle VTK::CommonColor
    VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2
)

# TestInteractionService（通用视口交互服务独立测试，FakeInteraction 替代真实插件）
add_executable(TestInteractionService TestInteractionService.cpp)
target_link_libraries(TestInteractionService PRIVATE
    vtkPart TestDeps
    spdlog::spdlog
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry

    TKIVtk
    TKPrim TKBRep TKGeomBase TKMath TKernel TKTopAlgo
)
vtk_module_autoinit(TARGETS TestInteractionService MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

precess_add_test(TestMeshTopologyDiagnostics TestMeshTopologyDiagnostics.cpp)
precess_test_link_libraries(TestMeshTopologyDiagnostics vtkPart TestDeps)

# TestMeshFaceHiding（右键隐藏选中面：FaceHideFilter 过滤链与裁剪组合、恢复、重载清空）
precess_add_test(TestMeshFaceHiding TestMeshFaceHiding.cpp)
precess_test_link_libraries(TestMeshFaceHiding vtkPart TestDeps
    VTK::RenderingOpenGL2 VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::FiltersGeometry VTK::FiltersExtraction
)
vtk_module_autoinit(TARGETS TestMeshFaceHiding MODULES VTK::RenderingOpenGL2 VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::FiltersGeometry VTK::FiltersExtraction)

# TestGeometrySolidBoxSelection（回归：穿透体框选同组件多实体归并去重）
precess_add_test(TestGeometrySolidBoxSelection TestGeometrySolidBoxSelection.cpp)
precess_test_link_libraries(TestGeometrySolidBoxSelection vtkPart TestDeps spdlog::spdlog
    VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2
)
vtk_module_autoinit(TARGETS TestGeometrySolidBoxSelection MODULES VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2)

# TestComponentPenetratingSelection（回归：组件穿透框选命中前后层并遵守可见性）
precess_add_test(TestComponentPenetratingSelection TestComponentPenetratingSelection.cpp)
precess_test_link_libraries(TestComponentPenetratingSelection vtkPart TestDeps spdlog::spdlog
    VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2
)
vtk_module_autoinit(TARGETS TestComponentPenetratingSelection MODULES VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2)

# TestPenetratingSelection（回归：穿透框选经过真实数据路径的命中与编号还原）
precess_add_test(TestPenetratingSelection TestPenetratingSelection.cpp)
precess_test_link_libraries(TestPenetratingSelection vtkPart TestDeps spdlog::spdlog
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestPenetratingSelection MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# TestFrustumPolyhedron（探针：VTK_POLYHEDRON 与六面体的视锥部分相交一致性）
precess_add_test(TestFrustumPolyhedron TestFrustumPolyhedron.cpp)
precess_test_link_libraries(TestFrustumPolyhedron vtkPart TestDeps
    VTK::FiltersExtraction VTK::CommonDataModel
)
vtk_module_autoinit(TARGETS TestFrustumPolyhedron MODULES VTK::FiltersExtraction)
# 范围参数与管线回归不创建窗口，纳入常规 CTest。
precess_add_test(TestScalarRenderRange TestScalarRenderRange.cpp)
precess_test_link_libraries(TestScalarRenderRange vtkPart TestDeps
    VTK::FiltersGeometry VTK::FiltersExtraction
)
vtk_module_autoinit(TARGETS TestScalarRenderRange MODULES VTK::FiltersGeometry VTK::FiltersExtraction)

# TestMeshSolidHiding（体隐藏/隔离：SolidHideFilter 过滤链、裁剪后体身份、快照与线框缓存复用）
precess_add_test(TestMeshSolidHiding TestMeshSolidHiding.cpp)
precess_test_link_libraries(TestMeshSolidHiding vtkPart TestDeps
    VTK::FiltersGeometry VTK::FiltersExtraction
)
vtk_module_autoinit(TARGETS TestMeshSolidHiding MODULES VTK::FiltersGeometry VTK::FiltersExtraction)

# TestSelectorHighlightDeselect（回归：取消最后一个选中后，partition 高亮必须清空而不是残留）
precess_add_test(TestSelectorHighlightDeselect TestSelectorHighlightDeselect.cpp)
precess_test_link_libraries(TestSelectorHighlightDeselect vtkPart TestDeps spdlog::spdlog
    VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
vtk_module_autoinit(TARGETS TestSelectorHighlightDeselect MODULES VTK::InteractionStyle VTK::CommonColor VTK::RenderingCore VTK::RenderingUI VTK::RenderingOpenGL2 VTK::FiltersGeometry)

# QQuickVTKItem 场景图重建时先释放依赖旧 renderer 的交互服务。
precess_add_test(TestRenderWindowLifecycle TestRenderWindowLifecycle.cpp)
precess_test_link_libraries(TestRenderWindowLifecycle renderQml vtkPart modelQml TestDeps
    VTK::GUISupportQtQuick VTK::RenderingOpenGL2 VTK::InteractionStyle
)
vtk_module_autoinit(TARGETS TestRenderWindowLifecycle MODULES
    VTK::GUISupportQtQuick VTK::RenderingOpenGL2 VTK::InteractionStyle
)

# 通过离屏渲染控制器验证真实调度队列，不显示原生窗口。
precess_add_test(TestRenderWindowMeshUpdates TestRenderWindowMeshUpdates.cpp)
precess_test_link_libraries(TestRenderWindowMeshUpdates renderQml vtkPart modelQml TestDeps
    Qt6::Quick VTK::GUISupportQtQuick VTK::RenderingOpenGL2 VTK::InteractionStyle
)
vtk_module_autoinit(TARGETS TestRenderWindowMeshUpdates MODULES
    VTK::GUISupportQtQuick VTK::RenderingOpenGL2 VTK::InteractionStyle
)

# 曲面显示精细度覆盖双向网格重建、固定拾取缓存与显示数据刷新。
precess_add_test(TestGeometrySurfacePrecision TestGeometrySurfacePrecision.cpp)
precess_test_link_libraries(TestGeometrySurfacePrecision vtkPart spdlog::spdlog
    VTK::RenderingCore VTK::RenderingOpenGL2 VTK::FiltersGeometry
    TKIVtk TKPrim TKBRep TKGeomBase TKMath TKernel TKTopAlgo
)
vtk_module_autoinit(TARGETS TestGeometrySurfacePrecision MODULES
    VTK::RenderingCore VTK::RenderingOpenGL2 VTK::FiltersGeometry
)
