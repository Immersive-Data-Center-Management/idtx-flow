#include <idtxflow_godot/nodes/UsdStageNode3D.h>

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/core/object.hpp>

#include <idtxflow/converter/StageConverter.h>

#include <idtxflow_godot/types/GodotTypes.h>
#include <idtxflow_godot/converter/UsdGodotTypeConverter.h>

#include "converter/UsdGodotStageConverter.h"
#include "collab/IdtxClient.h"
#include "stage_ops/StageBridge.h"
#include "stage_ops/StageEditController.h"
#include "stage_ops/StageActivityController.h"
#include "stage_ops/StageSaveController.h"
#include "stage_ops/PayloadPlacement.h"
#include "stage_ops/PayloadAttributes.h"
#include "stage_ops/AttributeCodec.h"
#include "stage_ops/TransformCodec.h"
#include <idtxflow/stage_ops/PrimCreateSpecBuilder.h>
#include <idtxflow/resolver/HttpResolver.h>

using namespace godot;
using namespace pxr;

idtxflow::net::ports::IStageBridge* UsdStageNode3D::get_or_create_bridge()
{
    if (bridge_) return bridge_.get();
    if (!get_stage()) return nullptr;
    bridge_ = std::make_unique<idtxflow::collab::StageBridge>(this, get_stage(),
                                                              idtxflow::collab::StageBridge::EditTarget::SessionLayer);
    IDTX_LOGF(IDTX_INFO, "Authoring bridge created for stage '{}'", stage_uri_.utf8().get_data());
    return bridge_.get();
}

void UsdStageNode3D::set_local_authoring(bool enabled)
{
    if (enabled && !local_authoring_)
        IDTX_LOGF(IDTX_INFO, "Local authoring enabled for stage '{}'", stage_uri_.utf8().get_data());
    local_authoring_ = enabled;
}

void UsdStageNode3D::author_node_transform(Node3D* child)
{
    if (idtxflow::collab::payload::presentation_update_active()) return;
    idtxflow::net::ports::IStageBridge* bridge = get_or_create_bridge();
    if (bridge == nullptr)
    {
        IDTX_LOGF(IDTX_DEBUG, "author_node_transform: no bridge (no live stage)");
        return;
    }
    idtxflow::collab::StageEditController(*this, bridge)
        .author_from_node(child, local_authoring_, author_placement_root_);
}

void UsdStageNode3D::_delete_activity_controller(idtxflow::collab::StageActivityController* controller)
{
    delete controller;
}

idtxflow::collab::StageActivityController& UsdStageNode3D::get_activity_controller()
{
    if (!activity_) activity_.reset(new idtxflow::collab::StageActivityController(*this));
    return *activity_;
}

Dictionary UsdStageNode3D::get_prim_activity(const String& prim_path)
{
    return get_activity_controller().query(prim_path);
}

String UsdStageNode3D::get_default_prim_path() const
{
    const auto stage = get_stage();
    if (!stage) return {};
    const auto root = stage->GetRootLayer();
    if (!root) return {};
    // Do not substitute stronger session metadata or a payload view's separately retained
    // source and selected conversion root.
    const auto path = root->GetDefaultPrimAsPath();
    return path.IsEmpty() ? String() : String(path.GetText());
}

Dictionary UsdStageNode3D::get_prim_create_spec(const String& prim_path) const
{
    const auto stage = is_loading() ? UsdStageRefPtr() : get_stage();
    const auto bytes = prim_path.utf8();
    const std::string path(bytes.get_data(), static_cast<size_t>(bytes.length()));
    idtxflow::stage_ops::PrimCreateSpecResult captured;
    if (stage && !SdfPath::IsValidPathString(path))
    {
        captured.error = "invalid_source";
        captured.message = "The source must be an absolute USD prim path.";
    }
    else
        captured = idtxflow::stage_ops::PrimCreateSpecBuilder::Build(
            stage, stage ? SdfPath(path) : SdfPath(),
            stage_handle_ ? stage_handle_->Source() : idtxflow::converter::StageSourceContext{});

    Dictionary result, spec;
    Array warnings;
    for (const auto& warning: captured.warnings)
        warnings.push_back(String::utf8(warning.c_str()));
    if (captured.ok)
    {
        // The shared reader retains URI escaping. Create's file identifiers are
        // unescaped paths; convert once at this binding, never in USD inspection.
        const auto root_identifier = get_source_layer()->GetIdentifier();
        const bool http = root_identifier.rfind("http://", 0) == 0 || root_identifier.rfind("https://", 0) == 0;
        const auto asset = [http](const std::string& value) {
            const auto text = String::utf8(value.data(), value.size());
            return http ? text.uri_decode() : text;
        };
        auto& creation = captured.spec;
        if (!creation.reference_path.empty())
        {
            spec["reference_path"] = asset(creation.reference_path);
            spec["payload"] = creation.payload;
        }
        else
            spec["type"] = String::utf8(creation.type.c_str());
        if (creation.has_transform) spec["transform"] = idtxflow::collab::xform::mat4_to_transform(creation.transform);
        if (http)
            for (auto& attribute: creation.attributes)
                if (attribute.type_name == "asset")
                    for (auto& value: attribute.value.strings)
                    {
                        const auto decoded = asset(value).utf8();
                        value.assign(decoded.get_data(), decoded.length());
                    }
        spec["attributes"] = idtxflow::collab::attributes::encode_attributes(creation.attributes);
    }
    result["ok"] = captured.ok;
    result["error"] = String::utf8(captured.error.c_str());
    result["message"] = String::utf8(captured.message.c_str());
    result["spec"] = spec;
    result["warnings"] = warnings;
    return result;
}

