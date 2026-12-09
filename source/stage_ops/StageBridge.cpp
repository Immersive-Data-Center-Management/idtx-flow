#include "StageBridge.h"

#include <cmath>
#include <algorithm>
#include <vector>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/core/object.hpp>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/tf/weakPtr.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/changeBlock.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/payload.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/sdf/valueTypeName.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primDefinition.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/metrics.h>

#include <idtxflow/resolver/UsdAssetPath.h>
#include <idtxflow/stage_ops/AttributeCodec.h>
#include <idtxflow_godot/nodes/IUsdNode3D.h>
#include <idtxflow_godot/nodes/UsdStageNode3D.h>

#include "TransformCodec.h"
#include "converter/BuiltinGeometryPresentation.h"
#include "PayloadPlacement.h"
#include "PayloadAttributes.h"
#include "PayloadEditRouting.h"
#include "StageActivityController.h"
#include "StageAttributeController.h"

namespace gbuiltin = idtxflow::converter::builtin;
namespace gxform = idtxflow::collab::xform;
namespace gpayload = idtxflow::collab::payload;

using namespace godot;

namespace idtxflow
{
namespace collab
{
namespace
{
// Godot Transform3D -> USD GfMatrix4d.
//
// The engine transform is first laid out as a wire matrix (row-major: Godot
// Basis column i -> wire row i, translation in the last row) via the shared
// transform codec, then copied directly into GfMatrix4d. Protocol cells already
// use USD row-vector math; the engine adapter owns the transpose.
pxr::GfMatrix4d transform_to_gfmatrix(const Transform3D& t)
{
    net::model::PrimEdit e;
    gxform::transform_to_prim_edit(std::string(), t, e);
    const auto& u = e.matrix.m;
    pxr::GfMatrix4d m(1.0);
    m[0][0] = u[0];
    m[0][1] = u[1];
    m[0][2] = u[2];
    m[0][3] = u[3];
    m[1][0] = u[4];
    m[1][1] = u[5];
    m[1][2] = u[6];
    m[1][3] = u[7];
    m[2][0] = u[8];
    m[2][1] = u[9];
    m[2][2] = u[10];
    m[2][3] = u[11];
    m[3][0] = u[12];
    m[3][1] = u[13];
    m[3][2] = u[14];
    m[3][3] = u[15];
    return m;
}

// USD GfMatrix4d -> Godot Transform3D (raw local transform).
//
// USD basis rows become Godot basis columns because Godot and USD use opposite vector conventions.
Transform3D gfmatrix_to_transform(const pxr::GfMatrix4d& m)
{
    Basis basis(Vector3((real_t)m[0][0], (real_t)m[0][1], (real_t)m[0][2]),
                Vector3((real_t)m[1][0], (real_t)m[1][1], (real_t)m[1][2]),
                Vector3((real_t)m[2][0], (real_t)m[2][1], (real_t)m[2][2]));
    Vector3 origin((real_t)m[3][0], (real_t)m[3][1], (real_t)m[3][2]);
    return Transform3D(basis, origin);
}

// Readback uses the wire convention on both sides, without primitive presentation rotations.
bool same_matrix(const net::model::Mat4& left, const net::model::Mat4& right)
{
    for (size_t index = 0; index < left.m.size(); ++index)
        if (!(std::abs(left.m[index] - right.m[index]) <= 1e-9)) return false;
    return true;
}

} // namespace

StageBridge::StageBridge(UsdStageNode3D* stage_node, pxr::UsdStageRefPtr stage, EditTarget edit_target)
    : stage_node_(stage_node),
      stage_(std::move(stage)),
      edit_target_(edit_target)
{
}

StageBridge::~StageBridge()
{
    dispatch_state_->alive = false;
    ++dispatch_state_->sink_revision;
    revoke_listener();
}

Node3D* StageBridge::indexed_node(const std::string& path) const
{
    const auto found = tracked_.find(path);
    if (found == tracked_.end() || !stage_node_) return nullptr;
    auto* node = Object::cast_to<Node3D>(ObjectDB::get_instance(found->second.node_id));
    const auto* usd = IUsdNode3D::from_node(node);
    if (!node || node->is_queued_for_deletion() || !usd || usd->get_stage_node() != stage_node_ ||
        std::string(usd->get_prim_path().utf8().get_data()) != path)
        return nullptr;
    for (auto* parent = node->get_parent(); parent; parent = parent->get_parent())
        if (auto* owner = Object::cast_to<UsdStageNode3D>(parent)) return owner == stage_node_ ? node : nullptr;
    return nullptr;
}

Transform3D StageBridge::raw_transform_from_display(const std::string& path, const Transform3D& display) const
{
    if (!stage_node_) return display;
    const auto route = gpayload::child_route(*stage_node_, pxr::SdfPath(path));
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id));
        carrier && !route.source_path.IsEmpty())
        if (auto* bridge = static_cast<StageBridge*>(carrier->get_or_create_bridge()))
            return bridge->raw_transform_from_display(route.source_path.GetString(), display);
    auto* node = stage_node_->find_prim_node(String(path.c_str()));
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(node);
        carrier && gpayload::is_builtin_payload_carrier(*carrier))
        return gpayload::payload_from_display(*carrier, display);
    auto raw = root_mapping_for(node).to_usd(display);
    raw.basis = gbuiltin::strip_spine_axis(raw.basis, spine_axis_for(path, node));
    return raw;
}

void StageBridge::build_index()
{
    auto previous = std::move(tracked_);
    tracked_.clear();
    if (!stage_node_)
    {
        return;
    }

    std::vector<Node*> stack;
    stack.push_back(stage_node_);
    while (!stack.empty())
    {
        Node* n = stack.back();
        stack.pop_back();

        for (int i = 0; i < n->get_child_count(); ++i)
        {
            Node* child = n->get_child(i);

            // A nested UsdStageNode3D is a reference/payload sub-stage with its own stage
            // and child-relative paths. Track the sub-stage node itself (it is an
            // asset holder in THIS stage, so moving it as a whole syncs), but do
            // not descend into its subtree.
            const bool is_sub_stage = (Object::cast_to<UsdStageNode3D>(child) != nullptr);
            if (!is_sub_stage) stack.push_back(child);

            IUsdNode3D* usd = IUsdNode3D::from_node(child);
            if (!usd) continue;
            Node3D* n3d = Object::cast_to<Node3D>(child);
            if (!n3d) continue;
            const String prim_path = usd->get_prim_path();
            if (prim_path.is_empty()) continue;

            // The internal payload root carries presentation; its holder broadcasts placement.
            // Ordinary roots, including defaultPrim, participate in transform synchronization.
            if (is_payload_view_root(std::string(prim_path.utf8().get_data()))) continue;

            Tracked t;
            t.node_id = n3d->get_instance_id();
            const std::string key(prim_path.utf8().get_data());
            const auto old = previous.find(key);
            if (old != previous.end() && old->second.node_id == t.node_id && old->second.has_observation)
            {
                t.observed = old->second.observed;
                t.has_observation = old->second.has_observation;
            }
            else
            {
                net::model::PrimEdit initial;
                t.has_observation = read_prim(key, initial);
                if (t.has_observation) t.observed = initial.matrix;
            }
            tracked_[key] = t;
        }
    }

    IDTX_LOG(IDTX_DEBUG, "Indexed {} transformable prim node(s)", tracked_.size());
    register_listener();
}

