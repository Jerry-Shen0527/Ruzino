//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#include "SlangShaderGenerator.h"

#include "material/bindlessContext.h"

#include <MaterialXGenShader/Nodes/HwBlurNode.h>
#include <MaterialXGenShader/Nodes/HwHeightToNormalNode.h>
#include <MaterialXGenSlang/SlangSyntax.h>

#include <algorithm>
#include <string_view>

#include "Nodes/ClosureCompoundNodeSlang.h"
#include "Nodes/ClosureSourceCodeNodeSlang.h"
#include "Nodes/CompoundNodeSlang.h"
#include "Nodes/LightCompoundNodeSlang.h"
#include "Nodes/LightNodeSlang.h"
#include "Nodes/LightShaderNodeSlang.h"
#include "Nodes/SourceCodeNodeSlang.h"
#include "Nodes/SurfaceNodeSlang.h"
#include "Nodes/UnlitSurfaceNodeSlang.h"
const std::string SlangSamplingIncludeFilename =
    "stdlib/genslang/lib/mx_sampling.slang";

MATERIALX_NAMESPACE_BEGIN
namespace {

void registerRayTypes(Syntax& syntax)
{
    syntax.registerTypeSyntax(
        Type::FILENAME,
        std::make_shared<ScalarTypeSyntax>(
            &syntax, "Texture2D", EMPTY_STRING, EMPTY_STRING));

    syntax.registerTypeSyntax(
        Type::BSDF,
        std::make_shared<AggregateTypeSyntax>(
            &syntax,
            "BSDF",
            "BSDF(float3(0.0),float3(1.0), 0.0, 0.0)",
            EMPTY_STRING,
            EMPTY_STRING,
            "import stdlib.genslang.mx_bsdf;"));

    syntax.registerTypeSyntax(
        Type::VDF,
        std::make_shared<AggregateTypeSyntax>(
            &syntax,
            "BSDF",
            "BSDF(float3(0.0),float3(1.0), 0.0, 0.0)",
            EMPTY_STRING));

    syntax.registerTypeSyntax(
        Type::SURFACESHADER,
        std::make_shared<AggregateTypeSyntax>(
            &syntax,
            "surfaceshader",
            "surfaceshader(float3(0.0),float3(0.0))",
            EMPTY_STRING,
            EMPTY_STRING,
            "import stdlib.genslang.mx_surfaceshader;"));

    syntax.registerTypeSyntax(
        Type::VOLUMESHADER,
        std::make_shared<AggregateTypeSyntax>(
            &syntax,
            "volumeshader",
            "volumeshader(float3(0.0),float3(0.0))",
            EMPTY_STRING,
            EMPTY_STRING,
            "import stdlib.genslang.mx_volumeshader;"));

    syntax.registerTypeSyntax(
        Type::DISPLACEMENTSHADER,
        std::make_shared<AggregateTypeSyntax>(
            &syntax,
            "displacementshader",
            "displacementshader(float3(0.0),1.0)",
            EMPTY_STRING,
            EMPTY_STRING,
            "import stdlib.genslang.mx_displacementshader;"));
}

}  // namespace

RuzinoSlangShaderGenerator::RuzinoSlangShaderGenerator(TypeSystemPtr typeSystem)
    : SlangShaderGenerator(typeSystem ? typeSystem : TypeSystem::create())
{
    registerRayTypes(*_syntax);

    // <!-- <surface> -->
    registerImplementation(
        "IM_surface_" + TARGET, SurfaceNodeSlang::create);
    registerImplementation(
        "IM_surface_unlit_" + TARGET,
        UnlitSurfaceNodeSlang::create);

    // <!-- <light> -->
    registerImplementation(
        "IM_light_" + TARGET, LightNodeSlang::create);

    // <!-- <point_light> -->
    registerImplementation(
        "IM_point_light_" + TARGET,
        LightShaderNodeSlang::create);
    // <!-- <directional_light> -->
    registerImplementation(
        "IM_directional_light_" + TARGET,
        LightShaderNodeSlang::create);
    // <!-- <spot_light> -->
    registerImplementation(
        "IM_spot_light_" + TARGET,
        LightShaderNodeSlang::create);

    // <!-- <heighttonormal> -->
    registerImplementation(
        "IM_heighttonormal_vector3_" + TARGET,
        []() -> ShaderNodeImplPtr {
            return HwHeightToNormalNode::create(SlangSamplingIncludeFilename);
        });

    // <!-- <blur> -->
    const StringVec elementNames = {
        "IM_blur_float_" + TARGET,
        "IM_blur_color3_" + TARGET,
        "IM_blur_color4_" + TARGET,
        "IM_blur_vector2_" + TARGET,
        "IM_blur_vector3_" + TARGET,
        "IM_blur_vector4_" + TARGET,
    };
    registerImplementation(elementNames, []() -> ShaderNodeImplPtr {
        return HwBlurNode::create(SlangSamplingIncludeFilename);
    });
}

