#pragma once

/**
 * @file PayloadEditRouting.h
 * @brief Route edits between separately converted payload views and their containing stage.
 *
 * Payload views retain source prim paths, while authored edits address an
 * instance in the containing stage. For @asset.usda@</Root/Cube> on /World/Item,
 * the selected root maps onto /World/Item; descendants retain their relative suffix.
 *
 * This Godot adapter validates live holder ownership, maps paths across nested
 * payload boundaries through PayloadPathMapping, and retains view overrides
 * for loading and reconstruction.
 *
 * StageBridge handles checked authoring, display conversion and change reporting.
 */
#include <cstdint>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
class UsdStageNode3D;

namespace idtxflow::collab::payload
{
/// One boundary identified by ObjectID; resolve it again after any USD/Godot callback.
struct ChildRoute
{
    uint64_t carrier_id = 0;
    pxr::SdfPath source_path;
};
/// Find the nearest indexed payload holder strictly above a containing-stage path.
ChildRoute child_route(UsdStageNode3D& owner, const pxr::SdfPath& path);
/// Climb valid selected-view boundaries to the stage owning authoring policy. False rejects stale ownership.
bool authoring_route(UsdStageNode3D& origin, const pxr::SdfPath& path, UsdStageNode3D*& owner, pxr::SdfPath& canonical);
/// Mirror current containing-session transform opinions into an accepted load result, before conversion.
void prepare_child_transforms(UsdStageNode3D& carrier, const pxr::UsdStageRefPtr& loaded,
                              const pxr::SdfPath& selected_root);
/// Store the complete session layer as a reconstruction overlay; does not overwrite source USD.
void retain_session_overlay(UsdStageNode3D& carrier);
/// Retain only this canonical child transform, without snapshotting unrelated containing-stage activity.
void retain_child_transform(UsdStageNode3D& owner, const pxr::SdfPath& path);
/// Refresh cached representations from the newly prepared live view without broadcasting.
void refresh_child_transforms(UsdStageNode3D& carrier);
} // namespace idtxflow::collab::payload