void StageBridge::register_listener()
{
    if (listening_ || !stage_) return;
    notice_key_ = pxr::TfNotice::Register(pxr::TfCreateWeakPtr(this), &StageBridge::_on_objects_changed,
                                          pxr::UsdStageWeakPtr(stage_));
    listening_ = true;
    IDTX_LOG(IDTX_INFO, "TfNotice listener registered on stage");
}

void StageBridge::revoke_listener()
{
    if (!listening_) return;
    pxr::TfNotice::Revoke(notice_key_);
    listening_ = false;
}

void StageBridge::_on_objects_changed(const pxr::UsdNotice::ObjectsChanged& notice,
                                      const pxr::UsdStageWeakPtr& /*sender*/)
{
    // Ignore notices arriving while the stage is being released.
    if (!stage_ || !stage_->GetRootLayer()) return;
    // CollabEngine decides whether a change can be sent. Collect notices during
    // our own writes so Godot node updates and raw transform reads use the
    // completed USD state.
    const auto state = dispatch_state_;
    auto observe = [&](const pxr::SdfPath& path) {
        const pxr::SdfPath prim_path = path.IsPropertyPath() ? path.GetPrimPath() : path;
        if (prim_path.IsPrimPath()) pending_transforms_.insert(prim_path.GetString());
        if (path.IsPropertyPath())
        {
            const auto name = path.GetName();
            if (name != "xformOpOrder" && name.rfind("xformOp:", 0) != 0)
                pending_attributes_[prim_path.GetString()].insert(name);
        }
    };
    // Copy notice paths because the notice is temporary and can arrive
    // before a transform write has finished.
    for (const pxr::SdfPath& path: notice.GetResyncedPaths())
    {
        if (path.IsPrimPath()) pending_resyncs_.insert(path);
        observe(path);
    }
    for (const pxr::SdfPath& path: notice.GetChangedInfoOnlyPaths())
        observe(path);
    if (state->authoring) return;

    std::vector<ObservedEdit> edits;
    {
        AuthoringScope scope(state);
        edits = finish_changes();
        if (!state->alive) return;
    }
    dispatch_changes(edits);
}

void StageBridge::reconcile_structural(const std::set<pxr::SdfPath>& paths)
{
    if (!stage_node_ || !stage_) return;
    const auto state = dispatch_state_;

    // Missing active representations are converted; retained content keeps its runtime settings.
    for (const pxr::SdfPath& prim_path: paths)
    {
        if (!prim_path.IsPrimPath()) continue;
        const std::string key = prim_path.GetString();
        if (gpayload::child_route(*stage_node_, prim_path).carrier_id) continue;
        pxr::UsdPrim prim = stage_->GetPrimAtPath(prim_path);
        if (prim && prim.IsActive() && !stage_node_->find_prim_node(String(key.c_str())))
        {
            stage_node_->convert_prim_subtree(String(key.c_str()));
            if (!state->alive) return;
            // An asynchronous carrier's temporary transform is initialization, not a local placement edit.
            flush_transform_notifications(key);
        }
        if (!state->alive) return;
    }
    stage_node_->get_activity_controller().reconcile();
}

void StageBridge::flush_transform_notifications(const std::string& prim_path)
{
    if (!stage_node_) return;
    const auto state = dispatch_state_;
    std::vector<uint64_t> node_ids;
    const pxr::SdfPath root(prim_path);
    for (const auto& item: tracked_)
        if (pxr::SdfPath(item.first).HasPrefix(root)) node_ids.push_back(item.second.node_id);
    // Internal payload roots are deliberately absent from the broadcast index.
    if (tracked_.find(prim_path) == tracked_.end())
        if (Node3D* node = stage_node_->find_prim_node(String(prim_path.c_str())))
            node_ids.push_back(node->get_instance_id());
    for (uint64_t id: node_ids)
    {
        Node3D* node = Object::cast_to<Node3D>(ObjectDB::get_instance(id));
        if (!node || !node->is_inside_tree()) continue;
        UsdStageNode3D* owner = nullptr;
        for (Node* parent = node->get_parent(); parent; parent = parent->get_parent())
        {
            owner = Object::cast_to<UsdStageNode3D>(parent);
            if (owner) break;
        }
        if (owner != stage_node_) continue;
        node->force_update_transform();
        if (!state->alive) return;
    }
}

std::vector<StageBridge::ObservedEdit> StageBridge::finish_changes()
{
    const auto state = dispatch_state_;
    while (!pending_resyncs_.empty())
    {
        std::set<pxr::SdfPath> paths;
        paths.swap(pending_resyncs_);
        reconcile_structural(paths);
        if (!state->alive) return {};
        for (auto it = inactive_attributes_.begin(); it != inactive_attributes_.end();)
        {
            const auto prim = stage_->GetPrimAtPath(pxr::SdfPath(it->first));
            if (prim && prim.IsActive())
            {
                pending_attributes_[it->first].insert(it->second.begin(), it->second.end());
                it = inactive_attributes_.erase(it);
            }
            else
                ++it;
        }
    }

    std::map<std::string, std::set<std::string>> attributes;
    attributes.swap(pending_attributes_);
    for (const auto& [path, names]: attributes)
    {
        refresh_attributes(path, names);
        if (!state->alive) return {};
    }

    // One authored Set can emit several paths within a single notice (the attribute
    // path and its prim path) and USD may follow with a second info-only notice.
    // Group those paths by prim and compare with its last recorded transform
    // so repeated notices for the same value do not produce repeated reports.
    std::set<std::string> paths;
    paths.swap(pending_transforms_);
    std::vector<ObservedEdit> edits;
    for (const std::string& path: paths)
    {
        net::model::PrimEdit edit;
        if (!read_prim(path, edit)) continue;
        auto tracked = tracked_.find(path);
        if (tracked == tracked_.end()) continue;
        const bool changed = tracked->second.has_observation && !same_matrix(tracked->second.observed, edit.matrix);
        tracked->second.observed = edit.matrix;
        tracked->second.has_observation = true;
        if (stage_node_)
        {
            Node3D* node = stage_node_->find_prim_node(String(path.c_str()));
            if (node && node->get_instance_id() == tracked->second.node_id)
                stage_node_->get_activity_controller().confirm_node(node, true);
        }
        if (changed && stage_node_ && stage_node_->get_activity_controller().allows_local(String(path.c_str())) &&
            transform_editability(path) == net::ports::TransformEditability::Editable)
            edits.push_back({std::move(edit), tracked->second.node_id});
    }
    return edits;
}