void RuzinoSlangShaderGenerator::emitVertexStage(
    const ShaderGraph&,
    GenContext& context,
    ShaderStage& stage) const
{
    // The renderer consumes only the pixel stage. Its bindless fetch still
    // needs the uniform layout and vertex fields published by MaterialX.
    emitBindlessUniforms(context, stage);
    if (const auto binding = getResourceBindingContext(context)) {
        binding->emitResourceBindings(
            context, stage.getOutputBlock(HW::VERTEX_DATA), stage);
    }
}

void RuzinoSlangShaderGenerator::emitPixelStage(
    const ShaderGraph& graph,
    GenContext& context,
    ShaderStage& stage) const
{
    HwResourceBindingContextPtr resourceBindingCtx =
        getResourceBindingContext(context);

    if (resourceBindingCtx) {
        resourceBindingCtx->emitDirectives(context, stage);
    }
    emitLineBreak(stage);
    emitTypeDefinitions(context, stage);
    emitConstants(context, stage);
    emitBindlessUniforms(context, stage);

    const auto& vertexData = stage.getInputBlock(HW::VERTEX_DATA);
    if (!vertexData.empty()) {
        emitLine("struct " + vertexData.getName(), stage, false);
        emitScopeBegin(stage);
        emitVariableDeclarations(
            vertexData, EMPTY_STRING, Syntax::SEMICOLON, context, stage, false);
        emitScopeEnd(stage, true);
        emitLineBreak(stage);
    }

    emitLibraryInclude("stdlib/genslang/lib/mx_math.slang", context, stage);
    emitLineBreak(stage);

    const auto* uv_transform = context.getOptions().fileTextureVerticalFlip
                                   ? "mx_transform_uv_vflip"
                                   : "mx_transform_uv";
    _tokenSubstitutions[T_FILE_TRANSFORM_UV] = string(uv_transform) + ".glsl";
    if (context.getOptions().hwAmbientOcclusion) {
        emitLibraryInclude(
            string("stdlib/genslang/lib/") + uv_transform + ".slang",
            context,
            stage);
    }
    _tokenSubstitutions[HW::T_TEX_SAMPLER_SIGNATURE] = "SamplerTexture2D tex_sampler";
    _tokenSubstitutions[HW::T_TEX_SAMPLER_SAMPLER2D] = "tex_sampler";

    emitFunctionDefinitions(graph, context, stage);

    const ShaderGraphOutputSocket* outputSocket = graph.getOutputSocket();

    // Add main function
    setFunctionName("main", stage);

    _tokenSubstitutions[HW::T_VIEW_POSITION] = "vd." + HW::POSITION_WORLD;

    emitLine("void fetch_shader_data(", stage, false);

    const VariableBlock& outputs = stage.getOutputBlock(HW::PIXEL_OUTPUTS);
    emitVariableDeclarations(
        outputs,
        _syntax->getOutputQualifier(),
        Syntax::COMMA,
        context,
        stage,
        false);

    emitLine("in uint material_params_index, ", stage, false);
    emitLine("inout uint shader_type_id, ", stage, false);
    emitLine("in MaterialDataBlob data, ", stage, false);
    emitLine("in VertexInfo vertexInfo)", stage, false);

    emitFunctionBodyBegin(graph, context, stage);

    if (const auto binding = context.getUserData<Ruzino::BindlessContext>(
            HW::USER_DATA_BINDING_CONTEXT)) {
        binding->emit_data_loads(context, stage);
    }

    if (graph.hasClassification(ShaderNode::Classification::CLOSURE) &&
        !graph.hasClassification(ShaderNode::Classification::SHADER)) {
        // Handle the case where the graph is a direct closure.
        // We don't support rendering closures without attaching
        // to a surface shader, so just output black.
        emitLine(
            outputSocket->getVariable() + " = float4(0.0, 0.0, 0.0, 1.0)",
            stage);
    }
    else if (context.getOptions().hwWriteDepthMoments) {
        emitLine(
            outputSocket->getVariable() +
                " = float4(mx_compute_depth_moments(), 0.0, 1.0)",
            stage);
    }
    else if (context.getOptions().hwWriteAlbedoTable) {
        emitLine(
            outputSocket->getVariable() +
                " = float4(mx_generate_dir_albedo_table(), 1.0)",
            stage);
    }
    else if (context.getOptions().hwWriteEnvPrefilter) {
        emitLine(
            outputSocket->getVariable() +
                " = float4(mx_generate_prefilter_env(), 1.0)",
            stage);
    }
    else {
        // Add all function calls.
        //
        // Surface shaders need special handling.
        if (graph.hasClassification(
                ShaderNode::Classification::SHADER |
                ShaderNode::Classification::SURFACE)) {
            // Emit all texturing nodes. These are inputs to any
            // closure/shader nodes and need to be emitted first.
            emitFunctionCalls(
                graph, context, stage, ShaderNode::Classification::TEXTURE);

            // Emit function calls for "root" closure/shader nodes.
            // These will internally emit function calls for any dependent
            // closure nodes upstream.
            for (ShaderGraphOutputSocket* socket : graph.getOutputSockets()) {
                if (socket->getConnection()) {
                    const ShaderNode* upstream =
                        socket->getConnection()->getNode();
                    if (upstream->getParent() == &graph &&
                        (upstream->hasClassification(
                             ShaderNode::Classification::CLOSURE) ||
                         upstream->hasClassification(
                             ShaderNode::Classification::SHADER))) {
                        emitFunctionCall(*upstream, context, stage);
                    }
                }
            }
        }
        else {
            // No surface shader graph so just generate all
            // function calls in order.
            emitFunctionCalls(graph, context, stage);
        }  // Emit final output
        const ShaderOutput* outputConnection = outputSocket->getConnection();
        if (outputConnection) {
            string finalOutput = outputConnection->getVariable();

            if (graph.hasClassification(ShaderNode::Classification::SURFACE)) {
                if (context.getOptions().hwTransparency) {
                    emitLine(
                        "float outAlpha = clamp(1.0 - dot(" + finalOutput +
                            ".transparency, float3(0.3333)), 0.0, 1.0)",
                        stage);
                    emitLine(
                        outputSocket->getVariable() + " = float4(" +
                            finalOutput + ".color, outAlpha)",
                        stage);
                    emitLine(
                        "if (outAlpha < " + HW::T_ALPHA_THRESHOLD + ")",
                        stage,
                        false);
                    emitScopeBegin(stage);
                    emitLine("discard", stage);
                    emitScopeEnd(stage);
                }
                else {
                    emitLine(
                        outputSocket->getVariable() + " = float4(" +
                            finalOutput + ".color," + finalOutput +
                            ".transparency.r)",
                        stage);
                }
            }
            else {
                if (!outputSocket->getType().isFloat4()) {
                    toVec4(outputSocket->getType(), finalOutput);
                }
                emitLine(
                    outputSocket->getVariable() + " = " + finalOutput, stage);
            }
        }
        else {
            string outputValue =
                outputSocket->getValue()
                    ? _syntax->getValue(
                          outputSocket->getType(), *outputSocket->getValue())
                    : _syntax->getDefaultValue(outputSocket->getType());
            if (!outputSocket->getType().isFloat4()) {
                string finalOutput = outputSocket->getVariable() + "_tmp";
                emitLine(
                    _syntax->getTypeName(outputSocket->getType()) + " " +
                        finalOutput + " = " + outputValue,
                    stage);
                toVec4(outputSocket->getType(), finalOutput);
                emitLine(
                    outputSocket->getVariable() + " = " + finalOutput, stage);
            }
            else {
                emitLine(
                    outputSocket->getVariable() + " = " + outputValue, stage);
            }
        }
    }

    // End main function
    emitFunctionBodyEnd(graph, context, stage);
}

