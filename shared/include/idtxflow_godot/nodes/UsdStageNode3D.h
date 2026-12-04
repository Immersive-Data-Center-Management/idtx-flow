#pragma once

#include <memory>
#include <mutex>
#include <vector>

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>

#include <pxr/usd/usd/stage.h>

#include <idtxflow/async/StageLoadTask.h>
#include <idtxflow/net/ports/IStageBridge.h>
#include <idtxflow_godot/nodes/IUsdNode3D.h>
#include "idtxflow/converter/StageHandle.h"

namespace idtxflow::collab
{
class StageActivityController;
}

/**
 * This node represents an USD Stage or an USD Layer defined by an *.usd[a|c|z] file.
 * All converted prims that belong to the usd layer will be assigned as children to this node. However, the attached
 * children are either hidden within the node tree and the whole node is representing an instance of a packed scene,
 * or the whole tree of children is visible.
 *
 * ## Async loading
 *
 * Stage opening (including HTTP fetching via the resolver) is performed on a background
 * thread using `idtxflow::async::StageLoadTask`. During loading, a placeholder cube is
 * displayed at this node's position. The following signals are emitted:
 *
 * - `stage_loading_started` — emitted when async stage loading begins
 * - `stage_loading_finished(success: bool)` — emitted when loading and conversion completes
 */
class UsdStageNode3D : public godot::Node3D, public IUsdNode3D
{
    GDCLASS(UsdStageNode3D, Node3D)
    IUSDNODE(UsdStageNode3D, false)

  public:
    /*********************** Godot Lifecycle Methods **********************************/
    void _enter_tree() override;
    void _ready() override;
    void _exit_tree() override;

    /**
     * Handle engine notifications
     */
    void _notification(int p_what);

    /**
     * Set the URI of the stage that shall be opened and converted
     * @param path
     */
    void set_stage_uri(const godot::String& path);

    /**
     * Get the URI of the stage tah was opened and converted
     * @return
     */
    godot::String get_stage_uri() const
    {
        return stage_uri_;
    }

    /**
     * Set the cached scene name. Used internally after stage conversion to persist the generated cache filename.
     * @param name The cached scene filename
     */
    void set_cached_scene_name(const godot::String& name)
    {
        cached_scene_name_ = name;
    }

    /**
     * Get the cached scene name that was generated after a successful stage conversion.
     * @return The cached scene filename
     */
    godot::String get_cached_scene_name() const
    {
        return cached_scene_name_;
    }

    /**
     * Force a fresh (re)load of the stage at the current `stage_uri_`, bypassing
     * both the URI-equality short-circuit in set_stage_uri() and the cached-scene
     * reuse in _reconstruct_node(): tears down the stage + converted children and
     * re-runs the open/convert path.
     *
     * When `clear_http_cache` is true (default) this URL is evicted first so it is
     * re-downloaded; referenced assets keep their cache. The stale .scn is not deleted,
     * the convert path ignores it and overwrites it only on a successful rebuild.
     *
     * No-op when `stage_uri_` is empty, the node is not in the tree, or a load is
     * already running.
     */
    void reload(bool clear_http_cache = true);

    /**
     * Release the stage and the converted children without loading again: the
     * teardown half of reload(), emitting `stage_unloading` first. A later
     * reload() (or URI change) opens it again.
     *
     * Used to release every stage that holds a file before any of them reloads
     * it: the USD layer registry hands a new load the in-memory copy of a file
     * for as long as any stage still holds it, instead of re-reading it.
     */
    void unload_stage();

    /**
     * Evict a single URL from the shared HTTP asset cache. Static so the import
     * flow can force-fresh a session root *before* assigning it to `stage_uri`,
     * giving a single fresh load instead of a load-then-reload.
     */
    static void evict_http_cache_entry(const godot::String& url);

    /**
     * Opens the stage at stage_uri_ asynchronously on a background thread,
     * then calls the method passed to it via name with call_deferred to continue execution on the main thread
     */
    void open_stage_and_then(const godot::StringName& next_method_name);

    /**
     * Getter to retrieve the usd stage this node has opened.
     * Returns an empty ref when no live stage handle exists: before the first
     * open/convert, after loading a cached scene whose children are kept without
     * reopening the stage, or after the node released its handle on teardown.
     * @return the live stage, or an empty UsdStageRefPtr when none is loaded
     */
    [[nodiscard]]
    pxr::UsdStageRefPtr get_stage() const
    {
        return stage_handle_ ? stage_handle_->Stage() : pxr::UsdStageRefPtr();
    }

    /// Selected payload conversion root, or an empty path for a whole-stage import.
    pxr::SdfPath get_conversion_root() const
    {
        return stage_handle_ ? stage_handle_->Source().selected_root : pxr::SdfPath();
    }