void StageBridge::dispatch_changes(const std::vector<ObservedEdit>& edits)
{
    const auto state = dispatch_state_;
    const uint64_t revision = state->sink_revision;
    const OnChanged sink = on_changed_;
    if (!sink) return;
    // A callback can destroy this bridge or install a different callback.
    for (const auto& edit: edits)
    {
        if (!state->alive || state->sink_revision != revision) return;
        if (!stage_node_ || !stage_node_->get_activity_controller().allows_local(String(edit.edit.prim_path.c_str())))
            continue;
        if (transform_editability(edit.edit.prim_path) != net::ports::TransformEditability::Editable) continue;
        Node3D* node = stage_node_->find_prim_node(String(edit.edit.prim_path.c_str()));
        IUsdNode3D* usd = IUsdNode3D::from_node(node);
        if (!node || node->is_queued_for_deletion() || node->get_instance_id() != edit.node_id || !usd ||
            usd->get_stage_node() != stage_node_)
            continue;
        sink(edit.edit);
    }
}

bool StageBridge::read_prim(const std::string& prim_path, net::model::PrimEdit& out) const
{
    if (stage_node_)
    {
        const auto route = gpayload::child_route(*stage_node_, pxr::SdfPath(prim_path));
        if (route.carrier_id)
        {
            const auto layer =
                edit_target_ == EditTarget::RootLayer ? stage_->GetRootLayer() : stage_->GetSessionLayer();
            pxr::GfMatrix4d matrix;
            if (const auto attr = layer->GetAttributeAtPath(
                    pxr::SdfPath(prim_path).AppendProperty(pxr::TfToken("xformOp:transform")));
                attr && attr->GetDefaultValue().IsHolding<pxr::GfMatrix4d>())
            {
                matrix = attr->GetDefaultValue().UncheckedGet<pxr::GfMatrix4d>();
                gxform::transform_to_prim_edit(prim_path, gfmatrix_to_transform(matrix), out);
                return true;
            }
            auto* carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id));
            auto* bridge = carrier ? carrier->get_or_create_bridge() : nullptr;
            if (!bridge || route.source_path.IsEmpty() || !bridge->read_prim(route.source_path.GetString(), out))
                return false;
            out.prim_path = prim_path;
            return true;
        }
    }
    Transform3D xform;
    if (!read_prim_transform(prim_path, xform)) return false;
    gxform::transform_to_prim_edit(prim_path, xform, out);
    return true;
}

void StageBridge::author_edit(const net::model::PrimEdit& edit, net::ports::EditOrigin origin)
{
    const auto state = dispatch_state_;
    // Node notifications can call back into authoring while an edit is still
    // running. Ignore those nested calls until the current edit finishes.
    if (state->authoring) return;
    // Keep our own USD and Godot updates from starting another edit. Both origins
    // collect notices until the write finishes. Local reports changed transforms;
    // External updates the recorded values without reporting them. The per-kind
    // helpers below do not control this guard.
    const bool external = (origin == net::ports::EditOrigin::External);
    if (edit.kind == net::model::PrimEdit::Kind::Transform && stage_node_ &&
        gpayload::child_route(*stage_node_, pxr::SdfPath(edit.prim_path)).carrier_id)
    {
        const auto route = gpayload::child_route(*stage_node_, pxr::SdfPath(edit.prim_path));
        const auto revision = state->sink_revision;
        bool changed = false;
        net::model::PrimEdit reported;
        {
            AuthoringScope scope(state);
            changed = author_payload_child_transform(edit, external);
            if (!state->alive) return;
            finish_changes();
            if (!state->alive) return;
            if (changed) changed = read_prim(edit.prim_path, reported);
        }
        // Only this containing bridge reports the completed raw value. View writes are External.
        const auto current = gpayload::child_route(*stage_node_, pxr::SdfPath(edit.prim_path));
        if (state->sink_revision != revision || current.carrier_id != route.carrier_id ||
            current.source_path != route.source_path)
            return;
        const auto sink = on_changed_;
        if (!external && changed && sink &&
            transform_editability(edit.prim_path) == net::ports::TransformEditability::Editable)
            sink(reported);
        return;
    }

    if (!external && edit.kind == net::model::PrimEdit::Kind::Transform &&
        (!stage_node_ || !stage_node_->get_activity_controller().allows_local(String(edit.prim_path.c_str()))))
    {
        if (stage_node_)
            stage_node_->get_activity_controller().reject_node(
                stage_node_->find_prim_node(String(edit.prim_path.c_str())));
        return;
    }
    if (!external && edit.kind == net::model::PrimEdit::Kind::Transform)
    {
        const auto capability = transform_editability(edit.prim_path);
        if (capability != net::ports::TransformEditability::Editable)
        {
            if (capability == net::ports::TransformEditability::Unsupported && stage_node_)
                stage_node_->get_activity_controller().reject_node(
                    stage_node_->find_prim_node(String(edit.prim_path.c_str())));
            return;
        }
    }
    std::vector<ObservedEdit> edits;
    {
        AuthoringScope scope(state);
        switch (edit.kind)
        {
        case net::model::PrimEdit::Kind::Transform:
            author_transform(edit, external);
            break;
        case net::model::PrimEdit::Kind::CreatePrim:
            author_create(edit);
            break;
        case net::model::PrimEdit::Kind::SetActive:
            author_set_active(edit);
            break;
        case net::model::PrimEdit::Kind::SetAttributes:
            author_attributes(edit);
            break;
        }
        if (!state->alive) return;
        edits = finish_changes();
        if (!state->alive) return;
    }
    // Remember external values for later comparisons without reporting them as local changes.
    if (!external) dispatch_changes(edits);
}

bool StageBridge::write_sparse_transform(const std::string& text, const Transform3D& raw)
{
    const auto layer = edit_target_ == EditTarget::RootLayer ? stage_->GetRootLayer() : stage_->GetSessionLayer();
    if (!layer || !layer->PermissionToEdit()) return false;
    const pxr::SdfPath path(text);
    const auto matrix_path = path.AppendProperty(pxr::TfToken("xformOp:transform"));
    const auto order_path = path.AppendProperty(pxr::TfToken("xformOpOrder"));
    auto matrix = layer->GetAttributeAtPath(matrix_path);
    auto order = layer->GetAttributeAtPath(order_path);
    if ((matrix && matrix->GetTypeName() != pxr::SdfValueTypeNames->Matrix4d) ||
        (order && order->GetTypeName() != pxr::SdfValueTypeNames->TokenArray) ||
        layer->GetRelationshipAtPath(matrix_path) || layer->GetRelationshipAtPath(order_path))
        return false;
    const pxr::SdfChangeBlock block;
    const auto spec = pxr::SdfCreatePrimInLayer(layer, path);
    if (!spec) return false;
    if (!matrix) matrix = pxr::SdfAttributeSpec::New(spec, "xformOp:transform", pxr::SdfValueTypeNames->Matrix4d);
    if (!order)
        order = pxr::SdfAttributeSpec::New(spec, "xformOpOrder", pxr::SdfValueTypeNames->TokenArray,
                                           pxr::SdfVariabilityUniform);
    return matrix && order && matrix->SetDefaultValue(pxr::VtValue(transform_to_gfmatrix(raw))) &&
           order->SetDefaultValue(pxr::VtValue(pxr::VtTokenArray{pxr::TfToken("xformOp:transform")}));
}

