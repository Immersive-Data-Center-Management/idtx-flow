#pragma once

#include <godot_cpp/classes/node3d.hpp>

class UsdStageNode3D;

namespace idtxflow
{
namespace net
{
namespace ports
{
struct IStageBridge;
}
} // namespace net

namespace collab
{
/// Authors a Godot transform change on a converted node into a USD stage via
/// its authoring bridge. The owning stage + its bridge are resolved by the
/// caller (the UsdStageNode3D); this type applies the author decision: author
/// the node's local transform when a session drives the stage or local authoring is enabled
class StageEditController
{
  public:
    StageEditController(UsdStageNode3D& owner, net::ports::IStageBridge* bridge);

    /// Validate the current representation and restore unsupported movements.
    /// Author supported local transforms when a session drives the stage or
    /// authoring_enabled is set; otherwise accept display-only movement.
    void author_from_node(godot::Node3D* child, bool authoring_enabled);

  private:
    UsdStageNode3D& owner_;
    net::ports::IStageBridge* bridge_ = nullptr; // non-owning; the node owns it
};

} // namespace collab
} // namespace idtxflow
