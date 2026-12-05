//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#include "ClosureCompoundNodeSlang.h"

#include <MaterialXCore/Definition.h>
#include <MaterialXCore/Node.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenHw/HwShaderGenerator.h>
#include <MaterialXGenShader/ShaderGenerator.h>

#include <unordered_set>

#include "material/bindlessContext.h"

MATERIALX_NAMESPACE_BEGIN
using Ruzino::MaterialKind;

ShaderNodeImplPtr ClosureCompoundNodeSlang::create()
{
    return std::make_shared<ClosureCompoundNodeSlang>();
}

void ClosureCompoundNodeSlang::initialize(
    const InterfaceElement& element,
    GenContext& context)
{
    CompoundNode::initialize(element, context);
    if (const auto definition = static_cast<const NodeGraph&>(element).getNodeDef()) {
        material_kind_ =
            Ruzino::material_kind_from_category(definition->getNodeString());
    }
}

void ClosureCompoundNodeSlang::addClassification(ShaderNode& node) const
{
    // Add classification from the graph implementation.
    node.addClassification(_rootGraph->getClassification());
}

void ClosureCompoundNodeSlang::emitFunctionDefinition(
    const ShaderNode& node,
    GenContext& context,
    ShaderStage& stage) const
{
    DEFINE_SHADER_STAGE(stage, Stage::PIXEL)
    {
        const ShaderGenerator& shadergen = context.getShaderGenerator();
        const Syntax& syntax = shadergen.getSyntax();

        if (material_kind_ != MaterialKind::Fallback) {
            // Built-in surface scattering is implemented in shared modules.
            emitOpacityFetchFunctionDefinition(node, context, stage);
            return;
        }

        // Emit functions for all child nodes
        shadergen.emitFunctionDefinitions(*_rootGraph, context, stage);

        string delim = "";

        // Begin function signature
        shadergen.emitLineBegin(stage);

        shadergen.emitString("void " + _functionName + "(", stage);

        if (context.getShaderGenerator().nodeNeedsClosureData(node)) {
            shadergen.emitString(
                delim + HW::CLOSURE_DATA_TYPE + " " + HW::CLOSURE_DATA_ARG +
                    ", ",
                stage);
        }

        auto& vertexData = stage.getInputBlock(HW::VERTEX_DATA);
        if (!vertexData.empty()) {
            shadergen.emitString(
                delim + vertexData.getName() + " " + vertexData.getInstance(),
                stage);
            delim = ", ";
        }

        const string& type = syntax.getTypeName(Type::VECTOR3);
        shadergen.emitString(delim + type + " " + HW::DIR_L, stage);
        shadergen.emitString(", " + type + " " + HW::DIR_V, stage);
        // eta
        shadergen.emitString(delim + "uint eta_flipped", stage);

        // Add all inputs
        for (ShaderGraphInputSocket* inputSocket :
             _rootGraph->getInputSockets()) {
            shadergen.emitString(
                delim + syntax.getTypeName(inputSocket->getType()) + " " +
                    inputSocket->getVariable(),
                stage);
            delim = ", ";
        }

        // Add all outputs
        for (ShaderGraphOutputSocket* outputSocket :
             _rootGraph->getOutputSockets()) {
            shadergen.emitString(
                delim + syntax.getOutputTypeName(outputSocket->getType()) +
                    " " + outputSocket->getVariable(),
                stage);
            delim = ", ";
        }

        // End function signature
        shadergen.emitString(")", stage);
        shadergen.emitLineEnd(stage, false);

        // Begin function body
        shadergen.emitFunctionBodyBegin(*_rootGraph, context, stage);

        // Emit all texturing nodes. These are inputs to the
        // closure nodes and need to be emitted first.
        shadergen.emitFunctionCalls(
            *_rootGraph, context, stage, ShaderNode::Classification::TEXTURE);

        // Emit function calls for internal closures nodes connected to the
        // graph sockets. These will in turn emit function calls for any
        // dependent closure nodes upstream.
        for (ShaderGraphOutputSocket* outputSocket :
             _rootGraph->getOutputSockets()) {
            if (outputSocket->getConnection()) {
                const ShaderNode* upstream =
                    outputSocket->getConnection()->getNode();
                if (upstream->getParent() == _rootGraph.get() &&
                    (upstream->hasClassification(
                         ShaderNode::Classification::CLOSURE) ||
                     upstream->hasClassification(
                         ShaderNode::Classification::SHADER))) {
                    shadergen.emitFunctionCall(*upstream, context, stage);
                }
            }
        }

        // Emit final results
        for (ShaderGraphOutputSocket* outputSocket :
             _rootGraph->getOutputSockets()) {
            const string result =
                shadergen.getUpstreamResult(outputSocket, context);
            shadergen.emitLine(
                outputSocket->getVariable() + " = " + result, stage);
        }

        // End function body
        shadergen.emitFunctionBodyEnd(*_rootGraph, context, stage);
    }
}

