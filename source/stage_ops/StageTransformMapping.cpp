#include "StageTransformMapping.h"

namespace idtxflow::collab::xform
{
StageTransformMapping::StageTransformMapping(char up_axis, double meters_per_unit)
{
    using godot::Vector3;
    // Columns express the USD axes in Godot coordinates, without decomposing
    // the authored basis (which may contain reflection, nonuniform scale or shear).
    if (up_axis == 'Z')
        basis_ = godot::Basis(Vector3(1, 0, 0), Vector3(0, 0, -1), Vector3(0, 1, 0));
    else if (up_axis == 'X')
        basis_ = godot::Basis(Vector3(0, 1, 0), Vector3(-1, 0, 0), Vector3(0, 0, 1));
    const double units = meters_per_unit == 0.0 ? 0.01 : meters_per_unit;
    const real_t inverse_units = static_cast<real_t>(1.0 / units);
    // Invert the known rotation and uniform unit factor directly. A general
    // float matrix inverse loses unnecessary precision for millimetre stages.
    inverse_ = basis_.transposed().scaled(Vector3(inverse_units, inverse_units, inverse_units));
    const real_t display_units = static_cast<real_t>(units);
    basis_ = basis_.scaled(Vector3(display_units, display_units, display_units));
}

godot::Transform3D StageTransformMapping::to_display(const godot::Transform3D& raw) const
{
    return godot::Transform3D(basis_ * raw.basis, basis_.xform(raw.origin));
}

godot::Transform3D StageTransformMapping::to_usd(const godot::Transform3D& display) const
{
    return godot::Transform3D(inverse_ * display.basis, inverse_.xform(display.origin));
}
} // namespace idtxflow::collab::xform