bool StageBridge::can_project_transform(const std::string& path) const
{
    if (!stage_ || !stage_node_) return false;
    const auto layer = edit_target_ == EditTarget::RootLayer ? stage_->GetRootLayer() : stage_->GetSessionLayer();
    if (!layer || !layer->PermissionToEdit()) return false;
    const pxr::SdfPath usd_path(path);
    const auto matrix_path = usd_path.AppendProperty(pxr::TfToken("xformOp:transform"));
    const auto order_path = usd_path.AppendProperty(pxr::TfToken("xformOpOrder"));
    const auto matrix = layer->GetAttributeAtPath(matrix_path);
    const auto order = layer->GetAttributeAtPath(order_path);
    if ((matrix && matrix->GetTypeName() != pxr::SdfValueTypeNames->Matrix4d) ||
        (order && order->GetTypeName() != pxr::SdfValueTypeNames->TokenArray) ||
        layer->GetRelationshipAtPath(matrix_path) || layer->GetRelationshipAtPath(order_path))
        return false;
    const auto route = gpayload::child_route(*stage_node_, usd_path);
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id)))
    {
        auto* bridge = static_cast<StageBridge*>(carrier->get_or_create_bridge());
        return bridge && !route.source_path.IsEmpty() && bridge->can_project_transform(route.source_path.GetString());
    }
    const auto prim = stage_->GetPrimAtPath(usd_path);
    if (!prim || !prim.IsActive() || prim.IsInstanceProxy() || prim.IsInPrototype()) return false;
    if (prim.GetRelationship(pxr::TfToken("xformOp:transform")) || prim.GetRelationship(pxr::TfToken("xformOpOrder")))
        return false;
    const auto composed_matrix = prim.GetAttribute(pxr::TfToken("xformOp:transform"));
    const auto composed_order = prim.GetAttribute(pxr::TfToken("xformOpOrder"));
    return (!composed_matrix || composed_matrix.GetTypeName() == pxr::SdfValueTypeNames->Matrix4d) &&
           (!composed_order || composed_order.GetTypeName() == pxr::SdfValueTypeNames->TokenArray);
}

void StageBridge::project_transform(const net::model::PrimEdit& edit)
{
    if (!stage_node_ || dispatch_state_->authoring) return;
    if (gpayload::child_route(*stage_node_, pxr::SdfPath(edit.prim_path)).carrier_id)
    {
        author_edit(edit, net::ports::EditOrigin::External);
        return;
    }
    const auto state = dispatch_state_;
    AuthoringScope scope(state);
    // Replace the complete composed local stack in this projection, matching the outer override.
    if (!write_sparse_transform(edit.prim_path, gxform::prim_edit_to_transform(edit)) || !state->alive) return;
    author_transform(edit, true);
    if (state->alive) finish_changes();
}

bool StageBridge::author_payload_child_transform(const net::model::PrimEdit& edit, bool external)
{
    const auto state = dispatch_state_;
    const auto route = gpayload::child_route(*stage_node_, pxr::SdfPath(edit.prim_path));
    auto* carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id));
    if (!carrier) return false;
    const auto view = carrier->get_stage();
    auto* nested = static_cast<StageBridge*>(carrier->get_or_create_bridge());
    if (!external && (!nested || route.source_path.IsEmpty() ||
                      transform_editability(edit.prim_path) != net::ports::TransformEditability::Editable ||
                      !can_project_transform(edit.prim_path)))
    {
        reject_routed_transform(edit.prim_path);
        return false;
    }
    const auto raw = external ? gxform::prim_edit_to_transform(edit)
                              : raw_transform_from_display(edit.prim_path, gxform::prim_edit_to_transform(edit));
    net::model::PrimEdit previous;
    const auto next = gxform::transform_to_prim_edit(edit.prim_path, raw);
    const bool changed = !read_prim(edit.prim_path, previous) || !same_matrix(previous.matrix, next.matrix);
    if (!external && !changed) return false;
    if (!write_sparse_transform(edit.prim_path, raw))
    {
        // Reject in the representation's owning stage, not at a nonexistent outer node.
        if (!external && nested) nested->reject_routed_transform(route.source_path.GetString());
        return false;
    }
    if (!state->alive) return false;
    // The containing stage is authoritative, including when its cached children are rebuilt.
    gpayload::retain_child_transform(*stage_node_, pxr::SdfPath(edit.prim_path));
    carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id));
    const auto current = gpayload::child_route(*stage_node_, pxr::SdfPath(edit.prim_path));
    if (!carrier || carrier->get_stage() != view || current.carrier_id != route.carrier_id ||
        current.source_path != route.source_path)
        return false;
    nested = static_cast<StageBridge*>(carrier->get_or_create_bridge());
    if (nested && !route.source_path.IsEmpty())
    {
        auto projected = next;
        projected.prim_path = route.source_path.GetString();
        gpayload::PresentationScope scope;
        nested->project_transform(projected);
        if (!state->alive) return false;
        carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id));
        if (carrier) gpayload::retain_session_overlay(*carrier);
    }
    // Unloaded views receive these outer opinions through the accepted load-result hook.
    return changed;
}

void StageBridge::reject_routed_transform(const std::string& path)
{
    if (!stage_node_) return;
    const auto route = gpayload::child_route(*stage_node_, pxr::SdfPath(path));
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id)))
    {
        if (auto* bridge = static_cast<StageBridge*>(carrier->get_or_create_bridge()))
            bridge->reject_routed_transform(route.source_path.GetString());
        return;
    }
    stage_node_->get_activity_controller().reject_node(stage_node_->find_prim_node(String(path.c_str())));
}