void ClosureCompoundNodeSlang::emitOpacityFetchFunctionDefinition(
    const ShaderNode& node,
    GenContext& context,
    ShaderStage& stage) const
{
    const ShaderGenerator& shadergen = context.getShaderGenerator();

    shadergen.emitLineBreak(stage);
    if (material_kind_ == MaterialKind::UsdPreviewSurface) {
        shadergen.emitLine("import Scene.UsdPreviewSurfaceOpacity", stage);
    }
    shadergen.emitComment(
        "Opacity fetch function - computes opacity from material graph", stage);

    // Emit function signature
    shadergen.emitLine("void fetch_shader_opacity(", stage, false);
    shadergen.emitLine("    inout uint material_params_index,", stage, false);
    shadergen.emitLine("    inout uint shader_type_id,", stage, false);
    shadergen.emitLine("    inout float3 opacityColor,", stage, false);
    shadergen.emitLine("    inout float shadowOpacity,", stage, false);
    shadergen.emitLine("    in MaterialDataBlob data,", stage, false);
    shadergen.emitLine("    in VertexInfo vertexInfo)", stage, false);
    shadergen.emitScopeBegin(stage);

    if (const auto binding = context.getUserData<Ruzino::BindlessContext>(
            HW::USER_DATA_BINDING_CONTEXT)) {
        binding->emit_data_loads(context, stage);
    }

    const auto* opacity = node.getInput("opacity");
    const auto* mode = node.getInput("opacityMode");
    const auto* threshold = node.getInput("opacityThreshold");

    const auto* output = node.getParent()->getOutputSocket()->getConnection();
    if (output && output->getNode() == &node) {
        if (const auto binding = context.getUserData<Ruzino::BindlessContext>(
                HW::USER_DATA_BINDING_CONTEXT)) {
            // Only direct uniforms have a value that scene sync can prove
            // independently of the hit location and the rest of the graph.
            const auto& mappings = binding->get_parameter_mappings();
            const auto uniform_location = [&](const ShaderInput* input,
                                              TypeDesc type)
                -> std::optional<unsigned int> {
                if (!input || !input->getConnection() ||
                    input->getConnection()->getNode() != node.getParent() ||
                    input->getType() != type) {
                    return std::nullopt;
                }
                const auto entry =
                    mappings.find(shadergen.getUpstreamResult(input, context));
                if (entry == mappings.end() || entry->second.parameterType != type) {
                    return std::nullopt;
                }
                return entry->second.dataLocation;
            };
            const bool preview = material_kind_ == MaterialKind::UsdPreviewSurface;
            binding->opacity_bindings.opacity =
                uniform_location(opacity, preview ? Type::FLOAT : Type::COLOR3);
            if (preview) {
                binding->opacity_bindings.threshold =
                    uniform_location(threshold, Type::FLOAT);
            }
        }
    }

    // Use the same topological ordering and node implementations as the
    // full material fetch. Only evaluate the inputs needed for opacity.
    std::unordered_set<const ShaderNode*> dependencies;
    auto collect_dependencies = [&](auto&& collect, const ShaderInput* input)
        -> void {
        if (!input) {
            return;
        }
        const auto* upstream = input->getConnectedSibling();
        if (!upstream || !dependencies.insert(upstream).second) {
            return;
        }
        for (const auto* upstream_input : upstream->getInputs()) {
            collect(collect, upstream_input);
        }
    };
    collect_dependencies(collect_dependencies, opacity);
    collect_dependencies(collect_dependencies, mode);
    collect_dependencies(collect_dependencies, threshold);
    for (const auto* upstream : node.getParent()->getNodes()) {
        if (dependencies.contains(upstream)) {
            shadergen.emitFunctionCall(*upstream, context, stage);
        }
    }

    if (opacity && opacity->getType() == Type::COLOR3) {
        shadergen.emitLineBegin(stage);
        shadergen.emitString("opacityColor = ", stage);
        shadergen.emitInput(opacity, context, stage);
        shadergen.emitLineEnd(stage);
        shadergen.emitLine(
            "float opacity_value = dot(opacityColor, "
            "float3(0.212671, 0.715160, 0.072169))", stage);
    }
    else {
        shadergen.emitLineBegin(stage);
        shadergen.emitString("float opacity_value = ", stage);
        if (opacity) {
            shadergen.emitInput(opacity, context, stage);
        }
        else {
            shadergen.emitString("1.0", stage);
        }
        shadergen.emitLineEnd(stage);
        shadergen.emitLine("opacityColor = float3(opacity_value)", stage);
    }

    if (material_kind_ == MaterialKind::UsdPreviewSurface) {
        shadergen.emitLineBegin(stage);
        shadergen.emitString(
            "UsdPreviewSurfaceOpacity surface_opacity = "
            "usd_preview_surface_opacity(opacity_value, ",
            stage);
        if (mode) {
            shadergen.emitInput(mode, context, stage);
        }
        else {
            shadergen.emitString("0", stage);
        }
        shadergen.emitString(", ", stage);
        if (threshold) {
            shadergen.emitInput(threshold, context, stage);
        }
        else {
            shadergen.emitString("0.0", stage);
        }
        shadergen.emitString(")", stage);
        shadergen.emitLineEnd(stage);
        shadergen.emitLine("opacity_value = surface_opacity.coverage", stage);
        shadergen.emitLine("opacityColor = float3(opacity_value)", stage);
        shadergen.emitLine("shadowOpacity = surface_opacity.shadow_opacity", stage);
    }
    else {
        shadergen.emitLine("shadowOpacity = opacity_value", stage);
    }

    shadergen.emitLineBreak(stage);
    shadergen.emitLine(
        "    shader_type_id = " +
            std::to_string(static_cast<uint32_t>(material_kind_)) + ";",
        stage,
        false);
    shadergen.emitLine(
        "    material_params_index = asuint(opacity_value);", stage, false);
    shadergen.emitScopeEnd(stage, false);
    shadergen.emitLineBreak(stage);
}