void UsdStageNode3D::_flush_prim_activity(int64_t generation)
{
    if (activity_) activity_->flush(static_cast<uint64_t>(generation));
}

void UsdStageNode3D::_on_prim_activity_node_added(Node* node)
{
    if (activity_) activity_->node_added(node);
}

Error UsdStageNode3D::save_stage(const String& out_uri)
{
    return idtxflow::stage_ops::StageSaveController::save_as(get_stage(), out_uri);
}

godot::Node3D* UsdStageNode3D::find_prim_node(const String& prim_path) const
{
    if (prim_path.is_empty()) return nullptr;

    std::vector<Node*> stack;
    for (int i = 0; i < get_child_count(); ++i)
        stack.push_back(get_child(i));

    while (!stack.empty())
    {
        Node* n = stack.back();
        stack.pop_back();

        IUsdNode3D* usd = IUsdNode3D::from_node(n);
        if (usd && usd->get_prim_path() == prim_path) return Object::cast_to<Node3D>(n);

        // A nested UsdStageNode3D owns its own stage and child-relative paths; do
        // not descend into its subtree.
        if (Object::cast_to<UsdStageNode3D>(n) != nullptr) continue;

        for (int i = 0; i < n->get_child_count(); ++i)
            stack.push_back(n->get_child(i));
    }
    return nullptr;
}

void UsdStageNode3D::convert_prim_subtree(const String& prim_path)
{
    pxr::UsdStageRefPtr stage = get_stage();
    if (!stage) return;

    pxr::SdfPath requested(prim_path.utf8().get_data());
    const auto selected_root = get_conversion_root();
    if (!selected_root.IsEmpty())
    {
        if (selected_root.HasPrefix(requested))
            requested = selected_root;
        else if (!requested.HasPrefix(selected_root))
            return;
        if (find_prim_node(String(requested.GetText()))) return;
    }
    pxr::UsdPrim prim = stage->GetPrimAtPath(requested);
    if (!prim || !prim.IsActive()) return;

    // Resolve the existing converted parent by walking up the USD parent chain
    // until a converted node is found. If we reach the pseudo-root without a
    // hit, the new prim is a stage-level root: it attaches under this node and
    // needs the up-axis / MPU bake (applyStageBake=true). Otherwise it inherits
    // the parent's baked transform through the hierarchy and must not be re-baked.
    Node3D* parent_node = nullptr;
    for (pxr::UsdPrim p = prim.GetParent(); p && !p.IsPseudoRoot(); p = p.GetParent())
    {
        parent_node = find_prim_node(String(p.GetPath().GetString().c_str()));
        if (parent_node) break;
    }
    const bool is_stage_root_level = (parent_node == nullptr);

    auto converter = std::make_unique<idtxflow::converter::UsdStageConverter<idtxflow::types::TargetEngineGodot>>(
        this, nullptr, stage_handle_->Source());
    std::vector<Node3D*> roots = converter->ConvertSubtree(stage, prim, is_stage_root_level);
    if (roots.empty()) return;

    // Attach under the resolved converted parent, or under this node when the
    // prim is a stage-level root (its USD parent chain reached the pseudo-root).
    const uint64_t identity = get_instance_id();
    idtxflow::collab::payload::PresentationScope scope;
    attach_converted_subtree(roots, parent_node ? static_cast<Node*>(parent_node) : static_cast<Node*>(this));
    if (ObjectDB::get_instance(identity) != this) return;
    if (!selected_root.IsEmpty() && requested == selected_root) _finalize_payload_placement(roots);
}

void UsdStageNode3D::_enter_tree()
{
    Node3D::_enter_tree();
    // Retained stages keep their nodes and runtime settings across ordinary tree re-entry.
    const uint64_t identity = get_instance_id();
    get_activity_controller().enter_tree();
    if (ObjectDB::get_instance(identity) == this) _reconstruct_node();
}