void StageBridge::author_transform(const net::model::PrimEdit& edit, bool external)
{
    const auto state = dispatch_state_;
    // A pruned descendant has no UsdPrim, but its authoritative state must survive ancestor restoration.
    if (external && stage_ && stage_node_ && !stage_->GetPrimAtPath(pxr::SdfPath(edit.prim_path)) &&
        String(stage_node_->get_activity_controller().query(String(edit.prim_path.c_str()), false)["status"]) ==
            "ancestor_blocked")
    {
        const auto layer = edit_target_ == EditTarget::RootLayer ? stage_->GetRootLayer() : stage_->GetSessionLayer();
        const pxr::SdfPath path(edit.prim_path);
        const Transform3D raw = gxform::prim_edit_to_transform(edit);
        bool authored = false;
        {
            const pxr::SdfChangeBlock block;
            const auto spec = pxr::SdfCreatePrimInLayer(layer, path);
            if (!spec) return;
            auto matrix = layer->GetAttributeAtPath(path.AppendProperty(pxr::TfToken("xformOp:transform")));
            if (!matrix)
                matrix = pxr::SdfAttributeSpec::New(spec, "xformOp:transform", pxr::SdfValueTypeNames->Matrix4d);
            auto order = layer->GetAttributeAtPath(path.AppendProperty(pxr::TfToken("xformOpOrder")));
            if (!order)
                order = pxr::SdfAttributeSpec::New(spec, "xformOpOrder", pxr::SdfValueTypeNames->TokenArray,
                                                   pxr::SdfVariabilityUniform);
            authored = matrix && order && matrix->GetTypeName() == pxr::SdfValueTypeNames->Matrix4d &&
                       order->GetTypeName() == pxr::SdfValueTypeNames->TokenArray &&
                       matrix->SetDefaultValue(pxr::VtValue(transform_to_gfmatrix(raw))) &&
                       order->SetDefaultValue(pxr::VtValue(pxr::VtTokenArray{pxr::TfToken("xformOp:transform")}));
        }
        if (!state->alive || !authored) return;
        // Pruned prims cannot be read through UsdPrim until restoration, so advance their raw baseline here.
        if (auto tracked = tracked_.find(edit.prim_path); tracked != tracked_.end())
        {
            tracked->second.observed = gxform::transform_to_prim_edit(edit.prim_path, raw).matrix;
            tracked->second.has_observation = true;
        }
        if (auto* carrier =
                Object::cast_to<UsdStageNode3D>(stage_node_->find_prim_node(String(edit.prim_path.c_str())));
            carrier && gpayload::is_builtin_payload_carrier(*carrier))
            gpayload::record_payload_placement(*carrier, raw);
        return;
    }
    // The wire/USD value is raw (no spine-axis rotation). For an external edit,
    // author it directly and re-apply the load-time presentation rotation to the
    // live node. A local edit already carries the node-space basis, so remove
    // its display mapping before authoring. This spine-axis adjustment requires
    // a marked built-in visual. Payload carriers use their separate raw/display
    // placement mapping instead of an ordinary visual-axis rotation.
    Transform3D raw = gxform::prim_edit_to_transform(edit);
    Node3D* representation = stage_node_ ? stage_node_->find_prim_node(String(edit.prim_path.c_str())) : nullptr;
    auto* carrier = Object::cast_to<UsdStageNode3D>(representation);
    const bool payload_carrier = carrier && gpayload::is_builtin_payload_carrier(*carrier);
    if (!external)
    {
        // Payload carriers first remove their separate raw/display placement mapping.
        if (payload_carrier)
            raw = gpayload::payload_from_display(*carrier, raw);
        else
        {
            // Remove the stage-axis/unit conversion from converted roots.
            raw = root_mapping_for(representation).to_usd(raw);
            // Strip the load-time spine-axis presentation rotation from marked built-in
            // Cone/Cylinder/Capsule visuals so USD stores the raw orientation. Unmarked
            // representations receive no built-in spine-axis adjustment.
            raw.basis = gbuiltin::strip_spine_axis(raw.basis, spine_axis_for(edit.prim_path, representation));
        }
    }
    Transform3D observed_payload;
    if (!external && payload_carrier && gpayload::get_payload_placement(*carrier, observed_payload) &&
        raw.is_equal_approx(observed_payload))
        return;

    const auto written = write_transform_to_usd(edit.prim_path, raw);
    if (!state->alive) return;
    if (written == TransformWriteResult::Failed)
    {
        if (!external && stage_node_)
            stage_node_->get_activity_controller().reject_node(
                stage_node_->find_prim_node(String(edit.prim_path.c_str())));
        return;
    }
    if (payload_carrier && stage_node_)
    {
        carrier = Object::cast_to<UsdStageNode3D>(stage_node_->find_prim_node(String(edit.prim_path.c_str())));
        if (carrier && gpayload::is_builtin_payload_carrier(*carrier))
        {
            // Retain authoritative USD even when this representation cannot display placement edits.
            if (external && gpayload::placement_status(*carrier) != gpayload::PlacementStatus::Unsupported)
                gpayload::update_payload_placement(*carrier, raw);
            else
                gpayload::record_payload_placement(*carrier, raw);
        }
        if (!state->alive) return;
    }

    // Mirror the authored transform onto the live node only for external edits;
    // a local edit originates from the node, which already holds this transform.
    if (external && stage_node_ && !payload_carrier)
    {
        // USD authoring can rebuild the lookup, so find the current node again after the write.
        Node3D* node = stage_node_->find_prim_node(String(edit.prim_path.c_str()));
        Transform3D node_xform;
        if (node && read_display_transform(edit.prim_path, node, node_xform))
        {
            const uint64_t id = node->get_instance_id();
            const bool blocked = node->is_blocking_signals();
            node->set_block_signals(true);
            node->set_transform(node_xform);
            if (!state->alive) return;
            // Transform callbacks may free this node before its signal state is restored.
            // Resolve the captured ObjectID to a live node. ObjectDB::get_instance()
            // returns null if the node has been freed. Prevents dangling pointer issues.
            node = Object::cast_to<Node3D>(ObjectDB::get_instance(id));
            if (node) node->set_block_signals(blocked);
            // Deliver pending transform notifications while our own node updates
            // are still prevented from starting another edit.
            flush_transform_notifications(edit.prim_path);
        }
    }
    if (external && state->alive && stage_node_)
        stage_node_->get_activity_controller().confirm_node(stage_node_->find_prim_node(String(edit.prim_path.c_str())),
                                                            true);
}

void StageBridge::author_attributes(const net::model::PrimEdit& edit)
{
    if (!stage_) return;
    const auto layer = edit_target_ == EditTarget::RootLayer ? stage_->GetRootLayer() : stage_->GetSessionLayer();
    std::vector<stage_ops::PreparedAttribute> prepared;
    std::string error;
    const pxr::SdfPath path(edit.prim_path);
    if (!stage_ops::prepare_attributes(stage_, layer, path, edit.attributes, prepared, error, {},
                                       stage_node_ ? pxr::SdfLayerHandle(stage_node_->get_source_layer())
                                                   : stage_->GetRootLayer()))
    {
        IDTX_LOG(IDTX_WARN, "Ignored attribute batch for '{}': {}", edit.prim_path, error);
        return;
    }
    const pxr::SdfChangeBlock block;
    if (!stage_ops::author_attributes(layer, path, prepared))
        IDTX_LOG(IDTX_WARN, "Could not author attribute batch for '{}'", edit.prim_path);
    // Repeated values and pruned descendants need not produce a USD property notice.
    for (const auto& item: prepared)
        pending_attributes_[edit.prim_path].insert(item.name);
}

void StageBridge::refresh_attributes(const std::string& path, const std::set<std::string>& names)
{
    if (!stage_ || !stage_node_) return;
    const auto state = dispatch_state_;
    const auto prim = stage_->GetPrimAtPath(pxr::SdfPath(path));
    if (!prim || !prim.IsActive())
    {
        inactive_attributes_[path].insert(names.begin(), names.end());
        return;
    }
    const auto tracked = tracked_.find(path);
    Node3D* node = tracked != tracked_.end() ? Object::cast_to<Node3D>(ObjectDB::get_instance(tracked->second.node_id))
                                             : stage_node_->find_prim_node(String(path.c_str()));
    if (!node) return;
    const uint64_t id = node->get_instance_id();
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(node))
    {
        gpayload::update_attributes(*carrier, names);
        return;
    }
    StageAttributeController::refresh(prim, node, names);
    if (!state->alive) return;
    node = Object::cast_to<Node3D>(ObjectDB::get_instance(id));
    if (!node) return;
    if (names.count("axis") && spine_axis_for(path, node) != gbuiltin::SpineAxis::None)
    {
        Transform3D display;
        if (read_display_transform(path, node, display))
        {
            const bool blocked = node->is_blocking_signals();
            node->set_block_signals(true);
            node->set_transform(display);
            if (!state->alive) return;
            node = Object::cast_to<Node3D>(ObjectDB::get_instance(id));
            if (!node) return;
            node->set_block_signals(blocked);
            flush_transform_notifications(path);
            if (!state->alive) return;
        }
    }
    node = Object::cast_to<Node3D>(ObjectDB::get_instance(id));
    // finish_changes confirms indexed prims once. Internal payload roots are absent from that index.
    if (node && names.count("axis") && is_payload_view_root(path))
        stage_node_->get_activity_controller().confirm_node(node, true);
}

