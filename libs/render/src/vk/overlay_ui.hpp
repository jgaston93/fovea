#pragma once

#include "fovea/render/renderer.hpp"

namespace fovea {

// The overlay's widgets, between ImGui::NewFrame and ImGui::Render.
void build_overlay_ui(const OverlayContent& content);

// The observer's label alone (D-071), as build_overlay_ui draws it.
void build_observer_label(const char* label);

}  // namespace fovea