void UsdStageNode3D::_ready()
{
    Node3D::_ready();
    node_ready_ = true;
}

void UsdStageNode3D::_exit_tree()
{
    Node3D::_exit_tree();
    if (activity_) activity_->exit_tree();
}

void UsdStageNode3D::_notification(int p_what)
{
    // Teardown: the node is actually being deleted. Keep this minimal and shutdown-safe.
    // Only release our own owned resources that the engine won't:
    // - cancel any in-flight async load and drop the USD stage handle.
    // - do not call _cleanup_nodes(): a node being destroyed has its children freed automatically by the engine (would
    // double-frees them -> crash on shutdown).
    if (p_what == NOTIFICATION_PREDELETE)
    {
        const bool cut_off = cancel_load();
        // Notify listeners that our stage is going away, so they can detach before the handle is released.
        if (stage_handle_) emit_signal("stage_unloading");
        bridge_.reset(); // before stage_handle_.reset(): ~bridge revokes its TfNotice on a live stage
        if (activity_) activity_->reset();
        stage_handle_.reset();
        // A load waited on (e.g. a layer reload) must not wait forever for a node that is going away.
        // Listeners must only forget the node here, never start a load on it.
        if (cut_off) emit_signal("stage_loading_cancelled");
    }
    else if (p_what == NOTIFICATION_TRANSFORM_CHANGED)
    {
        // This UsdStageNode3D is a reference prim in its parent stage; moving the
        // whole node is an edit on that prim. Gate on node_ready_ so placement
        // writes during conversion/attach do not produce phantom broadcasts.
        if (!node_ready_) return;
        // A moved sub-stage node belongs to its CONTAINING stage, so author against
        // the nearest ancestor UsdStageNode3D (not this node).
        for (Node* anc = get_parent(); anc != nullptr; anc = anc->get_parent())
        {
            if (UsdStageNode3D* stage = Object::cast_to<UsdStageNode3D>(anc))
            {
                stage->author_node_transform(this);
                break;
            }
        }
    }
}

void UsdStageNode3D::set_stage_uri(const String& path)
{
    if (stage_uri_ == path) return;
    stage_uri_ = path;

    // as the stage uri has changed we reset any previous state of this node
    cached_scene_name_ = "";
    // Notify listeners that the old stage is going away, so they can detach before the handle is released.
    if (stage_handle_) emit_signal("stage_unloading");
    bridge_.reset(); // before stage_handle_.reset(): ~bridge revokes its TfNotice on a live stage
    if (activity_) activity_->reset();
    stage_handle_.reset();
    _cleanup_nodes();

    // Cancel any in-flight async load
    const bool cut_off = cancel_load();
    pending_load_task_.reset();
    if (cut_off) emit_signal("stage_loading_cancelled");

    // if the new uri is empty, there nothing more todo
    if (stage_uri_.is_empty()) return;

    // the setter might be called during deserializing this node from a saved godot scene.
    // at this stage we ar not able to immediately open and convert the stage and need to let the
    // _enter_tree lifecycle hook do this
    if (!is_inside_tree()) return;

    _reconstruct_node();
}

void UsdStageNode3D::evict_http_cache_entry(const godot::String& url)
{
    if (url.is_empty()) return;
    pxr::UsdHttpAssetResolver::EvictFromCache(url.utf8().get_data());
}

void UsdStageNode3D::reload(bool clear_http_cache)
{
    if (stage_uri_.is_empty()) return;
    // Deserialize-time setter calls can arrive before the node is in the tree;
    // the _enter_tree lifecycle will open the stage, so there is nothing to do.
    if (!is_inside_tree()) return;
    if (is_loading_) return;

    // Evict so the worker re-downloads this URL (see EvictFromCache). Scoped to it.
    if (clear_http_cache)
    {
        evict_http_cache_entry(stage_uri_);
    }

    // Tear down like a URI change, then force the convert path (not
    // _reconstruct_node) so the cached .scn is bypassed; the stale .scn is left
    // in place — _convert_stage ignores it and overwrites it on success.
    unload_stage();

    open_stage_and_then("_convert_stage");
}

void UsdStageNode3D::unload_stage()
{
    cached_scene_name_ = "";
    if (stage_handle_) emit_signal("stage_unloading");
    bridge_.reset(); // before stage_handle_.reset(): ~bridge revokes its TfNotice on a live stage
    if (activity_) activity_->reset();
    stage_handle_.reset();
    _cleanup_nodes();

    const bool cut_off = cancel_load();
    pending_load_task_.reset();
    if (cut_off) emit_signal("stage_loading_cancelled");
}

bool UsdStageNode3D::cancel_load()
{
    if (pending_load_task_) pending_load_task_->Cancel();
    if (!is_loading_) return false;
    {
        // From now on the worker's result and any deferred call already queued
        // for it belong to an older generation and are dropped.
        std::lock_guard<std::mutex> lock(result_mutex_);
        ++load_generation_;
        pending_result_ = {};
    }
    is_loading_ = false;
    return true;
}

