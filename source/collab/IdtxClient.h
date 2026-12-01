#pragma once

/**
 * @file IdtxClient.h
 * @brief Godot binding for the collaboration client.
 *
 * This is the only engine-specific part of the client. It is a Node that
 * implements CollabObserver, owns the engine-agnostic CollabEngine plus the
 * concrete Godot/IX/USD adapters, converts between engine model types and Godot
 * Variants, and emits signals. It contains no networking, protocol, or USD
 * logic — all of that lives behind the engine and its ports.
 *
 * Reachable as the global engine singleton "IdtxClient" from editor tools and
 * runtime scripts.
 */

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/callable.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/transform3d.hpp>

#include <idtxflow/net/CollabEngine.h>
#include <idtxflow/net/CollabComposition.h>
#include <idtxflow/net/CollabObserver.h>
#include <idtxflow/net/protocol/RestClient.h>
#include <idtxflow/net/protocol/SessionSocket.h>
#include <idtxflow/net/ports/ITransportFactory.h>

#include "Dispatcher.h"
#include "stage_ops/StageReloadController.h"
#include "Ticker.h"

class IdtxClient : public godot::Node, public idtxflow::net::CollabObserver
{
    GDCLASS(IdtxClient, godot::Node)

  public:
    /// Outgoing session request classification carried by ack_received.
    enum RequestKind
    {
        REQUEST_KIND_UNKNOWN = static_cast<int>(idtxflow::net::model::RequestKind::Unknown),
        REQUEST_KIND_TRANSFORM = static_cast<int>(idtxflow::net::model::RequestKind::Transform),
        REQUEST_KIND_CREATE_PRIM = static_cast<int>(idtxflow::net::model::RequestKind::CreatePrim),
        REQUEST_KIND_DELETE_PRIM = static_cast<int>(idtxflow::net::model::RequestKind::DeletePrim),
        REQUEST_KIND_RESTORE_PRIM = static_cast<int>(idtxflow::net::model::RequestKind::RestorePrim),
        REQUEST_KIND_SNAPSHOT = static_cast<int>(idtxflow::net::model::RequestKind::Snapshot)
    };

    IdtxClient();
    ~IdtxClient() override;

    static IdtxClient* get_singleton()
    {
        return singleton_;
    }
    static void set_singleton(IdtxClient* s)
    {
        singleton_ = s;
    }

    /// Construct the adapters and start the engine. Idempotent. The transport factory
    /// (injected by the composition root) creates the concrete HTTP / WebSocket transports
    void initialize(std::unique_ptr<idtxflow::net::ports::ITransportFactory> transport_factory);
    /// Stop the engine, drop adapters, and detach the singleton. Idempotent.
    void shutdown();

    // --- Configuration ---

    void set_base_url(const godot::String& url);
    godot::String get_base_url() const;

    // --- Auth state ---

    bool is_authenticated() const;
    godot::String get_access_token() const;
    void clear_credentials();

    // --- REST operations (async) ---
    // Each request delivers its single result to the optional `on_done` Callable:
    // a Dictionary { "ok": true, "result": <payload> } on success, or
    // { "ok": false, "http_code": int, "error_code": String, "message": String }
    // on failure.

    // Authenticate a username/password and store the returned token for later
    // authenticated calls. result: { access_token: String, expires_in: int }
    void login(const godot::String& username, const godot::String& password,
               const godot::Callable& on_done = godot::Callable());
    // Probe backend reachability. result: { http_code: int } on a healthy
    // response; error dict otherwise.
    void health(const godot::Callable& on_done = godot::Callable());
    // Fetch a server thumbnail image for a USD file (cached in the core by
    // usd_file). result: { bytes: PackedByteArray, content_type: String };
    // error dict incl. 404 when not generated yet.
    void fetch_thumbnail(const godot::String& usd_file, const godot::Callable& on_done = godot::Callable());
    // List available server USD files, optionally filtered by name/extension.
    // result: Array of file dicts { filepath, filename, directory, size,
    // modified, modified_epoch }.
    void list_files(const godot::String& name_contains = "", const godot::String& extension = "",
                    const godot::Callable& on_done = godot::Callable());
    // List currently active collaboration sessions. result: Array of session
    // dicts { session_id, usd_file, mode, client_count, created_at, ws_url,
    // protocol }.
    void list_sessions(const godot::Callable& on_done = godot::Callable());
    // Retrieve details for one session. result: a single session dict (same
    // fields as list_sessions); error dict incl. 404 not_found.
    void get_session(const godot::String& session_id, const godot::Callable& on_done = godot::Callable());
    // Commit a session's overrides back into the original USD file. result:
    // { session_id: String, committed: bool }; error dict incl. 409
    // nothing_to_commit.
    void commit_session(const godot::String& session_id, const godot::Callable& on_done = godot::Callable());
    // Check whether a USD file exists on the backend (a lightweight probe, no
    // download). result: { exists: bool } (a definitive "no" resolves as
    // exists:false, not an error).
    void check_download_exists(const godot::String& usd_file, const godot::Callable& on_done = godot::Callable());
    // Check whether a thumbnail exists for a USD file (a lightweight probe, no
    // download). result: { exists: bool } (a definitive "no" resolves as
    // exists:false, not an error).
    void check_thumbnail_exists(const godot::String& usd_file, const godot::Callable& on_done = godot::Callable());

