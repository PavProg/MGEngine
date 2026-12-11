cmake_minimum_required(VERSION 3.15)
project(MyGameEngine VERSION 1.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/dependencies/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

set(SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/application/application.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/utils/gl.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/logger/logger.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/states/MenuState.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/states/PlayState.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/states/PauseState.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/states/StateManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render/OpenGLAdapter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/World.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/CommandBuffer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/SystemScheduler.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/systems/TransformSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/systems/RenderSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/systems/AnimationSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/systems/HierarchyUtils.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/scene/sceneLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/scene/componentRegistry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/ResourceManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/MeshLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/TextureLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/ShaderLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/StbImage.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/TinyObjLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core/JobSystem.cpp

    ${CMAKE_CURRENT_SOURCE_DIR}/src/input/InputService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/systems/CameraControllerSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ecs/systems/CameraSystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/scene/SceneDocument.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/scene/ScenePatch.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/scene/SceneReloadService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/scene/ScenePatchApplier.cpp
    # PhysicsSystem.cpp временно исключен: заменим физ. движком
)

add_executable(${PROJECT_NAME} ${SOURCES})

target_compile_definitions(${PROJECT_NAME} PRIVATE
    $<$<CONFIG:RelWithDebInfo>:MGE_TRANSFORM_BENCH_AVAILABLE>
)

set_property(
    TARGET ${PROJECT_NAME}
    PROPERTY VS_DEBUGGER_WORKING_DIRECTORY
    "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
)

option(MGE_ENABLE_PROFILER "Профилирование через Tracy" ON)

if(MGE_ENABLE_PROFILER)
    find_package(Tracy CONFIG REQUIRED)
    target_link_libraries(${PROJECT_NAME} PRIVATE Tracy::TracyClient)
    target_compile_definitions(${PROJECT_NAME} PRIVATE MGE_PROFILER_ENABLED)
endif()

if(APPLE)
    target_include_directories(${PROJECT_NAME} PRIVATE /usr/local/include)

    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(GLFW QUIET glfw3)
    endif()

    if(GLFW_FOUND)
        target_link_libraries(${PROJECT_NAME} PRIVATE ${GLFW_LIBRARIES})
        target_link_directories(${PROJECT_NAME} PRIVATE ${GLFW_LIBRARY_DIRS})
    else()
        target_link_directories(${PROJECT_NAME} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/dependencies/library)
        target_link_libraries(${PROJECT_NAME} PRIVATE glfw.3.4)
    endif()

    target_link_libraries(${PROJECT_NAME} PRIVATE
        "-framework OpenGL"
        "-framework Cocoa"
        "-framework IOKit"
    )

elseif(WIN32)
    # --- Windows (vcpkg + MSVC / MinGW) ---
    find_package(glfw3          CONFIG REQUIRED)
    find_package(glm            CONFIG REQUIRED)
    find_package(enkiTS         CONFIG REQUIRED)

    target_link_libraries(${PROJECT_NAME} PRIVATE
        glfw
        glm::glm
        enkiTS::enkiTS
        opengl32
        gdi32
    )

else()
    find_package(glfw3  CONFIG REQUIRED)
    find_package(glm    CONFIG REQUIRED)
    find_package(OpenGL REQUIRED)

    target_link_libraries(${PROJECT_NAME} PRIVATE
        glfw
        glm::glm
        OpenGL::GL
        dl
        pthread
    )
endif()

add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${CMAKE_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:${PROJECT_NAME}>/assets"
    COMMENT "Copying assets to build directory"
)

include(CTest)
if(BUILD_TESTING)
    set(SHADER_TEST_SOURCES ${SOURCES})
    list(FILTER SHADER_TEST_SOURCES EXCLUDE REGEX "/(main|application/application)\\.cpp$")
    add_executable(ShaderTests tests/ShaderTests.cpp ${SHADER_TEST_SOURCES})
    target_link_libraries(ShaderTests PRIVATE $<TARGET_PROPERTY:MyGameEngine,LINK_LIBRARIES>)
    add_test(NAME ShaderTests COMMAND ShaderTests)

    add_executable(AssetReloadTests
        tests/AssetReloadTests.cpp
        src/core/JobSystem.cpp
        src/logger/logger.cpp
        src/resources/ResourceManager.cpp
        src/resources/ShaderLoader.cpp
        src/resources/TextureLoader.cpp
        src/resources/MeshLoader.cpp
        src/resources/StbImage.cpp
        src/resources/TinyObjLoader.cpp
    )
    target_link_libraries(AssetReloadTests PRIVATE $<TARGET_PROPERTY:MyGameEngine,LINK_LIBRARIES>)
    add_test(NAME AssetReloadTests COMMAND AssetReloadTests)
endif()

if(BUILD_TESTING)
    add_library(SceneReloadTestCore STATIC ${SHADER_TEST_SOURCES})
    target_link_libraries(SceneReloadTestCore PUBLIC $<TARGET_PROPERTY:MyGameEngine,LINK_LIBRARIES>)
    foreach(test SceneDocumentTests SceneReloadServiceTests SceneReloadTests SceneReloadIntegrationTests)
        add_executable(${test} tests/${test}.cpp)
        target_link_libraries(${test} PRIVATE SceneReloadTestCore)
        add_test(NAME ${test} COMMAND ${test})
        set_tests_properties(${test} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 30)
    endforeach()
endif()