bool UsdStageNode3D::take_load_result(idtxflow::async::StageLoadResult& out)
{
    std::lock_guard<std::mutex> lock(result_mutex_);
    if (!is_loading_ || pending_generation_ != load_generation_) return false;
    out = std::move(pending_result_);
    pending_result_ = {};
    return true;
}

void UsdStageNode3D::_finish_failed_load()
{
    idtxflow::async::StageLoadResult result;
    if (!take_load_result(result)) return;
    finish_load(load_generation_, false);
}

void UsdStageNode3D::finish_load(uint64_t generation, bool success)
{
    // A load cut off while it was being converted (a handler calling
    // unload_stage or set_stage_uri) already ended with stage_loading_cancelled.
    // load_generation_ is only written on the main thread, so reading it here
    // needs no lock.
    if (!is_loading_ || generation != load_generation_) return;
    is_loading_ = false;
    emit_signal("stage_loading_finished", success);
}

void UsdStageNode3D::open_stage_and_then(const godot::StringName& next_method_name)
{
    if (stage_uri_.is_empty()) return;

    // Prevent duplicate loads
    if (is_loading_)
    {
        IDTX_LOGF(IDTX_DEBUG, "Open Stage for: '{}' but still loading...", stage_uri_.utf8().get_data());
        return;
    }

    is_loading_ = true;
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(result_mutex_);
        generation = ++load_generation_;
    }
    emit_signal("stage_loading_started");

    // Build the async request from the node's current state
    idtxflow::async::StageLoadRequest request;
    request.uri = stage_uri_.utf8().get_data();
    request.load_set = UsdStage::LoadNone;

    if (has_meta("USD_OVERRIDE_LAYER"))
    {
        String override_layer_content = get_meta("USD_OVERRIDE_LAYER");
        request.override_layer_content = override_layer_content.utf8().get_data();
        request.override_layer_id = get_meta("USD_OVERRIDE_LAYERID", "").stringify().utf8().get_data();
    }

    if (has_meta("USD_PAYLOAD_SELECTION"))
    {
        const Dictionary selection = get_meta("USD_PAYLOAD_SELECTION");
        const String target = selection.get("target", "");
        const String override_target = selection.get("override_target", "");
        const String error = selection.get("error", "");
        request.payload_selection = idtxflow::converter::PayloadSelection{
            target.is_empty() ? pxr::SdfPath() : pxr::SdfPath(target.utf8().get_data()),
            override_target.is_empty() ? pxr::SdfPath() : pxr::SdfPath(override_target.utf8().get_data()),
            error.utf8().get_data()};
    }

    // Create a new task for this load operation
    pending_load_task_ = std::make_unique<idtxflow::async::StageLoadTask>();

    // Launch async stage open on a worker thread.
    // The callback fires on the worker thread - we use call_deferred to marshal the result back to the main thread
    // for scene tree operations.
    auto on_loaded = [this, next_method_name, generation](idtxflow::async::StageLoadResult result) {
        const bool opened = result.success() && result.stage;
        const std::string error = result.error_message;
        {
            // Store the result in a thread-safe manner. A load cut off meanwhile
            // already ended (stage_loading_cancelled): drop its result.
            std::lock_guard<std::mutex> lock(result_mutex_);
            if (generation != load_generation_) return;
            pending_result_ = std::move(result);
            pending_generation_ = generation;
        }

        // NOTE: this callback runs on the worker thread. Godot's emit_signal touches
        // per-node dispatch structures that are not thread-safe, so the load is
        // finished on the main thread via call_deferred. The deferred methods check
        // the generation again: the load can still be cut off before they run.
        if (!opened)
        {
            if (!error.empty()) IDTX_LOGF(IDTX_ERROR, "Unable to open Stage. Error: '{}'", error.c_str());
            call_deferred("_finish_failed_load");
            return;
        }

        // Marshal to main thread via call_deferred
        call_deferred(next_method_name);
    };
    pending_load_task_->LoadAsync(std::move(request), std::move(on_loaded));
}

void UsdStageNode3D::_reconstruct_node()
{
    if (is_inside_tree())
    {
        if (!stage_uri_.is_empty())
        {
            // A retained live stage keeps its session opinions across tree re-entry, even when all content is inactive.
            // A deserialized scene has no live handle and still follows the reconstruction path.
            if (stage_handle_) return;

            // coming here is most likely the case, when the scene has been loaded or after an _exit_tree ->
            // _enter_tree cycle. If the node has a cached scene name stored, it has been saved in the converted
            // state and thus does not trigger conversion again as all nodes has been loaded already. Otherwise
            // trigger conversion.
            if (cached_scene_name_.is_empty() || !FileAccess::file_exists(cached_scene_name_))
            {
                _cleanup_nodes();
                open_stage_and_then("_convert_stage");

                return;
            }

            // if the cached scene has been provided and the file exists, we load the cached scene, instantiate it
            // and add it to the scene tree
            if (!cached_scene_name_.is_empty())
            {
                _cleanup_nodes();
                open_stage_and_then("_load_converted_stage");
            }
        }
    }
}

