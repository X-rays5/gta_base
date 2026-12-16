set(SDL_AUDIO OFF CACHE BOOL "Disable SDL audio support" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "Disable SDL camera support" FORCE)
set(SDL_HAPTIC OFF CACHE BOOL "Disable SDL haptic support" FORCE)
set(SDL_POWER OFF CACHE BOOL "Disable SDL power support" FORCE)
set(SDL_SENSOR OFF CACHE BOOL "Disable SDL sensor support" FORCE)
set(SDL_DIALOG OFF CACHE BOOL "Disable SDL dialog support" FORCE)
set(SDL_TRAY OFF CACHE BOOL "Disable SDL tray support" FORCE)
set(SDL_NOTIFICATION OFF CACHE BOOL "Disable SDL notification support" FORCE)

CPMAddPackage("gh:libsdl-org/SDL#release-3.4.16")

target_link_libraries(${PROJECT_NAME} PUBLIC SDL3::SDL3)