    // --- high-level session flow ---

    // Create a new collaboration session for a file, then enter it. `on_done`
    // (optional) reports the per-request completion once the session is created and
    // its socket is open: { "ok": true, "result": { session_id, usd_file, mode,
    // ws_url, stage_url } } on success, or the failure dict. The caller then loads
    // the stage from `stage_url` and calls bind_session. `end_session` emits
    // `session_closed`.
    void open_new_session(const godot::String& usd_file, const godot::String& mode = "single_edit",
                          bool auto_commit = false, const godot::Callable& on_done = godot::Callable());
    // Join an existing collaboration session by id, then enter it. Same per-request
    // completion as open_new_session (`on_done` result with session_id + stage_url +
    // ws_url), but performs a session lookup instead of a create.
    void open_existing_session(const godot::String& session_id, const godot::Callable& on_done = godot::Callable());
    void end_session(const godot::String& session_id);

    // --- URL helpers (sync) ---

    godot::String download_url(const godot::String& usd_file) const;
    godot::String ws_base_url() const;

    // --- WebSocket session ---

    // Whether the given session's socket is open (false for an unknown id).
    bool is_socket_open(const godot::String& session_id) const;

    // Whether the given session has completed its join snapshot.
    bool is_session_synced(const godot::String& session_id) const;

    // --- Session sync binding (per session) ---

    // Bind a live collaboration session to a stage node: the client owns the sync
    // from here — it attaches the bridge now (if the node's stage is loaded) or
    // when it next loads, and keeps it attached across the node's tree lifecycle
    // `remote` enables inbound apply + outbound broadcast (after arming).
    void bind_session(const godot::String& session_id, godot::Node* stage_node, bool remote);
    // Stop syncing a session: detach + drop the bridge and forget the binding.
    // Does not end the session or close its socket (see end_session).
    void unbind_session(const godot::String& session_id);

    // --- structural edits (per session) ---
    //
    // Results are async: a request returns immediately, scene changes arrive via the normal
    // sync path, and accept/reject arrives on the `ack_received` signal.
    // A positive return value is the submitted request ID; zero means not submitted.
    // `ack_received` includes that ID and its kind in the result. Submission and
    // acknowledgement do not mean that the scene has finished applying the broadcast.

    /// Create a prim under `parent_path`; an empty path selects the bound stage's defaultPrim.
    /// Empty-parent requests return zero without sending if no loaded bound stage/defaultPrim
    /// path is available. Explicit paths (including "/").
    ///   { "type": String }                            built-in (e.g. "Cube"/"Plane")
    ///   { "reference_path": String, "payload": bool }  reference/payload holder
    ///   { "transform": Transform3D }                   optional raw parent-local placement
    ///   { "attributes": Array }                        optional typed initial defaults
    /// Attribute entries contain name, scalar type_name and a value Dictionary with
    /// explicit is_array plus doubles/ints/uints/bools/strings Arrays. uints use
    /// decimal Strings to preserve uint64. Invalid input returns zero without sending;
    /// core validates authorability and rejects the whole Create on invalid_attribute.
    int64_t request_create_prim(const godot::String& session_id, const godot::String& parent_path,
                                const godot::Dictionary& spec);
    /// Soft-delete a prim (author active=false); return its submitted ID, or zero.
    int64_t request_delete_prim(const godot::String& session_id, const godot::String& prim_path);
    /// Restore a soft-deleted prim (author active=true); return its submitted ID, or zero.
    int64_t request_restore_prim(const godot::String& session_id, const godot::String& prim_path);
    // `prim_created(session_id, prim_path, request_id)` reports every prim created in the
    // live session, by this client (request_id = the id request_create_prim returned) or
    // another one (request_id = 0). Prims replayed by the join snapshot are not reported; a
    // prim created while the session was rebuilding or disconnected is reported once it is
    // live again. It is emitted after the prim's node was converted and added under the
    // stage node; for a payload, the asset's contents may still be loading then.

    // --- CollabObserver ---