    /// Original source layer, including when the stage uses an anonymous payload view.
    pxr::SdfLayerRefPtr get_source_layer() const
    {
        return stage_handle_ ? stage_handle_->Source().source_root_layer : pxr::SdfLayerRefPtr();
    }

    /**
     * Check if a started load has not ended yet. Main thread only. Every load
     * that starts (stage_loading_started) ends with exactly one of
     * stage_loading_finished or stage_loading_cancelled, and this stays true
     * until then, including the time between the worker finishing and the
     * deferred conversion running.
     */
    bool is_loading() const
    {
        return is_loading_;
    }

    /**
     * The authoring bridge for this node's live stage, created on first use.
     * Returns null when there is no live stage. Non-owning pointer; the node
     * owns the bridge.
     * @return the authoring bridge, or null when no live stage exists
     */
    idtxflow::net::ports::IStageBridge* get_or_create_bridge();

    /**
     * Whether this node authors local (session-less) transform edits into its
     * stage. Off by default; collaboration is unaffected either way.
     * @param enabled true to author local transform edits
     */
    void set_local_authoring(bool enabled);
    bool get_local_authoring() const
    {
        return local_authoring_;
    }

    /**
     * Whether moving the stage's placement root (its defaultPrim, e.g. "/World")
     * is authored into USD. Off by default: the root carries display-only
     * placement, so its move is not persisted (children are unaffected). On:
     * the root's transform is authored too.
     * @param enabled true to author the placement root's transform
     */
    void set_author_placement_root(bool enabled)
    {
        author_placement_root_ = enabled;
    }
    bool get_author_placement_root() const
    {
        return author_placement_root_;
    }

    /**
     * Author a converted child's transform into this node's stage (routes
     * through the edit controller). Entry point for the node transform triggers.
     * @param child The converted child node whose transform to author
     */
    void author_node_transform(godot::Node3D* child);

    /// Return effective USD activity and its stage-qualified blocker without loading or authoring.
    /// Fields are status, blocker_stage_id, blocker_path and reason; invalid paths are unavailable.
    godot::Dictionary get_prim_activity(const godot::String& prim_path);

    /// Return the absolute prim path named by the loaded root layer's defaultPrim metadata.
    /// Empty when the stage is unavailable or the metadata is unset/invalid; never loads or authors USD.
    godot::String get_default_prim_path() const;

    /// Capture one supported prim as detached Create fields at default time.
    /// Returns {ok, error, message, spec, warnings}; failure leaves spec empty.
    godot::Dictionary get_prim_create_spec(const godot::String& prim_path) const;

    /// Borrow this node's runtime activity controller; it owns no USD or collaboration session.
    idtxflow::collab::StageActivityController& get_activity_controller();

    /**
     * Save a flattened snapshot of this node's live stage to a new USD file at
     * out_uri (res://, user://, or absolute; extension selects the encoding).
     * Non-destructive; the source is untouched.
     * @param out_uri Target path for the new USD file
     * @return OK on success, else a Godot Error
     */
    godot::Error save_stage(const godot::String& out_uri);

    /**
     * Incrementally convert a single prim (and its descendants) that appeared on
     * the already-converted stage — e.g. after a collaborative create broadcast
     * authored it into the live stage. Resolves the prim's parent Godot node,
     * converts the subtree via UsdStageConverter::ConvertSubtree, attaches it
     * under that parent (or under this node when the parent is the stage's
     * pseudo-root), and rebuilds the authoring bridge index. No-op when there is
     * no live stage or the prim is missing/inactive.
     *
     * Must run on the main thread (creates/attaches Godot nodes).
     * @param prim_path Absolute USD path of the prim to convert.
     */
    void convert_prim_subtree(const godot::String& prim_path);

    /**
     * Find the converted Godot node for a prim path by walking this stage's
     * converted subtree and matching IUsdNode3D::get_prim_path. Returns null when
     * no converted node exists for that path (e.g. a not-yet-converted or
     * structural-only prim).
     * @param prim_path Absolute USD path to look up.
     * @return The matching Node3D, or null.
     */
    godot::Node3D* find_prim_node(const godot::String& prim_path) const;

  protected:
    /**
     * reconstructing the node either after loading the scene this node is contained in, or during an
     * _exit_tree -> _enter_tree cycle
     */
    void _reconstruct_node();

    /**
     * Called via call_deferred, once the stage has been loaded in an async worker thread to perform the actual
     * stage conversion into the Godot scene tree. This has to happen on the main thread
     */
    void _convert_stage();

