// Dear ImGui build settings for the loader. The loader draws in the game's own ImGui context (the game is built
// with Dear ImGui 1.92.9, docking branch), so nothing here may change a struct's layout: only asserts and the
// Windows helper functions (the game's context already has its own) are left out.
#pragma once
#define IM_ASSERT(_EXPR) ((void)0)
#define IMGUI_DISABLE_WIN32_FUNCTIONS
#define IMGUI_DISABLE_DEMO_WINDOWS
