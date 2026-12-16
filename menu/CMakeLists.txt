cmake_minimum_required(VERSION 3.26)
project(menu CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# Core library containing all source files except dllmain.cpp
# This allows sharing code between the main module and tests
add_library(${PROJECT_NAME}_core OBJECT
        src/main.cpp
        src/main.hpp
        src/render/renderer.cpp
        src/render/renderer.hpp
        src/globals.hpp
        src/render/draw/draw_helpers.cpp
        src/render/draw/draw_helpers.hpp
        src/render/draw/draw_commands.cpp
        src/render/draw/draw_commands.hpp
        src/render/render_thread.cpp
        src/render/render_thread.hpp
        src/hooking/hooking.cpp
        src/hooking/hooking.hpp
        src/hooking/helpers/detour.cpp
        src/hooking/helpers/detour.hpp
        src/hooking/helpers/vmt.cpp
        src/hooking/helpers/vmt.hpp
        src/memory/pointers.cpp
        src/memory/pointers.hpp
        src/ui/localization/manager.cpp
        src/ui/localization/manager.hpp
        src/ui/localization/default.cpp
        src/util/glaze/glaze_meta.cpp
        src/util/glaze/glaze_meta.hpp
        src/util/glaze/generic_tree.cpp
        src/util/glaze/generic_tree.hpp
        src/util/type_traits.hpp
        src/logging/plh_logger.hpp
        src/memory/signature/pattern.cpp
        src/memory/signature/pattern.hpp
        src/memory/signature/batch.cpp
        src/memory/signature/batch.hpp
        src/util/thread_pool.hpp
        src/discord/rich_presence.cpp
        src/discord/rich_presence.hpp
        src/ui/notification/notification.cpp
        src/ui/notification/notification.hpp
        src/ui/notification/manager.cpp
        src/ui/notification/manager.hpp
        src/ui/text_input/popup.cpp
        src/ui/text_input/popup.hpp
        src/render/animate.hpp
        src/util/profile.hpp
        src/util/common.cpp
        src/util/common.hpp
        src/hooking/wndproc.cpp
        src/hooking/wndproc.hpp
        src/render/d3d12/heap/descriptor_heap_allocator.cpp
        src/render/d3d12/heap/descriptor_heap_allocator.hpp
        src/render/d3d12/context.hpp
        src/render/d3d12/context.cpp
        src/render/d3d12/texture.hpp
        src/render/d3d12/texture.cpp
        src/natives/invoker.cpp
        src/natives/invoker.hpp
        src/natives/natives_gen9.cpp
        src/natives/natives_gen9.hpp
        src/natives/crossmap.cpp
        src/natives/crossmap.hpp
        src/game/native_types.hpp
        src/script/script_base.hpp
        src/script/script_manager.cpp
        src/script/script_manager.hpp
        src/script/game_task_executor.cpp
        src/script/game_task_executor.hpp
        src/script/general_task_executor.cpp
        src/script/general_task_executor.hpp
        src/script/task.cpp
        src/script/task.hpp
        src/script/task_executor.cpp
        src/script/task_executor.hpp
        src/game/script.cpp
        src/game/script.hpp
        src/ui/theme.cpp
        src/ui/theme.hpp
        src/util/startup_shutdown_handler.hpp
        src/render/draw/draw_queue.cpp
        src/render/draw/draw_queue.hpp
        src/ui/components/base_component.hpp
        src/ui/components/label_component.hpp
        src/ui/menu_renderer.cpp
        src/ui/menu_renderer.hpp
        src/ui/submenu.hpp
        src/ui/components/component_flags.hpp
        src/ui/components/execute_component.hpp
        src/ui/components/sub_link_component.hpp
        src/util/key_input/key_event_listener.hpp
        src/util/key_input/key_event_listener.cpp
        src/util/key_input/key_state.cpp
        src/util/key_input/key_state.hpp
        src/feature/feature_loop.cpp
        src/feature/feature_loop.hpp
        src/ui/components/toggle_component.hpp
        src/ui/components/number_range_component.hpp
        src/ui/components/list_component.hpp
        src/ui/components/toggle_number_range_component.hpp
        src/ui/components/toggle_list_component.hpp
        src/ui/layout/home.cpp
        src/ui/layout/home.hpp
        src/ui/layout/settings/settings.cpp
        src/ui/layout/settings/settings.hpp
        src/ui/components/components.hpp
        src/ui/layout/self/self.cpp
        src/ui/layout/self/self.hpp
        src/ui/layout/debug/debug.cpp
        src/ui/layout/debug/debug.hpp
        src/ui/layout/vehicle/vehicle.cpp
        src/ui/layout/vehicle/vehicle.hpp
        src/options/base_command.hpp
        src/options/base_option.hpp
        src/options/command_line.cpp
        src/options/command_line.hpp
        src/options/opt/self/godmode.hpp
        src/options/opt/self/godmode.cpp
        src/options/option_registry.cpp
        src/options/option_registry.hpp
        src/options/options.cpp
        src/options/options.hpp
        src/default.cpp
        src/default.hpp
        src/options/opt/self/semi_godmode.cpp
        src/options/opt/self/semi_godmode.hpp
        src/options/opt/self/self_heal.cpp
        src/options/opt/self/self_heal.hpp
        src/options/opt/self/suicide.cpp
        src/options/opt/self/suicide.hpp
        src/options/opt/self/self_max_armour.cpp
        src/options/opt/self/self_max_armour.hpp
        src/options/opt/self/self_remove_armour.cpp
        src/options/opt/self/self_remove_armour.hpp
        src/options/opt/self/force_wanted_level.cpp
        src/options/opt/self/force_wanted_level.hpp
        src/options/opt/self/never_wanted.cpp
        src/options/opt/self/never_wanted.hpp
        src/options/opt/vehicle/vehicle_repair.cpp
        src/options/opt/vehicle/vehicle_repair.hpp
        src/ui/components/base_component.cpp
        src/render/imgui_input_queue.cpp
        src/render/imgui_input_queue.hpp
        src/hotkey/hotkey_manager.cpp
        src/hotkey/hotkey_manager.hpp
        src/natives/natives_as.cpp
        src/natives/natives_as.hpp
        src/natives/native_dumper.hpp
        src/natives/native_lookup.hpp
        src/ui/ui_size.hpp
        src/ui/ui_size.cpp
        src/as/util/as_bind.cpp
        src/as/util/as_bind.hpp
        src/as/bindings/as_native_types.cpp
        src/as/bindings/as_native_types.hpp
        src/as/util/as_util.cpp
        src/as/util/as_util.hpp
        src/as/util/as_generate_predefined.cpp
        src/as/util/as_generate_predefined.hpp
        src/as/util/as_script_logger.cpp
        src/as/util/as_script_logger.hpp
        src/as/bindings/as_log.cpp
        src/as/bindings/as_log.hpp
        src/as/bindings/as_coro.cpp
        src/as/bindings/as_coro.hpp
        src/as/bindings/as_mutex.cpp
        src/as/bindings/as_mutex.hpp
        src/as/bindings/as_game_task.cpp
        src/as/bindings/as_game_task.hpp
        src/as/bindings/as_lifecycle.cpp
        src/as/bindings/as_lifecycle.hpp
        src/as/bindings/as_option.cpp
        src/as/bindings/as_option.hpp
        src/as/bindings/as_value.cpp
        src/as/bindings/as_value.hpp
        src/as/bindings/as_gui.cpp
        src/as/bindings/as_gui.hpp
        src/as/bindings/as_notify.cpp
        src/as/bindings/as_notify.hpp
        src/as/script/as_script.cpp
        src/as/script/as_script.hpp
        src/as/script/as_script_manifest.cpp
        src/as/script/as_script_manifest.hpp
        src/ui/layout/script/script_sub.cpp
        src/ui/layout/script/script_sub.hpp
        src/ui/script_gui/submenu_id.cpp
        src/ui/script_gui/submenu_id.hpp
        src/ui/script_gui/script_submenu.cpp
        src/ui/script_gui/script_submenu.hpp
        src/ui/script_gui/script_submenu_registry.cpp
        src/ui/script_gui/script_submenu_registry.hpp
        src/as/script/as_script_manager.cpp
        src/as/script/as_script_manager.hpp
        src/as/util/as_exception.cpp
        src/as/util/as_exception.hpp
        src/as/script/as_script_context.cpp
        src/as/script/as_script_context.hpp
        src/ui/header/base_header.hpp
        src/ui/header/text_header.hpp
        src/ui/header/image_header.hpp
        src/ui/header/header_image.cpp
        src/ui/header/header_image.hpp
        src/ui/header/header_type.cpp
        src/ui/header/header_type.hpp
        src/render/draw/image/base_image.cpp
        src/render/draw/image/base_image.hpp
        src/render/draw/image/static_image.cpp
        src/render/draw/image/static_image.hpp
        src/render/draw/image/animated_image.cpp
        src/render/draw/image/animated_image.hpp
        src/render/draw/image/image_loader.cpp
        src/render/draw/image/image_loader.hpp
        src/game/globals.cpp
        src/game/globals.hpp
        src/game/native_types.hpp
        src/game/native_types/handles.hpp
        src/game/native_types/entity.cpp
        src/game/native_types/entity.hpp
        src/game/native_types/ped.cpp
        src/game/native_types/ped.hpp
        src/game/native_types/vehicle.cpp
        src/game/native_types/vehicle.hpp
        src/game/native_types/player.cpp
        src/game/native_types/player.hpp
        src/game/native_types/blip.cpp
        src/game/native_types/blip.hpp
        src/game/local_player.cpp
        src/game/local_player.hpp
        src/game/enums/blip_icon.hpp
        src/game/enums/blip_color.hpp
        src/options/opt/self/teleport/teleport_to_waypoint.cpp
        src/options/opt/self/teleport/teleport_to_waypoint.hpp
        src/options/opt/self/teleport/teleport_to_objective.cpp
        src/options/opt/self/teleport/teleport_to_objective.hpp
        src/options/opt/self/teleport/teleport_into_last_vehicle.cpp
        src/options/opt/self/teleport/teleport_into_last_vehicle.hpp
        src/options/opt/self/teleport/teleport_to_last_vehicle.cpp
        src/options/opt/self/teleport/teleport_to_last_vehicle.hpp
        src/game/streaming.cpp
        src/game/streaming.hpp
        src/sdl/sdl_event.cpp
        src/sdl/sdl_event.hpp
)
add_library(base::${PROJECT_NAME}_core ALIAS ${PROJECT_NAME}_core)


# Main module (DLL) that uses the core library
add_library(${PROJECT_NAME} MODULE src/dllmain.cpp)
target_link_libraries(${PROJECT_NAME} PRIVATE ${PROJECT_NAME}_core)
target_compile_definitions(${PROJECT_NAME} PUBLIC BASE_SUBCOMPONENT="${PROJECT_NAME}")

include(${CMAKE_SOURCE_DIR}/cmake_scripts/arch_macro.cmake)
include(${CMAKE_SOURCE_DIR}/cmake_scripts/compiler_id_macro.cmake)

include(vendor.cmake)

# Configure core library
target_compile_definitions(${PROJECT_NAME}_core PUBLIC BASE_SUBCOMPONENT="${PROJECT_NAME}")
set(${PROJECT_NAME}_WARNING_FLAGS /bigobj /wd4189 /wd4068 /wd4324 /wd4100 /diagnostics:caret /W4 /permissive-)
set_property(TARGET ${PROJECT_NAME}_core PROPERTY COMPILE_WARNING_AS_ERROR ON)
target_compile_options(${PROJECT_NAME}_core PRIVATE ${${PROJECT_NAME}_WARNING_FLAGS} /WX)
target_compile_definitions(${PROJECT_NAME}_core PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS IMGUI_ENABLE_FREETYPE)
target_precompile_headers(${PROJECT_NAME}_core PRIVATE src/pch.hpp)
target_link_libraries(${PROJECT_NAME}_core PUBLIC base::common)
target_link_libraries(${PROJECT_NAME}_core PUBLIC base::imfont)
target_link_libraries(${PROJECT_NAME}_core PUBLIC base::rage)
# asjit owns the AngelScript build and re-exports it, so this is also what keeps the engine headers,
# the add-ons and AS_USE_NAMESPACE reaching menu_core now that vendor.cmake no longer includes them.
target_link_libraries(${PROJECT_NAME}_core PUBLIC base::asjit)

# Configure main module
set_target_properties(${PROJECT_NAME} PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/menu_bin")
set_property(TARGET ${PROJECT_NAME} PROPERTY COMPILE_WARNING_AS_ERROR ON)
target_compile_options(${PROJECT_NAME} PRIVATE ${${PROJECT_NAME}_WARNING_FLAGS})
# The precompiled header for the core target was built with AS_USE_NAMESPACE defined.
# Ensure the module target defines the same macro so the reused PCH is compatible
# and avoids C4651 (PCH macro mismatch) when compiling `dllmain.cpp`.
target_compile_definitions(${PROJECT_NAME} PRIVATE AS_USE_NAMESPACE AS_USE_STLNAMES=1 IMGUI_ENABLE_FREETYPE)
target_precompile_headers(${PROJECT_NAME} REUSE_FROM ${PROJECT_NAME}_core)

add_subdirectory(test)