void UsdStageNode3D::_convert_stage()
{
    // Retrieve the result (written by the worker thread). A load cut off after
    // this call was queued already ended with stage_loading_cancelled.
    idtxflow::async::StageLoadResult result;
    if (!take_load_result(result)) return;
    // The load stays in flight until finish_load below: a node freed or cut off
    // during conversion ends it with stage_loading_cancelled instead.
    const uint64_t generation = load_generation_;

    idtxflow::collab::payload::prepare_attributes(*this, result.stage);

    // instantiate the stage converter and convert the contents of the stage into Godot Node3D entities
    auto stage_converter = std::make_unique<idtxflow::converter::UsdStageConverter<idtxflow::types::TargetEngineGodot>>(
        this, nullptr, result.source_context);
    idtxflow::converter::StageConversionResult<idtxflow::types::TargetEngineGodot> conversion_result =
        stage_converter->Convert(result.stage);
    // A stage with no active representations still needs its USD handle to accept restoration.
    stage_handle_ = std::make_unique<idtxflow::converter::StageHandle>(std::move(conversion_result.Handle));
    if (conversion_result.ConvertedEntities.empty())
    {
        if (auto* bridge = get_or_create_bridge()) bridge->build_index();
        get_activity_controller().reconcile();
        finish_load(generation, true);
        return;
    }

    // Attachment and presentation form one initialization boundary for transform routing.
    const uint64_t identity = get_instance_id();
    {
        idtxflow::collab::payload::PresentationScope scope;
        // once all nodes are converted, attach them under this node: the shared
        // helper adds each node as a child, sets its owner, and rebuilds the
        // authoring bridge index.
        attach_converted_subtree(conversion_result.ConvertedEntities, this);
        if (ObjectDB::get_instance(identity) != this) return;
        _finalize_payload_placement(conversion_result.ConvertedEntities);
    }
    if (ObjectDB::get_instance(identity) != this) return;

    get_activity_controller().reconcile();
    if (ObjectDB::get_instance(identity) != this) return;

    // name our-self after the root layer of the stage we opened
    set_name(stage_handle_->Source().source_root_layer->GetDisplayName().c_str());

    // generate and store a unique cached scene name for this converted stage
    cached_scene_name_ = _generate_cached_scene_name(stage_uri_);

    call_deferred("_pack_and_save_cached_scene");

    finish_load(generation, true);
}

void UsdStageNode3D::_load_converted_stage()
{
    // Retrieve the result (written by the worker thread). A load cut off after
    // this call was queued already ended with stage_loading_cancelled.
    idtxflow::async::StageLoadResult result;
    if (!take_load_result(result)) return;
    // The load stays in flight until finish_load below: a node freed or cut off
    // during conversion ends it with stage_loading_cancelled instead.
    const uint64_t generation = load_generation_;

    idtxflow::collab::payload::prepare_attributes(*this, result.stage);

    // store the stage handle
    stage_handle_ =
        std::make_unique<idtxflow::converter::StageHandle>(std::move(result.stage), std::move(result.source_context));

    Ref<PackedScene> packed_scene = ResourceLoader::get_singleton()->load(cached_scene_name_);
    Node3D* cached_root = cast_to<Node3D>(packed_scene->instantiate());
    std::vector<Node3D*> restored_roots;
    const uint64_t identity = get_instance_id();
    {
        idtxflow::collab::payload::PresentationScope scope;
        // the instantiated node would be the cached "UsdStageNode3D". Thus, just adding this to the tree
        // would create a recursion. The intention is to use this node as a root only for caching. Transferring
        // its children after instantiation to this node re-creates the original structure.
        while (cached_root->get_child_count() > 0)
        {
            Node* child = cached_root->get_child(0);
            cached_root->remove_child(child);
            child->set_owner(nullptr);
            if (Node3D* child3d = cast_to<Node3D>(child))
            {
                _configure_nodes_recursive(child3d, true);
                get_activity_controller().prepare_subtree(child3d, this);
                if (ObjectDB::get_instance(identity) != this)
                {
                    cached_root->queue_free();
                    return;
                }
                add_child(child3d);
                if (ObjectDB::get_instance(identity) != this)
                {
                    cached_root->queue_free();
                    return;
                }
                _set_scene_owner_recursive(child3d);
                if (ObjectDB::get_instance(identity) != this)
                {
                    cached_root->queue_free();
                    return;
                }
                restored_roots.push_back(child3d);
            }
            else
            {
                child->queue_free();
            }
        }
        // release the instantiated packed scene, all supported children have been transferred to the actual scene tree
        cached_root->queue_free();
        _finalize_payload_placement(restored_roots);
    }
    if (ObjectDB::get_instance(identity) != this) return;

    // Build the authoring bridge over the restored stage + children so transform
    // edits can be authored into it. No-op when no factory is registered.
    if (idtxflow::net::ports::IStageBridge* author_bridge = get_or_create_bridge()) author_bridge->build_index();

    idtxflow::collab::payload::refresh_loaded_attributes(*this);
    if (ObjectDB::get_instance(identity) != this) return;

    get_activity_controller().reconcile();
    if (ObjectDB::get_instance(identity) != this) return;

    // only after we have transferred the cached scene into the current one we can activate the compute bridge
    // as during stage_handle_ instantiation there is no compute property registered yet
    auto bridge = idtxflow::exec::ExecBridgeManager::Instance().GetExecBridgeForStage(stage_handle_->Stage());
    if (bridge && bridge->GetValueKeyCount() > 0)
    {
        idtxflow::exec::ExecBridgeManager::Instance().ActivateBridge(bridge);
    }

    finish_load(generation, true);
}

