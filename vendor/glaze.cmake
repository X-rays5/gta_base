CPMAddPackage(
    NAME glaze
    GITHUB_REPOSITORY stephenberry/glaze
    GIT_TAG v9.1.0
    DOWNLOAD_ONLY YES
)

include(${glaze_SOURCE_DIR}/cmake/glaze-asio.cmake)
glaze_setup_asio()

set(glaze_ENABLE_SSL ON CACHE BOOL "Enable SSL support in glaze" FORCE)
set(glaze_INCLUDES_WITH_SYSTEM ON CACHE BOOL "" FORCE)

# This file is included once per consumer (common, menu, injector); add_subdirectory
# must run once or glaze's add_library(glaze_glaze) trips CMP0002 on the second call.
if (NOT TARGET glaze::glaze)
    add_subdirectory(${glaze_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/glaze)
    # /WX turns template-instantiation warnings from glaze headers into errors, and MSVC
    # still reports those despite the headers being external.
    target_compile_options(glaze_glaze INTERFACE /wd4702)
endif ()

target_link_libraries(${PROJECT_NAME} PUBLIC glaze::glaze glaze::asio)