    void on_login_ok(const idtxflow::net::model::LoginResult& result) override;
    void on_health(const idtxflow::net::model::HealthResult& result) override;
    void on_thumbnail(const idtxflow::net::model::ThumbnailResult& result) override;
    void on_files(const std::vector<idtxflow::net::model::FileEntry>& files) override;
    void on_session_created(const idtxflow::net::model::SessionInfo& session) override;
    void on_sessions(const std::vector<idtxflow::net::model::SessionInfo>& sessions) override;
    void on_session_details(const idtxflow::net::model::SessionInfo& session) override;
    void on_session_committed(const idtxflow::net::model::CommitResult& result) override;
    void on_download_exists(const std::string& usd_file, bool exists) override;
    void on_thumbnail_exists(const std::string& usd_file, bool exists) override;
    void on_request_failed(idtxflow::net::Op op, const idtxflow::net::model::RestError& error) override;
    void on_session_ready(const idtxflow::net::model::SessionInfo& session, const std::string& stage_url,
                          const std::string& ws_url) override;
    void on_session_closed(const std::string& session_id) override;
    void on_socket_opened(const std::string& session_id) override;
    void on_handshake(const std::string& session_id, const std::string& usd_path, const std::string& usd_uri) override;
    void on_remote_edit(const std::string& session_id, const idtxflow::net::model::PrimEdit& edit,
                        const std::string& from_client_id) override;
    void on_snapshot_complete(const std::string& session_id) override;
    void on_layer_reloaded(const std::string& session_id, const std::string& usd_path,
                           const std::string& file_url) override;
    void on_reconnected(const std::string& session_id) override;
    /// Emit the correlated result; IDs outside Godot's positive integer range become zero/Unknown.
    void on_ack(const std::string& session_id, uint64_t request_id, idtxflow::net::model::RequestKind request_kind,
                bool ok, const std::string& error) override;
    /// Emit prim_created; IDs outside Godot's positive integer range become zero.
    void on_prim_created(const std::string& session_id, const std::string& prim_path, uint64_t request_id) override;
    void on_socket_error(const std::string& session_id, const std::string& code, const std::string& message) override;
    void on_disconnected(const std::string& session_id, idtxflow::net::model::CloseReason reason, int code,
                         const std::string& text) override;

  protected:
    static void _bind_methods();

  private:
    IDTX_LOG_CATEGORY("IdtxClient")

    // Bound methods: the dispatcher drain (call_deferred target), the per-frame
    // tick (process_frame signal target), and a deferred bootstrap that retries
    // the process_frame connection until the SceneTree exists.
    void _drain_dispatch();
    void _on_process_frame();
    void _bootstrap_ticker();

    // Tree-lifecycle slots for a session's stage node. The stage node rebuilds
    // its USD stage + child nodes on its own _exit_tree/_enter_tree cycle, so the
    // bridge is dropped when the stage unloads and rebuilt when it loads again,
    // otherwise it would outlive (or point past) the stage it wraps.
    void _on_stage_unloading(const godot::String& session_id);
    void _on_stage_loaded(bool success, const godot::String& session_id);
    // Build the StageBridge for a session's node and hand it to the engine. This
    // is the general "start the bridge" step; detach_bridge is its inverse.
    void attach_bridge(const std::string& session_id);
    void detach_bridge(const std::string& session_id);

    // The stage node bound to @p session_id, or null.
    godot::Node* bound_node(const std::string& session_id) const;
    // Signal targets for the stage nodes reload_ rebuilds: Godot delivers signals
    // only to Godot objects, so they forward to the controller.
    void _on_node_reload_finished(bool success, const godot::String& session_id, int64_t node_id);
    void _on_node_reload_cancelled(const godot::String& session_id, int64_t node_id);

    // Per-request completion queues (FIFO). A request enqueues its Callable (only
    // if valid) when issued; the matching observer result pops the front and
    // invokes it with the result Dictionary, skipping a target that has since
    // been freed. Each op has its own queue so concurrent requests of different
    // kinds never cross-talk.
    void resolve_next(std::vector<godot::Callable>& queue, const godot::Dictionary& result);
    godot::Dictionary make_error_result(int http_code, const godot::String& error_code,
                                        const godot::String& message) const;

    std::vector<godot::Callable> login_cbs_;
    std::vector<godot::Callable> health_cbs_;
    std::vector<godot::Callable> thumbnail_cbs_;
    std::vector<godot::Callable> list_cbs_;
    std::vector<godot::Callable> create_cbs_;
    std::vector<godot::Callable> join_cbs_;
    std::vector<godot::Callable> bindings_cbs_;
    std::vector<godot::Callable> session_details_cbs_;
    std::vector<godot::Callable> commit_cbs_;
    std::vector<godot::Callable> download_exists_cbs_;
    std::vector<godot::Callable> thumbnail_exists_cbs_;

    static IdtxClient* singleton_;

    bool initialized_ = false;

    std::unique_ptr<idtxflow::collab::Dispatcher> dispatcher_;
    std::unique_ptr<idtxflow::collab::Ticker> ticker_;
    std::unique_ptr<idtxflow::net::ports::ITransportFactory> transport_factory_;
    idtxflow::net::AgnosticTransports transports_;

    // Per-session sync state, keyed by session id. Records the node it is bound
    // to (by ObjectID, stable across the node's _exit_tree/_enter_tree cycle) and
    // the remote flag. The StageBridge is owned by the node, not here; `attached`
    // tracks whether this session's bridge is currently attached to the engine.
    struct SessionBinding
    {
        uint64_t node_id = 0; // Godot ObjectID of the bound UsdStageNode3D
        bool remote = false;
        bool attached = false; // bridge currently attached to the engine
    };
    std::map<std::string, SessionBinding> bindings_;

    idtxflow::net::CollabEngine engine_;

    // Rebuilds a session's stage nodes after a layer reload or a reconnect and
    // reports when the engine may ask for the session's state again.
    idtxflow::collab::StageReloadController reload_;
};

VARIANT_ENUM_CAST(IdtxClient::RequestKind);
