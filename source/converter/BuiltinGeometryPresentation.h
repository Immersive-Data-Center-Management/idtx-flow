#pragma once

/**
 * @file BuiltinGeometryPresentation.h
 * @brief Shared Godot mesh and fallback-material rules for built-in USD geometry.
 *
 * Used by UsdGodotStageConverter during initial conversion and by
 * StageAttributeController when refreshing existing nodes, so both apply the
 * same dimension, orientation and colour rules. Payload placement and stage editing
 * share the marked-visual axis correction here. Does not author USD or send edits.
 */

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/plane_mesh.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>

namespace godot
{
class Node3D;
}
PXR_NAMESPACE_OPEN_SCOPE
class UsdPrim;
PXR_NAMESPACE_CLOSE_SCOPE

namespace idtxflow::converter::builtin
{
/// The spine axis a USD Cone/Cylinder/Capsule "grows" along. Mirrors the load-time
/// bake in UsdGodotTypeConverter::toTransform: the converter post-rotates the
/// Godot basis so the mesh's local +Y points along the authored USD axis, because these Godot primitive
/// meshes are Y-spined while USD's default is Z but authored prims may
/// pick X or Y. This enum lets the collaboration path invert that same bake.
/// Collaboration applies this correction only to marked built-in visuals.
/// None denotes no built-in spine-axis correction.
enum class SpineAxis
{
    None,
    X,
    Y,
    Z
};

/// Re-apply the load-time spine-axis rotation to a Godot basis (the presentation
/// rotation UsdGodotTypeConverter::toTransform bakes in). Identity for Y/None.
/// Used on inbound: the wire/USD basis is raw (unrotated), and the live
/// Godot node must carry the presentation rotation to match the imported prim.
godot::Basis apply_spine_axis(const godot::Basis& basis, SpineAxis axis);

/// Strip the load-time spine-axis rotation from a Godot basis (inverse of
/// apply_spine_axis). Identity for Y/None. Used on outbound / before authoring
/// to USD: the Godot node basis carries the presentation rotation, which must
/// be removed so USD stores the raw (unrotated) orientation.
godot::Basis strip_spine_axis(const godot::Basis& basis, SpineAxis axis);

/// Identify the geometry-axis correction only for marked built-in visual representations.
SpineAxis spine_axis_for(const pxr::UsdPrim& prim, const godot::Node3D* node);

/// Marker identifying converter fallback materials; explicit/user materials are never refreshed.
inline constexpr const char* fallback_meta = "USD_BUILTIN_FALLBACK_MATERIAL";
/// Configure a detached mesh using the same rules for initial conversion and authoritative refresh.
void configure(godot::BoxMesh& mesh, double size);
/// Set both cylinder radii, or a zero top radius for a cone.
void configure(godot::CylinderMesh& mesh, double radius, double height, bool cone);
/// Preserve the converter's minimum radius protection and diameter-based height.
void configure(godot::SphereMesh& mesh, double radius);
/// USD capsule height excludes the two hemispherical caps.
void configure(godot::CapsuleMesh& mesh, double radius, double height);
/// Plane orientation belongs to the resource rather than the node transform.
void configure(godot::PlaneMesh& mesh, double width, double length, const pxr::TfToken& axis);
/// Create the constant display-colour/opacity fallback used when material conversion has no result.
godot::Ref<godot::StandardMaterial3D> fallback_material(const pxr::VtArray<pxr::GfVec4f>& colors,
                                                        const pxr::TfToken& interpolation);
} // namespace idtxflow::converter::builtin