void UsdStageNode3D::_finalize_payload_placement(const std::vector<Node3D*>& roots)
{
    const uint64_t identity = get_instance_id();
    uint64_t owner_id = 0;
    for (Node* parent = get_parent(); parent; parent = parent->get_parent())
        if (auto* owner = Object::cast_to<UsdStageNode3D>(parent))
        {
            owner_id = owner->get_instance_id();
            break;
        }

    if (!idtxflow::collab::payload::finalize_payload_placement(*this, roots)) return;

    // Presentation callbacks may retire the containing stage before its index is rebuilt.
    auto* owner = owner_id ? Object::cast_to<UsdStageNode3D>(ObjectDB::get_instance(owner_id)) : nullptr;
    if (!owner || ObjectDB::get_instance(identity) != this) return;
    if (auto* bridge = owner->get_or_create_bridge()) bridge->build_index();
    if (ObjectDB::get_instance(owner_id) == owner && ObjectDB::get_instance(identity) == this)
        owner->get_activity_controller().confirm_node(this, true);
}

void UsdStageNode3D::_configure_nodes_recursive(godot::Node3D* node, bool register_compute)
{
    if (!node) return;

    // store the owning StageNode3D
    IUsdNode3D* usd_node = IUsdNode3D::from_node(node);
    if (usd_node) usd_node->set_stage_node(this);

    // Enable Godot transform-changed notifications so local gizmo/script edits
    // are routed to the IDTX transform sync. Nodes that override _notification
    // (e.g. UsdXformNode3D) then author the change into the live USD stage and
    // conditionally broadcast it.  Must run for a child UsdStageNode3D too (whole-sub-stage repositioning)
    node->set_notify_transform(true);

    // if this is a UsdStageNode3D itself, skip traversing the childrens, as this node takes care of it
    // on it's own
    if (dynamic_cast<UsdStageNode3D*>(node)) return;

    // if "register_compute" is true, the configuration happens during loading of a cached stage scene. Thus, the
    // stage converter did not run and registered compute attributes into the ExecComputeBridge. Do this here now
    if (register_compute && usd_node && stage_handle_)
    {
        std::shared_ptr<idtxflow::exec::ExecBridge> bridge =
            idtxflow::exec::ExecBridgeManager::Instance().GetExecBridgeForStage(stage_handle_->Stage());
        if (pxr::UsdPrim usdPrim =
                stage_handle_->Stage()->GetPrimAtPath(pxr::SdfPath(usd_node->get_prim_path().utf8().get_data())))
        {
            bool registered_compute_attribute = false;
            for (const pxr::UsdAttribute& attribute: usdPrim.GetAttributes())
            {
                if (attribute.HasAuthoredConnections() && bridge->RegisterAttributeWithConnection(attribute) >= 0)
                {
                    registered_compute_attribute = true;
                }
            }
            if (registered_compute_attribute)
            {
                if (IExecBridgeHandler* handler = usd_node->get_exec_bridge_handler())
                {
                    bridge->RegisterComputeResultHandler(usdPrim.GetPath(), handler);
                }
                else
                {
                    IDTX_LOGF(IDTX_WARN,
                              "Prim '{}' has connected compute attributes, but its converted node does not expose "
                              "IExecBridgeHandler",
                              usdPrim.GetPath().GetText());
                }
            }
        }
    }

    // do this for all th children
    const std::string& stage_path =
        !stage_handle_->Stage() ? std::string() : stage_handle_->Source().source_root_layer->GetRealPath();
    for (int i = 0; i < node->get_child_count(); i++)
    {
        Node* child = node->get_child(i);
        IUsdNode3D* usd_node = IUsdNode3D::from_node(child);
        // if the child is not a USD node, do nothing
        if (!usd_node) continue;

        // if the child belongs to another stage (properly happens if there are children of a UsdStageNode3D that
        // has been brought into the scene from the referenced stage at the same level as children that have been
        // imported based on the layer referenced to by a payload), we will not configure the node.
        std::string child_stage_path = std::string(usd_node->get_stage_path().utf8().get_data());
        if (child_stage_path == stage_path)
            _configure_nodes_recursive(Object::cast_to<Node3D>(child), register_compute);
    }
}

