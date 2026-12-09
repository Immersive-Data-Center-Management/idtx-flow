#include "PayloadEditRouting.h"
#include "PayloadPlacement.h"
#include "StageBridge.h"
#include <idtxflow/stage_ops/PayloadPathMapping.h>
#include <idtxflow_godot/nodes/UsdStageNode3D.h>
#include <godot_cpp/core/object.hpp>
#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <vector>

namespace idtxflow::collab::payload
{
namespace
{
UsdStageNode3D* containing(UsdStageNode3D& carrier)
{
    if (!carrier.has_meta("USD_PAYLOAD_SELECTION") || carrier.is_queued_for_deletion()) return nullptr;
    const godot::Dictionary identity = carrier.get_meta("USD_PAYLOAD_ATTRIBUTES", godot::Dictionary());
    if (godot::String(identity.get("uri", "")) != carrier.get_stage_uri() ||
        godot::String(identity.get("holder", "")) != carrier.get_prim_path())
        return nullptr;
    for (auto* parent = carrier.get_parent(); parent; parent = parent->get_parent())
        if (auto* owner = godot::Object::cast_to<UsdStageNode3D>(parent))
        {
            if (carrier.get_stage_node() != owner || !owner->get_stage()) return nullptr;
            if (!owner->get_source_layer() || godot::String(identity.get("root", "")) !=
                                                  godot::String(owner->get_source_layer()->GetIdentifier().c_str()))
                return nullptr;
            auto* bridge = static_cast<StageBridge*>(owner->get_or_create_bridge());
            return bridge && bridge->indexed_node(carrier.get_prim_path().utf8().get_data()) == &carrier ? owner
                                                                                                         : nullptr;
        }
    return nullptr;
}
pxr::SdfPath selection(UsdStageNode3D& carrier)
{
    if (!carrier.get_conversion_root().IsEmpty()) return carrier.get_conversion_root();
    const godot::Dictionary data = carrier.get_meta("USD_PAYLOAD_SELECTION", godot::Dictionary());
    const godot::String target = data.get("override_target", "");
    return target.is_empty() ? pxr::SdfPath() : pxr::SdfPath(target.utf8().get_data());
}
bool transform_property(const pxr::SdfPath& path)
{
    return path.IsPropertyPath() && (path.GetName() == "xformOpOrder" || path.GetName().rfind("xformOp:", 0) == 0);
}
void project(const pxr::SdfLayerHandle& source, const pxr::SdfLayerHandle& destination,
             const stage_ops::PayloadPathMapping& mapping)
{
    if (!source || !destination || !destination->PermissionToEdit()) return;
    source->Traverse(mapping.holder, [&](const pxr::SdfPath& path) {
        if (!transform_property(path) || path.GetPrimPath() == mapping.holder) return;
        const auto target = mapping.to_source(path.GetPrimPath());
        if (target.IsEmpty()) return;
        if (pxr::SdfCreatePrimInLayer(destination, target))
            pxr::SdfCopySpec(source, path, destination, target.AppendProperty(path.GetNameToken()));
    });
}
} // namespace

ChildRoute child_route(UsdStageNode3D& owner, const pxr::SdfPath& path)
{
    auto* bridge = static_cast<StageBridge*>(owner.get_or_create_bridge());
    if (!bridge || !path.IsAbsolutePath() || !path.IsPrimPath()) return {};
    for (auto parent = path.GetParentPath(); parent.IsPrimPath(); parent = parent.GetParentPath())
        if (auto* carrier = godot::Object::cast_to<UsdStageNode3D>(bridge->indexed_node(parent.GetString()));
            carrier && containing(*carrier) == &owner)
            return {carrier->get_instance_id(),
                    stage_ops::PayloadPathMapping{selection(*carrier), parent}.to_source(path)};
    return {};
}

bool authoring_route(UsdStageNode3D& origin, const pxr::SdfPath& path, UsdStageNode3D*& owner, pxr::SdfPath& canonical)
{
    owner = &origin;
    canonical = path;
    while (owner->has_meta("USD_PAYLOAD_SELECTION"))
    {
        auto* outer = containing(*owner);
        if (!outer || !owner->get_stage()) return false;
        canonical = stage_ops::PayloadPathMapping{owner->get_conversion_root(),
                                                  pxr::SdfPath(owner->get_prim_path().utf8().get_data())}
                        .to_containing(canonical);
        if (canonical.IsEmpty()) return false;
        owner = outer;
    }
    return owner->get_stage() && owner->is_inside_tree() && !owner->is_queued_for_deletion();
}

void prepare_child_transforms(UsdStageNode3D& carrier, const pxr::UsdStageRefPtr& loaded,
                              const pxr::SdfPath& selected_root)
{
    auto* owner = containing(carrier);
    if (!owner || !loaded || selected_root.IsEmpty()) return;
    const stage_ops::PayloadPathMapping mapping{selected_root, pxr::SdfPath(carrier.get_prim_path().utf8().get_data())};
    project(owner->get_stage()->GetSessionLayer(), loaded->GetSessionLayer(), mapping);
    // Pending edits are prepared before this view becomes live; retain them for cached reconstruction too.
    std::string content;
    if (loaded->GetSessionLayer()->ExportToString(&content)) carrier.set_meta("USD_OVERRIDE_LAYER", content.c_str());
}

void retain_session_overlay(UsdStageNode3D& carrier)
{
    const auto stage = carrier.get_stage();
    if (!stage) return;
    std::string content;
    if (stage->GetSessionLayer()->ExportToString(&content)) carrier.set_meta("USD_OVERRIDE_LAYER", content.c_str());
}

void retain_child_transform(UsdStageNode3D& owner, const pxr::SdfPath& path)
{
    const auto stage = owner.get_stage();
    if (!stage) return;
    const auto overlay = pxr::SdfLayer::CreateAnonymous("payload_child_transforms");
    const godot::String previous = owner.get_meta("USD_OVERRIDE_LAYER", "");
    if (!previous.is_empty() && !overlay->ImportFromString(previous.utf8().get_data())) return;
    if (!pxr::SdfCreatePrimInLayer(overlay, path)) return;
    for (const auto* name: {"xformOp:transform", "xformOpOrder"})
    {
        const auto property = path.AppendProperty(pxr::TfToken(name));
        if (!pxr::SdfCopySpec(stage->GetSessionLayer(), property, overlay, property)) return;
    }
    std::string content;
    if (overlay->ExportToString(&content)) owner.set_meta("USD_OVERRIDE_LAYER", content.c_str());
}

void refresh_child_transforms(UsdStageNode3D& carrier)
{
    const auto stage = carrier.get_stage();
    const auto selected = carrier.get_conversion_root();
    if (!stage || selected.IsEmpty()) return;
    std::vector<pxr::SdfPath> paths;
    stage->GetSessionLayer()->Traverse(selected, [&](const pxr::SdfPath& path) {
        if (path.IsPropertyPath() && path.GetName() == "xformOpOrder" && path.GetPrimPath() != selected)
            paths.push_back(path.GetPrimPath());
    });
    const auto id = carrier.get_instance_id();
    PresentationScope scope;
    for (const auto& path: paths)
    {
        auto* current = godot::Object::cast_to<UsdStageNode3D>(godot::ObjectDB::get_instance(id));
        if (!current || current->get_stage() != stage) return;
        auto* bridge = current->get_or_create_bridge();
        net::model::PrimEdit edit;
        if (bridge && bridge->read_prim(path.GetString(), edit))
            bridge->author_edit(edit, net::ports::EditOrigin::External);
    }
}
} // namespace idtxflow::collab::payload
