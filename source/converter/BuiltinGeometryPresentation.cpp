#include "BuiltinGeometryPresentation.h"
#include <algorithm>
#include <godot_cpp/classes/node3d.hpp>
#include <idtxflow_godot/nodes/IUsdNode3D.h>
#include <pxr/usd/usdGeom/cone.h>
#include <pxr/usd/usdGeom/cylinder.h>
#include <pxr/usd/usdGeom/capsule.h>
#include <pxr/usd/usdGeom/tokens.h>

using namespace godot;

namespace idtxflow::converter::builtin
{
namespace
{
// The presentation rotation UsdGodotTypeConverter::toTransform bakes for a
// given spine axis: X -> rot_z(-90), Z -> rot_x(+90), Y/None -> identity.
// Kept aligned with the converter so load and collaboration agree.
// The mesh's local +Y must point along the positive USD shape axis.
Basis spine_axis_rotation(SpineAxis axis)
{
    switch (axis)
    {
    case SpineAxis::X:
        return Basis(Vector3(0, 0, 1), (real_t)Math::deg_to_rad(-90.0));
    case SpineAxis::Z:
        return Basis(Vector3(1, 0, 0), (real_t)Math::deg_to_rad(90.0));
    case SpineAxis::Y:
    case SpineAxis::None:
    default:
        return Basis();
    }
}
} // namespace

Basis apply_spine_axis(const Basis& basis, SpineAxis axis)
{
    if (axis == SpineAxis::Y || axis == SpineAxis::None) return basis;
    // Matches the converter: basis = basis * rot.
    // Mesh orientation follows the authored basis, including nonuniform scale.
    return basis * spine_axis_rotation(axis);
}

Basis strip_spine_axis(const Basis& basis, SpineAxis axis)
{
    if (axis == SpineAxis::Y || axis == SpineAxis::None) return basis;
    // Inverse of apply_spine_axis: basis * rot^-1 (transpose of the orthonormal rotation).
    // The inverse keeps mesh alignment out of the authored USD basis.
    return basis * spine_axis_rotation(axis).transposed();
}

SpineAxis spine_axis_for(const pxr::UsdPrim& prim, const Node3D* node)
{
    // Built-in Cone, Cylinder and Capsule visuals are imported via toTransform(matrix, axis),
    // with a baked spine-axis presentation rotation. Keep this in sync with
    // StageConverter's Cone/Cylinder/Capsule branches and UsdGodotTypeConverter::toTransform.
    //
    // Why the bake exists: USD's Cone/Cylinder/Capsule store their axis direction in
    // an `axis` attribute (x/y/z) with no matrix rotation, but Godot's CylinderMesh
    // and CapsuleMesh have a fixed Y spine, so the loader rotates the node basis to
    // compensate. This strip/re-apply is the exact inverse of that, so the two MUST
    // be enabled as a matched pair, gated on the same marked visual representations.
    // Plane uses resource orientation and does not carry this node-axis presentation.
    //
    // Schema identity also covers colliders, payload carriers and custom representations.
    // Only a marked built-in visual permits inversion of a node-axis rotation.
    if (!prim || !node) return SpineAxis::None;
    const Variant presentation = node->get_meta(IUsdNode3D::BUILTIN_SPINE_AXIS_META, false);
    if (presentation.get_type() != Variant::BOOL || !static_cast<bool>(presentation)) return SpineAxis::None;

    pxr::TfToken axis;
    if (prim.IsA<pxr::UsdGeomCone>())
        pxr::UsdGeomCone(prim).GetAxisAttr().Get(&axis);
    else if (prim.IsA<pxr::UsdGeomCylinder>())
        pxr::UsdGeomCylinder(prim).GetAxisAttr().Get(&axis);
    else if (prim.IsA<pxr::UsdGeomCapsule>())
        pxr::UsdGeomCapsule(prim).GetAxisAttr().Get(&axis);
    else
        return SpineAxis::None;

    if (axis == pxr::UsdGeomTokens->x) return SpineAxis::X;
    if (axis == pxr::UsdGeomTokens->z) return SpineAxis::Z;
    if (axis == pxr::UsdGeomTokens->y) return SpineAxis::Y;
    // GetAxisAttr().Get() returns the schema fallback (Z) when unauthored.
    // Invalid authored axis tokens cannot establish a supported presentation convention.
    return SpineAxis::None;
}

void configure(godot::BoxMesh& mesh, double size)
{
    mesh.set_size(godot::Vector3(size, size, size));
}
void configure(godot::CylinderMesh& mesh, double radius, double height, bool cone)
{
    mesh.set_top_radius(cone ? 0.0 : radius);
    mesh.set_bottom_radius(radius);
    mesh.set_height(height);
}
void configure(godot::SphereMesh& mesh, double radius)
{
    mesh.set_radius(std::max(radius, 1e-6));
    mesh.set_height(radius * 2.0);
}
void configure(godot::CapsuleMesh& mesh, double radius, double height)
{
    mesh.set_radius(std::max(radius, 1e-6));
    mesh.set_height(height + radius * 2.0);
}
void configure(godot::PlaneMesh& mesh, double width, double length, const pxr::TfToken& axis)
{
    mesh.set_size(godot::Vector2(width, length));
    mesh.set_orientation(axis == pxr::UsdGeomTokens->x   ? godot::PlaneMesh::FACE_X
                         : axis == pxr::UsdGeomTokens->y ? godot::PlaneMesh::FACE_Y
                                                         : godot::PlaneMesh::FACE_Z);
}
godot::Ref<godot::StandardMaterial3D> fallback_material(const pxr::VtArray<pxr::GfVec4f>& colors,
                                                        const pxr::TfToken& interpolation)
{
    godot::Ref<godot::StandardMaterial3D> material;
    material.instantiate();
    material->set_meta(fallback_meta, true);
    if (!colors.empty() && interpolation == pxr::UsdGeomTokens->constant)
    {
        const auto& c = colors[0];
        material->set_albedo(godot::Color(c[0], c[1], c[2], c[3]));
        material->set_transparency(c[3] < 1.0f ? godot::BaseMaterial3D::TRANSPARENCY_ALPHA
                                               : godot::BaseMaterial3D::TRANSPARENCY_DISABLED);
    }
    else
        material->set_flag(godot::BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
    return material;
}
} // namespace idtxflow::converter::builtin
