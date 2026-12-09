#pragma once

/**
 * @file PayloadPathMapping.h
 * @brief Map prim paths between a separately converted payload view and its containing stage.
 *
 * A payload authored on /World/Item as `@asset.usda@</Root/Cube>` composes the selected
 * source root /Root/Cube onto /World/Item. This helper maps between those roots in
 * either direction; descendants retain their relative suffix. Nested views use
 * one mapping per payload boundary.
 *
 * Separate views retain source-stage paths. Payloads loaded directly into the
 * containing stage already expose containing-stage paths and need no such mapping.
 *
 * Uses only OpenUSD prim paths. Asset resolution, transform conversion and live
 * stage ownership validation belong to the caller.
 */
#include <pxr/usd/sdf/path.h>

namespace idtxflow::stage_ops
{
/// Map the selected source root onto its containing prim, without changing transform space.
struct PayloadPathMapping
{
    pxr::SdfPath selected_root;
    pxr::SdfPath holder;

    /// Return the corresponding containing-stage prim path, or empty for an unrelated/invalid path.
    pxr::SdfPath to_containing(const pxr::SdfPath& path) const
    {
        return map(path, selected_root, holder);
    }
    /// Return the corresponding selected-view prim path, or empty for an unrelated/invalid path.
    pxr::SdfPath to_source(const pxr::SdfPath& path) const
    {
        return map(path, holder, selected_root);
    }

  private:
    static bool prim_path(const pxr::SdfPath& path)
    {
        return path.IsAbsolutePath() && path.IsPrimPath() && !path.ContainsPrimVariantSelection();
    }
    static pxr::SdfPath map(const pxr::SdfPath& path, const pxr::SdfPath& from, const pxr::SdfPath& to)
    {
        if (!prim_path(path) || !prim_path(from) || !prim_path(to) || !path.HasPrefix(from)) return {};
        return path.ReplacePrefix(from, to);
    }
};
} // namespace idtxflow::stage_ops