void UsdStageNode3D::_set_scene_owner_recursive(godot::Node3D* node)
{
    if (!node) return;

    // Set ownership after attachment, before the editor can inspect the subtree.
    if (node != this) node->set_owner(this);

    // A nested stage takes care of its own children.
    if (dynamic_cast<UsdStageNode3D*>(node)) return;

    const std::string& stage_path =
        !stage_handle_->Stage() ? std::string() : stage_handle_->Source().source_root_layer->GetRealPath();
    for (int i = 0; i < node->get_child_count(); i++)
    {
        Node* child = node->get_child(i);
        IUsdNode3D* usd_node = IUsdNode3D::from_node(child);
        if (!usd_node) continue;

        // Only nodes from this stage share its scene owner.
        const std::string child_stage_path = usd_node->get_stage_path().utf8().get_data();
        if (child_stage_path == stage_path) _set_scene_owner_recursive(Object::cast_to<Node3D>(child));
    }
}

void UsdStageNode3D::attach_converted_subtree(const std::vector<godot::Node3D*>& roots, godot::Node* parent)
{
    if (parent == nullptr) return;
    const uint64_t identity = get_instance_id();

    for (Node3D* node: roots)
    {
        // Configure the node before it enters the tree: add_child triggers the
        // node's _ready, which expects configuration already run.
        _configure_nodes_recursive(node);
        get_activity_controller().prepare_subtree(node, parent);
        if (ObjectDB::get_instance(identity) != this) return;
        parent->add_child(node);
        if (ObjectDB::get_instance(identity) != this) return;
        _set_scene_owner_recursive(node);
        if (ObjectDB::get_instance(identity) != this) return;
    }

    get_activity_controller().reconcile();
    if (ObjectDB::get_instance(identity) != this) return;

    // Re-index so the authoring bridge tracks the freshly converted node(s).
    if (idtxflow::net::ports::IStageBridge* b = get_or_create_bridge()) b->build_index();
}

void UsdStageNode3D::_cleanup_nodes()
{
    int32_t child_count = get_child_count();
    // loop backward to ensure index consistency during child removal
    for (int i = child_count; i > 0; i--)
    {
        Node* child = get_child(i - 1);
        // remove all direct childs that are marked as USD nodes.
        // if other nodes had been added into the child tree they will also be removed
        // as part of this cleanup
        if (child->has_meta("USD_NODE"))
        {
            remove_child(child);
            child->queue_free();
        }
    }
}

godot::String UsdStageNode3D::_generate_cached_scene_name(const godot::String& stage_uri, bool binary)
{
    if (stage_uri.is_empty()) return "";

    const String cache_dir = "user://usd_cache/";
    const String filename = stage_uri.get_file().get_basename();
    const String file_hash = String::num_int64(stage_uri.hash());

    String suffix;
    // if the stage/layer was opened with a provided overlay layer we create a unique hash based on the layer
    // contents to ensure the same original stage can be used and cached with different override layers that result
    // in different converted contents for the scene
    if (has_meta("USD_OVERRIDE_LAYER"))
    {
        const String override_content = get_meta("USD_OVERRIDE_LAYER");
        suffix = String::num_uint64(override_content.hash());
    }
    else
    {
        suffix = String();
    }
    if (has_meta("USD_PAYLOAD_SELECTION"))
        suffix += "_" + String::num_uint64(get_meta("USD_PAYLOAD_SELECTION").stringify().hash());
    const String extension = binary ? ".scn" : ".tscn";

    return cache_dir + filename + "_" + file_hash + "_" + suffix + extension;
}

void UsdStageNode3D::_pack_and_save_cached_scene()
{
    // from converted stage create a packed scene and save it as cached scene
    Ref<PackedScene> packed_scene;
    packed_scene.instantiate();
    Error err = packed_scene->pack(this);
    if (err != OK)
    {
        IDTX_LOGF(IDTX_ERROR, "Unable to pack Scene. Error: {}", static_cast<int>(err));
    }
    else
    {
        // save the packed scene at the location calculated before
        // Ensure cache directory exists
        String cache_dir = cached_scene_name_.get_base_dir();
        if (!DirAccess::dir_exists_absolute(cache_dir))
        {
            DirAccess::make_dir_recursive_absolute(cache_dir);
        }

        ResourceSaver::get_singleton()->save(packed_scene, cached_scene_name_);
    }
    packed_scene.unref();
}