    /**
     * Called via call_deferred, once the stage has been loaded in an async worker thread to load the already
     * converted stage from it's cached scene representation. This has to happen on the main thread
     */
    void _load_converted_stage();

    /**
     * Called via call_deferred when the async worker could not open the stage: ends the load with
     * stage_loading_finished(false), unless the load was cut off meanwhile.
     */
    void _finish_failed_load();

    /**
     * Take the worker's result for the current load. False when the load was cut off (cancelled or
     * replaced) after the deferred call was queued: the caller then drops it, since the cut-off
     * already ended the load with stage_loading_cancelled.
     */
    bool take_load_result(idtxflow::async::StageLoadResult& out);

    /**
     * Cut off a load in flight: stale worker results are dropped from now on. Returns whether a load
     * was in flight; the caller then emits stage_loading_cancelled once its teardown is done.
     */
    bool cancel_load();

    /**
     * End the load of @p generation with stage_loading_finished(@p success), unless it was cut off
     * (stage_loading_cancelled) in the meantime.
     */
    void finish_load(uint64_t generation, bool success);

    /**
     * Finalize the conversion of the usdPrims->godotNodes while recursively setting their StageNode3D
     * reference and transform notifications before attachment.
     * @param node Node to configure (and all the children)
     * @param register_compute Register compute attributes restored from a cached scene.
     */
    void _configure_nodes_recursive(godot::Node3D* node, bool register_compute = false);

    /** Initialize payload placement, then rebuild the containing-stage index and confirm accepted display state. */
    void _finalize_payload_placement(const std::vector<godot::Node3D*>& roots);

    /** Assign scene ownership to attached nodes belonging to this stage, stopping at nested stages. */
    void _set_scene_owner_recursive(godot::Node3D* node);

    /**
     * Attach a set of freshly converted root nodes under a parent and rebuild the
     * authoring bridge index. Each root is configured before it is parented,
     * then added as a child of @p parent and assigned its scene owner immediately.
     * After every root is attached, the authoring bridge's
     * prim index is rebuilt so it tracks the new node(s).
     *
     * Shared by full-stage conversion and single-subtree conversion so both reach
     * the tree the same way.
     *
     * Must run on the main thread (mutates the Godot scene tree).
     * @param roots Converted root nodes to attach, in order.
     * @param parent Node the roots become children of.
     */
    void attach_converted_subtree(const std::vector<godot::Node3D*>& roots, godot::Node* parent);

    /**
     * remove all child nodes that has been converted as part of the referenced usd stage
     */
    void _cleanup_nodes();

    /**
     * Generate a unique file name for the cached scene (*.tscn/*.scn) file based on the stage URI and
     * whether it has been opened with an overlay layer.
     * @param stage_uri The original stage URI
     * @param binary whether to use tscn or scn format
     * @return
     */
    godot::String _generate_cached_scene_name(const godot::String& stage_uri, bool binary = true);

    /**
     * Pack the current converted stage-scene and save the same. The call to this function will be deferred
     * to ensure all children are added to the scene tree and ownership is stored
     */
    void _pack_and_save_cached_scene();

    static void _bind_methods();

    // The out-of-line deleter keeps activity implementation out of the public node header.
    static void _delete_activity_controller(idtxflow::collab::StageActivityController* controller);
    void _flush_prim_activity(int64_t generation);
    void _on_prim_activity_node_added(godot::Node* node);
    std::unique_ptr<idtxflow::collab::StageActivityController, decltype(&_delete_activity_controller)> activity_{
        nullptr, &_delete_activity_controller};

    bool node_ready_ = false;
    godot::String stage_uri_;
    godot::String cached_scene_name_;
    std::unique_ptr<idtxflow::converter::StageHandle> stage_handle_;

    // Authoring bridge over the live stage; owned here, lifetime == the stage.
    std::unique_ptr<idtxflow::net::ports::IStageBridge> bridge_;

    // Opt-in: author local (session-less) transform edits into the stage.
    bool local_authoring_ = false;

    // Opt-in: also author the placement root's transform (default: skip it).
    bool author_placement_root_ = false;

    // --- Async loading state ---

    // The async stage load task (single-use per load operation)
    std::unique_ptr<idtxflow::async::StageLoadTask> pending_load_task_;

    // The result from the worker thread, protected by result_mutex_, together
    // with the load generation it belongs to.
    idtxflow::async::StageLoadResult pending_result_;
    uint64_t pending_generation_ = 0;
    std::mutex result_mutex_;

    // Bumped (under result_mutex_) when a load starts or is cut off. A worker
    // result or deferred call from an older generation belongs to a load that
    // already ended and is dropped.
    uint64_t load_generation_ = 0;

    // A started load has not ended yet (see is_loading()). Main thread only.
    bool is_loading_ = false;
};