void StageBridge::author_create(const net::model::PrimEdit& edit)
{
    // The stage may have been released between the inbound message being queued
    // and applied; bail rather than touch a dead stage.
    if (!stage_ || !stage_->GetRootLayer()) return;
    // A create is either a typed built-in prim or a typeless reference holder;
    // nothing to author otherwise.
    if (edit.prim_type.empty() && !edit.has_ref) return;

    const pxr::SdfPath path(edit.prim_path);
    if (!path.IsPrimPath()) return;

    // Keep the optional source prim separate from the asset identifier passed to the resolver.
    idtxflow::resolver::ParsedAssetTarget asset_target;
    if (edit.has_ref && !idtxflow::resolver::ParseAssetTarget(edit.reference_path, asset_target))
    {
        IDTX_LOG(IDTX_WARN, "author_create: invalid asset/prim target '{}' for '{}'", edit.reference_path,
                 edit.prim_path);
        return;
    }

    // Reject an unusable asset anchor before a partial holder can enter composition.
    // Anonymous session layers have no asset directory; wire-relative arcs belong to the owning root.
    const std::string arc_asset =
        edit.has_ref ? idtxflow::resolver::AnchorAssetFilePath(
                           asset_target.asset_identifier,
                           stage_node_ ? pxr::SdfLayerHandle(stage_node_->get_source_layer()) : stage_->GetRootLayer(),
                           stage_->GetPathResolverContext())
                     : std::string();
    if (edit.has_ref && arc_asset.empty())
    {
        IDTX_LOG(IDTX_WARN,
                 "author_create: cannot anchor asset '{}' for '{}'; open the owning stage from a file/URI or supply an "
                 "absolute asset identifier",
                 edit.reference_path, edit.prim_path);
        return;
    }

    // Author into the same layer inbound transforms use (session by default), so
    // the local copy mirrors the server's state without touching the opened root
    // layer unless RootLayer was requested.
    pxr::SdfLayerHandle target_layer =
        (edit_target_ == EditTarget::RootLayer) ? stage_->GetRootLayer() : stage_->GetSessionLayer();

    // Convert dedicated shape fields into attributes, then merge the broadcast's
    // attribute list, replacing entries with the same name.
    std::vector<net::model::PrimAttribute> attributes;
    auto dimension = [&](const char* name, bool present, double value) {
        if (!present) return;
        net::model::PrimAttribute attribute;
        attribute.name = name;
        attribute.type_name = "double";
        attribute.value.doubles = {value};
        attributes.push_back(std::move(attribute));
    };
    if (!edit.has_ref)
    {
        dimension("size", edit.has_size, edit.size);
        dimension("height", edit.has_height, edit.height);
        dimension("radius", edit.has_radius, edit.radius);
        dimension("width", edit.has_width, edit.width);
        dimension("length", edit.has_length, edit.length);
        if (edit.has_axis)
        {
            net::model::PrimAttribute axis;
            axis.name = "axis";
            axis.type_name = "token";
            axis.value.strings = {edit.axis};
            attributes.push_back(std::move(axis));
        }
    }
    for (const auto& attribute: edit.attributes)
    {
        attributes.erase(std::remove_if(attributes.begin(), attributes.end(),
                                        [&](const auto& item) { return item.name == attribute.name; }),
                         attributes.end());
        attributes.push_back(attribute);
    }
    std::vector<stage_ops::PreparedAttribute> prepared;
    std::string error;
    if (!stage_ops::prepare_attributes(stage_, target_layer, path, attributes, prepared, error, edit.prim_type,
                                       stage_node_ ? pxr::SdfLayerHandle(stage_node_->get_source_layer())
                                                   : stage_->GetRootLayer()))
    {
        IDTX_LOG(IDTX_WARN, "Ignored Create attributes for '{}': {}", edit.prim_path, error);
        return;
    }
    if (!target_layer || !target_layer->PermissionToEdit()) return;
    const auto state = dispatch_state_;
    // Batch the initial prim, arc, attribute and placement writes at the Sdf level;
    // avoid UsdStage::DefinePrim inside a change block. Convert nodes only after
    // this authoring call finishes, including the reference-schema adjustment below.
    {
        const pxr::SdfChangeBlock block;
        const auto spec = pxr::SdfCreatePrimInLayer(target_layer, path);
        if (!spec) return;
        spec->SetSpecifier(pxr::SdfSpecifierDef);
        // Asset holders are locally typeless; the referenced content supplies the
        // composed type. Built-in prims receive their schema type explicitly.
        if (edit.has_ref)
        {
            if (edit.ref_kind == net::model::PrimEdit::RefKind::Payload)
                spec->GetPayloadList().GetExplicitItems() = {pxr::SdfPayload(arc_asset, asset_target.target_prim)};
            else
                spec->GetReferenceList().GetExplicitItems() = {pxr::SdfReference(arc_asset, asset_target.target_prim)};
        }
        else
            spec->SetTypeName(pxr::TfToken(edit.prim_type));
        if (!stage_ops::author_attributes(target_layer, path, prepared))
            IDTX_LOG(IDTX_WARN, "Could not author Create defaults for '{}'", edit.prim_path);
        for (const auto& item: prepared)
            pending_attributes_[edit.prim_path].insert(item.name);

        // Create placement is already raw parent-local USD. Resolve it to a matrix
        // without applying or stripping a presentation-axis rotation; visual
        // conversion applies that correction later. This placement remains
        // independent of generic matrix attributes.
        if (edit.has_create_transform)
        {
            auto matrix = target_layer->GetAttributeAtPath(path.AppendProperty(pxr::TfToken("xformOp:transform")));
            if (!matrix)
                matrix = pxr::SdfAttributeSpec::New(spec, "xformOp:transform", pxr::SdfValueTypeNames->Matrix4d);
            auto order = target_layer->GetAttributeAtPath(path.AppendProperty(pxr::UsdGeomTokens->xformOpOrder));
            if (!order)
                order = pxr::SdfAttributeSpec::New(spec, "xformOpOrder", pxr::SdfValueTypeNames->TokenArray,
                                                   pxr::SdfVariabilityUniform);
            if (matrix && order && matrix->GetTypeName() == pxr::SdfValueTypeNames->Matrix4d &&
                order->GetTypeName() == pxr::SdfValueTypeNames->TokenArray)
            {
                matrix->SetDefaultValue(pxr::VtValue(transform_to_gfmatrix(
                    gxform::to_transform(edit.create_is_matrix, edit.create_matrix, edit.create_separate))));
                order->SetDefaultValue(pxr::VtValue(pxr::VtTokenArray{pxr::TfToken("xformOp:transform")}));
            }
        }
    }
    if (!state->alive) return;
    // A new reference is typeless until its arc composes. Preserve the schema flags before conversion.
    if (edit.has_ref && !prepared.empty())
    {
        const auto prim = stage_->GetPrimAtPath(path);
        if (prim)
        {
            const auto& definition = prim.GetPrimDefinition();
            const pxr::SdfChangeBlock block;
            for (const auto& item: prepared)
                if (const auto declared = definition.GetAttributeDefinition(pxr::TfToken(item.name));
                    declared && declared.GetTypeName() == item.type)
                    if (const auto attribute =
                            target_layer->GetAttributeAtPath(path.AppendProperty(pxr::TfToken(item.name))))
                    {
                        attribute->SetCustom(false);
                        attribute->SetInfo(pxr::SdfFieldKeys->Variability, pxr::VtValue(declared.GetVariability()));
                    }
        }
    }
    if (!state->alive) return;
    IDTX_LOG(IDTX_DEBUG, "authored create of {} '{}'", edit.has_ref ? "reference" : edit.prim_type.c_str(),
             edit.prim_path);
}

