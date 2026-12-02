#pragma once

/**
 * @file StageTransformMapping.h
 * @brief Paired stage-axis/unit mapping for converted outer roots.
 *
 * Applies a fixed presentation basis to a complete local transform. Ordinary
 * children inherit it through the converted roots.
 *
 * Used by the stage converter and StageBridge to map root bases and origins from
 * the stage's up-axis and metres-per-unit into Godot's Y-up, metre-based coordinates.
 * The forward map is used for import and USD-driven node updates; its inverse
 * removes the display conversion before local node edits are written to USD.
 */

#include <godot_cpp/variant/transform3d.hpp>

namespace idtxflow::collab::xform
{
/// Convert outer-root placement between stage coordinates and Godot display coordinates.
class StageTransformMapping
{
  public:
    /// Build the fixed map for Y/Z stage axes (and nonstandard X-up support).
    /// Metres per unit uses the converter's 0.01 fallback for zero.
    StageTransformMapping(char up_axis, double meters_per_unit);

    /// Apply the fixed map to the basis and origin of a root's local transform.
    godot::Transform3D to_display(const godot::Transform3D& raw) const;
    /// Remove that same map before authoring, without inverting the edited transform.
    godot::Transform3D to_usd(const godot::Transform3D& display) const;

  private:
    godot::Basis basis_;
    godot::Basis inverse_;
};
} // namespace idtxflow::collab::xform