void RuzinoSlangShaderGenerator::emitVariableDeclaration(
    const ShaderPort* variable,
    const string& qualifier,
    GenContext& context,
    ShaderStage& stage,
    bool assignValue) const
{
    if (variable->getType() == Type::FILENAME) {
        const string prefix = qualifier.empty() ? EMPTY_STRING : qualifier + " ";
        emitString(prefix + "Texture2D " + variable->getVariable(), stage);
        return;
    }
    SlangShaderGenerator::emitVariableDeclaration(
        variable, qualifier, context, stage, assignValue);
}

ShaderNodeImplPtr RuzinoSlangShaderGenerator::createShaderNodeImplForNodeGraph(
    const NodeGraph& graph) const
{
    const auto definition = graph.getNodeDef();
    const auto outputs = definition ? definition->getActiveOutputs() : vector<OutputPtr>{};
    if (outputs.empty()) {
        return SlangShaderGenerator::createShaderNodeImplForNodeGraph(graph);
    }
    const TypeDesc type = getTypeSystem()->getType(outputs.front()->getType());
    if (type == Type::LIGHTSHADER) {
        return LightCompoundNodeSlang::create();
    }
    if (type.isClosure()) {
        return ClosureCompoundNodeSlang::create();
    }
    return CompoundNodeSlang::create();
}