void StageBridge::author_set_active(const net::model::PrimEdit& edit)
{
    if (!stage_ || !stage_->GetRootLayer()) return;

    const pxr::SdfPath path(edit.prim_path);
    // GetPrimAtPath returns inactive prims too, so this also finds a prim that was
    // already soft-deleted (needed to restore it with active=true).
    pxr::UsdPrim prim = stage_->GetPrimAtPath(path);
    if (!prim)
    {
        IDTX_LOG(IDTX_DEBUG, "author_set_active: prim not found '{}'", edit.prim_path);
        return;
    }

    pxr::SdfLayerHandle target_layer =
        (edit_target_ == EditTarget::RootLayer) ? stage_->GetRootLayer() : stage_->GetSessionLayer();

    // The resulting resync notice drives retained runtime suspension/restoration through
    // reconcile_structural.
    pxr::UsdEditContext edit_ctx(stage_, target_layer);
    prim.SetActive(edit.active);
    IDTX_LOG(IDTX_DEBUG, "authored active={} on '{}'", edit.active, edit.prim_path);
}

StageBridge::TransformWriteResult StageBridge::write_transform_to_usd(const std::string& prim_path,
                                                                      const Transform3D& raw)
{
    const auto state = dispatch_state_;
    const pxr::UsdStageRefPtr stage = stage_;
    const EditTarget edit_target = edit_target_;
    // The stage may have been released (node left the tree) between an inbound
    // edit being queued and applied; bail rather than touch a dead stage.
    if (!stage || !stage->GetRootLayer())
    {
        IDTX_LOG(IDTX_DEBUG, "write_transform_to_usd bail: stage released");
        return TransformWriteResult::Failed;
    }

    const pxr::SdfPath sdf_path(prim_path);
    pxr::UsdPrim prim = stage->GetPrimAtPath(sdf_path);
    if (!prim)
    {
        IDTX_LOG(IDTX_DEBUG, "write_transform_to_usd bail: prim not found '{}'", prim_path);
        return TransformWriteResult::Failed;
    }

    // Unloaded payload holders may be locally typeless; their composed capability
    // was checked for Local edits. External values must also survive unsupported
    // presentation, so retain the raw-property fallback for authoritative updates.
    pxr::UsdGeomXformable xformable(prim);
    const auto* carrier =
        stage_node_ ? Object::cast_to<UsdStageNode3D>(stage_node_->find_prim_node(String(prim_path.c_str()))) : nullptr;
    const bool payload_carrier = carrier && gpayload::is_builtin_payload_carrier(*carrier);
    if (!xformable && !prim.HasAttribute(pxr::UsdGeomTokens->xformOpOrder) && !payload_carrier)
    {
        IDTX_LOG(IDTX_DEBUG, "write_transform_to_usd bail: no transform to author '{}'", prim_path);
        return TransformWriteResult::Failed;
    }

    // Non-destructive by default: overrides go to the session layer, leaving the
    // opened root layer untouched unless RootLayer was requested.
    pxr::SdfLayerHandle target_layer =
        (edit_target == EditTarget::RootLayer) ? stage->GetRootLayer() : stage->GetSessionLayer();
    if (!target_layer || !target_layer->PermissionToEdit() || prim.IsInstanceProxy())
    {
        IDTX_LOG(IDTX_WARN, "Transform target is not editable for '{}'", prim_path);
        return TransformWriteResult::Failed;
    }
    pxr::UsdEditContext edit_ctx(stage, target_layer);

    bool reset_stack = false;
    // Payload edits replace the complete composed placement, including operations supplied by the source.
    std::vector<pxr::UsdGeomXformOp> ops =
        payload_carrier ? std::vector<pxr::UsdGeomXformOp>() : xformable.GetOrderedXformOps(&reset_stack);

    // author_transform has removed local display presentation, or supplied an
    // authoritative raw USD value. Matrix packing does not change stage units/axes.
    const pxr::GfMatrix4d m = transform_to_gfmatrix(raw);

    pxr::UsdGeomXformOp matrix_op;
    for (const pxr::UsdGeomXformOp& op: ops)
    {
        if (op.GetOpType() == pxr::UsdGeomXformOp::TypeTransform)
        {
            matrix_op = op;
            break;
        }
    }
    if (!matrix_op)
    {
        // Check an existing property before changing the order, so malformed data
        // cannot turn a rejected transform into a partial stack edit.
        const auto existing = prim.GetAttribute(pxr::TfToken("xformOp:transform"));
        if (existing && existing.GetTypeName() != pxr::SdfValueTypeNames->Matrix4d)
        {
            IDTX_LOG(IDTX_WARN, "Expected matrix4d xformOp:transform on '{}'", prim_path);
            return TransformWriteResult::Failed;
        }
        if (!xformable.ClearXformOpOrder() || !state->alive) return TransformWriteResult::Failed;
        matrix_op = xformable.AddTransformOp();
        if (!state->alive) return TransformWriteResult::Failed;
    }
    else
    {
        // Skip authoring when the value is unchanged. Godot fires
        // NOTIFICATION_TRANSFORM_CHANGED on a prim when an ancestor moves (its
        // world transform changed) even though its local transform did not; and
        // conversion-time writes re-set the imported value. Re-authoring the same
        // value is a redundant USD write that still trips a TfNotice (and, in a
        // session, a broadcast), so bail when the stored matrix already matches.
        pxr::GfMatrix4d current(1.0);
        if (matrix_op.Get(&current))
        {
            bool unchanged = true;
            for (int i = 0; i < 4 && unchanged; ++i)
                for (int j = 0; j < 4; ++j)
                    if (std::abs(current[i][j] - m[i][j]) > 1e-9)
                    {
                        unchanged = false;
                        break;
                    }
            if (unchanged)
            {
                IDTX_LOG(IDTX_DEBUG, "unchanged, not re-authored '{}'", prim_path);
                return TransformWriteResult::Unchanged;
            }
        }
    }
    if (!matrix_op || matrix_op.GetAttr().GetTypeName() != pxr::SdfValueTypeNames->Matrix4d || !matrix_op.Set(m))
        return TransformWriteResult::Failed;
    IDTX_LOG(IDTX_DEBUG, "authored xform on '{}' (target={})", prim_path,
             edit_target == EditTarget::RootLayer ? "root" : "session");
    return TransformWriteResult::Authored;
}