void UsdStageNode3D::_bind_methods()
{
    IUSDNODE_IMPLEMENT_BINDINGS(UsdStageNode3D)

    ClassDB::bind_method(D_METHOD("set_stage_uri", "path"), &UsdStageNode3D::set_stage_uri);
    ClassDB::bind_method(D_METHOD("get_stage_uri"), &UsdStageNode3D::get_stage_uri);
    ClassDB::bind_method(D_METHOD("reload", "clear_http_cache"), &UsdStageNode3D::reload, DEFVAL(true));
    ClassDB::bind_static_method("UsdStageNode3D", D_METHOD("evict_http_cache_entry", "url"),
                                &UsdStageNode3D::evict_http_cache_entry);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "stage_uri", PROPERTY_HINT_FILE, "*.usd,*.usda,*.usdc,*.usdz"),
                 "set_stage_uri", "get_stage_uri");

    ClassDB::bind_method(D_METHOD("set_cached_scene_name", "name"), &UsdStageNode3D::set_cached_scene_name);
    ClassDB::bind_method(D_METHOD("get_cached_scene_name"), &UsdStageNode3D::get_cached_scene_name);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "cached_scene_name", PROPERTY_HINT_NONE, "",
                              PROPERTY_USAGE_STORAGE | PROPERTY_USAGE_READ_ONLY),
                 "set_cached_scene_name", "get_cached_scene_name");

    ClassDB::bind_method(D_METHOD("set_local_authoring", "enabled"), &UsdStageNode3D::set_local_authoring);
    ClassDB::bind_method(D_METHOD("get_local_authoring"), &UsdStageNode3D::get_local_authoring);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "local_authoring", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_DEFAULT),
                 "set_local_authoring", "get_local_authoring");

    ClassDB::bind_method(D_METHOD("save_stage", "out_uri"), &UsdStageNode3D::save_stage);

    ClassDB::bind_method(D_METHOD("set_author_placement_root", "enabled"), &UsdStageNode3D::set_author_placement_root);
    ClassDB::bind_method(D_METHOD("get_author_placement_root"), &UsdStageNode3D::get_author_placement_root);
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "author_placement_root", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_DEFAULT),
                 "set_author_placement_root", "get_author_placement_root");

    // Registration required to allow deferred calling
    ClassDB::bind_method(D_METHOD("_pack_and_save_cached_scene"), &UsdStageNode3D::_pack_and_save_cached_scene);

    // Internal deferred callbacks invoked after async stage loading (not exposed to user scripts)
    ClassDB::bind_method(D_METHOD("_convert_stage"), &UsdStageNode3D::_convert_stage);
    ClassDB::bind_method(D_METHOD("_load_converted_stage"), &UsdStageNode3D::_load_converted_stage);
    ClassDB::bind_method(D_METHOD("_finish_failed_load"), &UsdStageNode3D::_finish_failed_load);

    ClassDB::bind_method(D_METHOD("get_prim_activity", "prim_path"), &UsdStageNode3D::get_prim_activity);
    ClassDB::bind_method(D_METHOD("get_default_prim_path"), &UsdStageNode3D::get_default_prim_path);
    ClassDB::bind_method(D_METHOD("get_prim_create_spec", "prim_path"), &UsdStageNode3D::get_prim_create_spec);
    ClassDB::bind_method(D_METHOD("_flush_prim_activity", "generation"), &UsdStageNode3D::_flush_prim_activity);
    ClassDB::bind_method(D_METHOD("_on_prim_activity_node_added", "node"),
                         &UsdStageNode3D::_on_prim_activity_node_added);
    ADD_SIGNAL(MethodInfo("prim_activity_changed"));

    // Signals for async loading lifecycle
    ADD_SIGNAL(MethodInfo("stage_loading_started"));
    ADD_SIGNAL(MethodInfo("stage_loading_finished", PropertyInfo(Variant::BOOL, "success")));
    // Emitted instead of stage_loading_finished when a started load is cut off (set_stage_uri,
    // unload_stage/reload, or the node being freed). Every started load ends with exactly one of the two.
    ADD_SIGNAL(MethodInfo("stage_loading_cancelled"));

    // Emitted right before the stage handle and converted child nodes are torn down, so listeners can drop
    // references to this stage (set_stage_uri + NOTIFICATION_PREDELETE)
    ADD_SIGNAL(MethodInfo("stage_unloading"));
}