ShaderNodeImplPtr RuzinoSlangShaderGenerator::createShaderNodeImplForImplementation(
    const Implementation& impl) const
{
    if (!std::string_view(impl.getFile()).ends_with(".slang")) {
        return SlangShaderGenerator::createShaderNodeImplForImplementation(impl);
    }
    const auto definition = impl.getNodeDef();
    const auto outputs = definition ? definition->getActiveOutputs() : vector<OutputPtr>{};
    if (!outputs.empty() && getTypeSystem()->getType(outputs.front()->getType()).isClosure()) {
        return ClosureSourceCodeNodeSlang::create();
    }
    return SourceCodeNodeSlang::create();
}

ShaderPtr RuzinoSlangShaderGenerator::generate(
    const string& name, ElementPtr element, GenContext& context) const
{
    if (const auto binding = getResourceBindingContext(context)) {
        binding->initialize();
    }
    return SlangShaderGenerator::generate(name, element, context);
}

HwResourceBindingContextPtr RuzinoSlangShaderGenerator::getResourceBindingContext(
    GenContext& context) const
{
    return context.getUserData<HwResourceBindingContext>(HW::USER_DATA_BINDING_CONTEXT);
}

void RuzinoSlangShaderGenerator::emitBindlessUniforms(GenContext& context, ShaderStage& stage) const
{
    const auto binding = getResourceBindingContext(context);
    if (!binding) {
        SlangShaderGenerator::emitUniforms(context, stage, false);
        return;
    }
    for (const auto& item : stage.getUniformBlocks()) {
        const VariableBlock& block = *item.second;
        if (!block.empty() && block.getName() != HW::LIGHT_DATA) {
            binding->emitResourceBindings(context, block, stage);
        }
    }
}

void RuzinoSlangShaderGenerator::emitLibraryInclude(
    const FilePath& filename,
    GenContext& context,
    ShaderStage& stage) const
{
    if (!filename.asString(FilePath::FormatPosix).ends_with(".slang")) {
        SlangShaderGenerator::emitLibraryInclude(filename, context, stage);
        return;
    }
    auto name = filename;
    name.removeExtension();
    auto file_path = name.asString(FilePath::FormatPosix);

    std::ranges::replace(file_path, '/', '.');
    auto line = "import " + file_path;
    emitLine(line, stage);
}

MATERIALX_NAMESPACE_END