void ClosureCompoundNodeSlang::emitFunctionCall(
    const ShaderNode& node,
    GenContext& context,
    ShaderStage& stage) const
{
    const ShaderGenerator& shadergen = context.getShaderGenerator();

    DEFINE_SHADER_STAGE(stage, Stage::VERTEX)
    {
        // Emit function calls for all child nodes to the vertex shader stage
        shadergen.emitFunctionCalls(*_rootGraph, context, stage);
    }

    DEFINE_SHADER_STAGE(stage, Stage::PIXEL)
    {
        // Emit calls for any closure dependencies upstream from this node.
        shadergen.emitDependentFunctionCalls(
            node, context, stage, ShaderNode::Classification::CLOSURE);

        //// Declare the output variables
        emitOutputVariables(node, context, stage);

        if (material_kind_ == MaterialKind::StandardSurface) {
            // Use packStandardSurfaceMaterialParams to create optimized
            // structure

            // Match the packing function's argument order. MaterialX populates
            // each named shader input from the selected NodeDef and instance.
            static const std::vector<string> paramNames = {
                "base",
                "base_color",
                "diffuse_roughness",
                "metalness",
                "specular",
                "specular_color",
                "specular_roughness",
                "specular_IOR",
                "specular_anisotropy",
                "specular_rotation",
                "transmission",
                "transmission_color",
                "transmission_depth",
                "transmission_scatter",
                "transmission_scatter_anisotropy",
                "transmission_dispersion",
                "transmission_extra_roughness",
                "subsurface",
                "subsurface_color",
                "subsurface_radius",
                "subsurface_scale",
                "subsurface_anisotropy",
                "sheen",
                "sheen_color",
                "sheen_roughness",
                "coat",
                "coat_color",
                "coat_roughness",
                "coat_anisotropy",
                "coat_rotation",
                "coat_IOR",
                "coat_normal",
                "coat_affect_color",
                "coat_affect_roughness",
                "thin_film_thickness",
                "thin_film_IOR",
                "emission",
                "emission_color",
                "opacity",
                "thin_walled",
                "normal",
                "tangent"
            };

            // Begin function call to packStandardSurfaceMaterialParams
            shadergen.emitLineBegin(stage);
            shadergen.emitString(
                "PackedStandardSurfaceMaterialParams params = "
                "packStandardSurfaceMaterialParams(",
                stage);
            shadergen.emitLineEnd(stage, false);

            for (size_t i = 0; i < paramNames.size(); ++i) {
                const auto& name = paramNames[i];
                shadergen.emitLineBegin(stage);
                shadergen.emitString("    ", stage);
                if (const auto* input = node.getInput(name)) {
                    shadergen.emitInput(input, context, stage);
                }
                else if (name == "thin_walled") {
                    shadergen.emitString("false", stage);
                }
                else if (name == "normal") {
                    shadergen.emitString("vd.normalW", stage);
                }
                else if (name == "tangent") {
                    shadergen.emitString("vd.tangentW", stage);
                }
                else {
                    throw ExceptionShaderGenError(
                        "Missing standard_surface input '" + name + "'");
                }
                if (i + 1 < paramNames.size()) {
                    shadergen.emitString(",", stage);
                }
                shadergen.emitLineEnd(stage, false);
            }

            // Close function call
            shadergen.emitLine(");", stage);

            // Write params to buffer using reinterpret cast
            shadergen.emitLine(
                "materialParamsBuffer[material_params_index] = "
                "reinterpret<MaterialParams>(params);",
                stage);
            shadergen.emitLine("shader_type_id = 0;", stage);
        }
        else if (material_kind_ == MaterialKind::UsdPreviewSurface) {
            // Fill PreviewSurfaceMaterialParams
            shadergen.emitLine(
                "PreviewSurfaceMaterialParams params = {};", stage);

            // Match fields of the packed Preview Surface parameters by name.
            static const std::vector<string> paramNames = {
                "diffuseColor",         // 0
                "emissiveColor",        // 1
                "useSpecularWorkflow",  // 2
                "specularColor",        // 3
                "metallic",             // 4
                "roughness",            // 5
                "clearcoat",            // 6
                "clearcoatRoughness",   // 7
                "opacity",              // 8
                "opacityMode",          // 9
                "opacityThreshold",     // 10
                "ior",                  // 11
                "normal",               // 12
                "displacement",         // 13
                "occlusion"             // 14
            };

            for (const auto& name : paramNames) {
                const auto* input = node.getInput(name);
                if (!input) {
                    continue;
                }
                shadergen.emitLineBegin(stage);
                shadergen.emitString("params." + name + " = ", stage);
                shadergen.emitInput(input, context, stage);
                shadergen.emitLineEnd(stage);
            }

            // Write params to buffer using reinterpret cast
            shadergen.emitLine(
                "materialParamsBuffer[material_params_index] = "
                "reinterpret<MaterialParams>(params);",
                stage);
            shadergen.emitLine("shader_type_id = 1;", stage);
        }
        else {
        }
    }
}

MATERIALX_NAMESPACE_END