bool StageBridge::is_payload_view_root(const std::string& prim_path) const
{
    // A selected payload subtree can start below the source file's default prim.
    const pxr::SdfPath selected = stage_node_ ? stage_node_->get_conversion_root() : pxr::SdfPath();
    return !selected.IsEmpty() && selected.GetString() == prim_path;
}

net::ports::TransformEditability StageBridge::transform_editability(const std::string& prim_path) const
{
    using Capability = net::ports::TransformEditability;
    if (!stage_ || !stage_node_) return Capability::Unsupported;
    const auto route = gpayload::child_route(*stage_node_, pxr::SdfPath(prim_path));
    if (route.carrier_id)
    {
        auto* carrier = Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(route.carrier_id));
        auto* bridge = carrier ? static_cast<StageBridge*>(carrier->get_or_create_bridge()) : nullptr;
        if (!bridge || route.source_path.IsEmpty()) return Capability::Pending;
        if (!gpayload::child_route(*carrier, route.source_path).carrier_id &&
            !carrier->get_activity_controller().allows_local(String(route.source_path.GetText())))
            return Capability::Unsupported;
        return bridge->transform_editability(route.source_path.GetString());
    }

    if (is_payload_view_root(prim_path))
    {
        // Neither pending conversion nor fixed root presentation is a second placement level.
        return gpayload::placement_status(*stage_node_) == gpayload::PlacementStatus::Pending ? Capability::Pending
                                                                                              : Capability::Unsupported;
    }
    auto* node = stage_node_->find_prim_node(String(prim_path.c_str()));
    const auto* usd = IUsdNode3D::from_node(node);
    if (!node || node->is_queued_for_deletion() || !usd || usd->get_stage_node() != stage_node_)
        return Capability::Unsupported;
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(node))
    {
        switch (gpayload::placement_status(*carrier))
        {
        case gpayload::PlacementStatus::Editable:
            return Capability::Editable;
        case gpayload::PlacementStatus::Pending:
            return Capability::Pending;
        case gpayload::PlacementStatus::Unsupported:
            return Capability::Unsupported;
        case gpayload::PlacementStatus::NotPayload:
            break;
        }
    }
    const auto prim = stage_->GetPrimAtPath(pxr::SdfPath(prim_path));
    // Transform properties alone do not give a Scope (or another non-Xformable schema) placement.
    return prim && pxr::UsdGeomXformable(prim) ? Capability::Editable : Capability::Unsupported;
}

bool StageBridge::read_prim_transform(const std::string& prim_path, Transform3D& out) const
{
    if (!stage_ || !stage_->GetRootLayer()) return false;
    pxr::UsdPrim prim = stage_->GetPrimAtPath(pxr::SdfPath(prim_path));
    if (!prim) return false;
    pxr::UsdGeomXformable xformable(prim);
    // A reference/payload holder may carry a valid local transform via its
    // xformOpOrder even when the composed prim is not xformable by schema type; read it so
    // the holder's placement can be reported. GetLocalTransformation works
    // regardless of the typed-schema check. Without an order or xformable schema,
    // a marked payload carrier may supply its stored raw placement.
    pxr::GfMatrix4d holder_transform(1.0);
    bool holder_reset = false;
    const bool unloaded_payload = prim.HasPayload() && !prim.IsLoaded();
    if (unloaded_payload && converter::ReadPayloadHolderTransform(prim, &holder_transform, &holder_reset))
    {
        out = gfmatrix_to_transform(holder_transform);
        return true;
    }
    if (unloaded_payload || (!xformable && !prim.HasAttribute(pxr::UsdGeomTokens->xformOpOrder)))
    {
        const auto* carrier =
            stage_node_ ? Object::cast_to<UsdStageNode3D>(stage_node_->find_prim_node(String(prim_path.c_str())))
                        : nullptr;
        return carrier && gpayload::get_payload_placement(*carrier, out);
    }
    pxr::GfMatrix4d local(1.0);
    bool resets = false;
    if (!xformable.GetLocalTransformation(&local, &resets)) return false;
    out = gfmatrix_to_transform(local);
    return true;
}

xform::StageTransformMapping StageBridge::root_mapping_for(const Node3D* node) const
{
    if (!stage_ || !stage_node_ || !node || node->get_parent() != stage_node_ ||
        stage_node_->has_meta("USD_PARENT_UP") || stage_node_->has_meta("USD_PARENT_MPU"))
        return xform::StageTransformMapping('Y', 1.0);
    return xform::StageTransformMapping(pxr::UsdGeomGetStageUpAxis(stage_).GetText()[0],
                                        pxr::UsdGeomGetStageMetersPerUnit(stage_));
}

bool StageBridge::read_display_transform(const std::string& prim_path, Transform3D& out) const
{
    if (!stage_node_) return false;
    return read_display_transform(prim_path, stage_node_->find_prim_node(String(prim_path.c_str())), out);
}

bool StageBridge::read_display_transform(const std::string& prim_path, Node3D* node, Transform3D& out) const
{
    if (!stage_node_ || !stage_ || !node) return false;
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(node);
        carrier && gpayload::placement_status(*carrier) == gpayload::PlacementStatus::Unsupported)
    {
        out = gpayload::state(carrier)["display"];
        return true;
    }
    if (!read_prim_transform(prim_path, out)) return false;
    if (auto* carrier = Object::cast_to<UsdStageNode3D>(node);
        carrier && gpayload::is_builtin_payload_carrier(*carrier))
    {
        out = gpayload::payload_to_display(*carrier, out);
        return true;
    }

    // A normalized payload root carries fixed presentation; editable placement belongs to its carrier.
    const Dictionary placement = gpayload::state(stage_node_);
    if (bool(placement.get("ready", false)) && String(placement.get("root_path", "")) == String(prim_path.c_str()))
    {
        out = Transform3D(gbuiltin::apply_spine_axis(Basis(), spine_axis_for(prim_path, node)), Vector3());
        return true;
    }
    // Re-apply the load-time spine-axis rotation so the live node matches the imported prim.
    out.basis = gbuiltin::apply_spine_axis(out.basis, spine_axis_for(prim_path, node));
    if (node->get_parent() != stage_node_) return true;

    if (!stage_node_->has_meta("USD_PARENT_UP") && !stage_node_->has_meta("USD_PARENT_MPU"))
    {
        out = root_mapping_for(node).to_display(out);
        return true;
    }
    // Nested payload contents inherit the containing stage's conversion.
    return true;
}

converter::builtin::SpineAxis StageBridge::spine_axis_for(const std::string& prim_path, const Node3D* node) const
{
    // Built-in Cone, Cylinder and Capsule visuals carry a baked spine-axis
    // presentation rotation. Strip/re-apply must remain a matched pair,
    // gated on the same marked visual representations.
    // BuiltinGeometryPresentation supplies the shared lookup and correction.
    if (!stage_) return converter::builtin::SpineAxis::None;
    return gbuiltin::spine_axis_for(stage_->GetPrimAtPath(pxr::SdfPath(prim_path)), node);
}

} // namespace collab
} // namespace idtxflow
