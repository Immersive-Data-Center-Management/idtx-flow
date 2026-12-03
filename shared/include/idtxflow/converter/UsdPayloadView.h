#pragma once

/**
 * @file UsdPayloadView.h
 * @brief Compose a payload's selected source subtree without importing source-ancestor opinions.
 *
 * If the engine-specific layer chooses to convert deferred payload contents through separate
 * stages, each stage must represent the selected source subtree. USD selects the explicit source
 * prim or the source's defaultPrim, including its descendants; converting the whole source stage
 * would also expose unrelated siblings and inherited opinions from the source ancestors.
 *
 * This helper creates an anonymous stage that references only the selected subtree. Neutral
 * ancestors retain its source path, and a session layer carries stronger holder overrides.
 * Missing or invalid selections return an error instead of falling back to the whole stage.
 *
 * The generated view is internal conversion state. Source identity and layer lifetime remain
 * explicit so nested payloads and relative assets never use its synthetic reference as source data.
 * The retained source layer supplies the asset anchor that the anonymous root lacks; the
 * original layer stack also lets creation-spec capture distinguish source arcs from the view.
 */
#include <string>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/prim.h>

namespace idtxflow::converter
{
/// Read an authored holder transform only when every ordered operation is available at default time.
/// An unloaded payload may supply missing operations; its partial holder stack is not a complete placement.
/// Returns false without loading the payload, so callers can use the composed selected view instead.
inline bool ReadPayloadHolderTransform(const pxr::UsdPrim& holder, pxr::GfMatrix4d* matrix, bool* reset)
{
    if (!holder) return false;
    const pxr::UsdGeomXformable xform(holder);
    const auto order = xform.GetXformOpOrderAttr();
    if (!order || !order.HasAuthoredValueOpinion()) return false;
    pxr::VtTokenArray names;
    if (!order.Get(&names)) return false;
    for (const auto& token: names)
    {
        auto name = token.GetString();
        if (name == "!resetXformStack!") continue;
        if (name.rfind("!invert!", 0) == 0) name.erase(0, 8);
        const auto attribute = holder.GetAttribute(pxr::TfToken(name));
        pxr::VtValue value;
        if (!attribute || !attribute.Get(&value)) return false;
    }
    return xform.GetLocalTransformation(matrix, reset);
}

/// A missing selection means an ordinary import; an empty authored target selects defaultPrim.
struct PayloadSelection
{
    pxr::SdfPath authored_target;
    /// Destination used when preparing the holder overlay; loading must resolve the same root.
    pxr::SdfPath override_target;
    /// Failed holder preparation must not fall back to loading unmodified source contents.
    std::string error;
};

/// Original source identity retained alongside a converted stage, including anonymous payload views.
struct StageSourceContext
{
    pxr::SdfLayerRefPtr source_root_layer;
    /// Empty for ordinary whole-stage imports.
    pxr::SdfPath selected_root;
    /// Original local layer stack, excluding the synthetic reference used by conversion.
    pxr::SdfLayerHandleVector source_layers;
    pxr::ArResolverContext resolver_context;
    PayloadSelection selection;
};

/// Successful composition owns its stage and original source; failures carry an actionable diagnostic.
struct PayloadViewResult
{
    pxr::UsdStageRefPtr stage;
    StageSourceContext source_context;
    std::string error;
};

/// Open one payload source selection with the supplied stronger holder opinions. Never writes a source file.
inline PayloadViewResult OpenPayloadView(const pxr::SdfLayerRefPtr& source, const PayloadSelection& selection,
                                         const pxr::SdfLayerRefPtr& overlay,
                                         pxr::UsdStage::InitialLoadSet load_set = pxr::UsdStage::LoadNone)
{
    PayloadViewResult result;
    if (!selection.error.empty())
    {
        result.error = selection.error;
        return result;
    }
    if (!source)
    {
        result.error = "Payload source layer is unavailable";
        return result;
    }
    const auto source_stage = pxr::UsdStage::Open(source, load_set);
    if (!source_stage)
    {
        result.error = "Cannot open payload source: " + source->GetIdentifier();
        return result;
    }
    pxr::SdfPath target = selection.authored_target;
    if (target.IsEmpty())
    {
        const auto default_prim = source_stage->GetDefaultPrim();
        if (default_prim) target = default_prim.GetPath();
    }
    if (target.IsEmpty() || !target.IsAbsolutePath() || !target.IsPrimPath())
    {
        result.error = "Payload requires an absolute prim target or a valid source defaultPrim";
        return result;
    }
    // Referencing a child excludes its source ancestors. A directly authored target remains
    // usable below an over or inactive ancestor, even when the source stage cannot expose it
    // as a defined prim. Keep composed targets available for ordinary local USD assets too.
    const auto source_spec = source->GetPrimAtPath(target);
    const auto source_prim = source_stage->GetPrimAtPath(target);
    if (!source_spec && (!source_prim || !source_prim.IsDefined()))
    {
        result.error = "Payload target has no source spec or defined composed prim: " + target.GetString();
        return result;
    }
    if (!selection.override_target.IsEmpty() && selection.override_target != target)
    {
        result.error =
            "Payload target changed since holder overrides were prepared: " + selection.override_target.GetString() +
            " -> " + target.GetString();
        return result;
    }

    auto view_layer = pxr::SdfLayer::CreateAnonymous("payload_view.usda");
    // Defining neutral ancestors preserves the source namespace without importing their opinions.
    for (const auto& prefix: target.GetPrefixes())
    {
        auto spec = pxr::SdfCreatePrimInLayer(view_layer, prefix);
        if (!spec)
        {
            result.error = "Cannot create payload view path: " + prefix.GetString();
            return result;
        }
        spec->SetSpecifier(pxr::SdfSpecifierDef);
    }
    view_layer->GetPrimAtPath(target)->GetReferenceList().Add(pxr::SdfReference(source->GetIdentifier(), target));
    // An explicit null session-layer argument disables the session layer in OpenUSD.
    // Every editable payload view needs its own layer even without initial holder opinions.
    const auto session = overlay ? overlay : pxr::SdfLayer::CreateAnonymous("payload_overrides.usda");
    auto view = pxr::UsdStage::Open(view_layer, session, source_stage->GetPathResolverContext(), load_set);
    if (!view)
    {
        result.error = "Cannot compose payload view: " + source->GetIdentifier() + target.GetString();
        return result;
    }
    pxr::UsdGeomSetStageUpAxis(view, pxr::UsdGeomGetStageUpAxis(source_stage));
    pxr::UsdGeomSetStageMetersPerUnit(view, pxr::UsdGeomGetStageMetersPerUnit(source_stage));
    view->SetTimeCodesPerSecond(source_stage->GetTimeCodesPerSecond());
    view->SetFramesPerSecond(source_stage->GetFramesPerSecond());
    view->SetStartTimeCode(source_stage->GetStartTimeCode());
    view->SetEndTimeCode(source_stage->GetEndTimeCode());
    result.stage = std::move(view);
    result.source_context.source_root_layer = source;
    result.source_context.selected_root = target;
    result.source_context.source_layers = source_stage->GetLayerStack(false);
    result.source_context.resolver_context = source_stage->GetPathResolverContext();
    result.source_context.selection = selection;
    return result;
}
} // namespace idtxflow::converter
