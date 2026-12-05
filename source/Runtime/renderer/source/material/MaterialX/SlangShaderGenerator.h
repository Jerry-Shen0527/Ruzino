//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef RUZINO_SLANGSHADERGENERATOR_H
#define RUZINO_SLANGSHADERGENERATOR_H

/// @file
/// SLANG shader generator

#include <MaterialXGenSlang/SlangShaderGenerator.h>

#include "Export.h"

MATERIALX_NAMESPACE_BEGIN

/// MaterialX hardware generation with Ruzino's Slang callable interface.
class HD_RUZINO_API RuzinoSlangShaderGenerator : public SlangShaderGenerator {
   public:
    /// Constructor.
    RuzinoSlangShaderGenerator(TypeSystemPtr typeSystem = nullptr);

    /// Creator function.
    /// If a TypeSystem is not provided it will be created internally.
    /// Optionally pass in an externally created TypeSystem here,
    /// if you want to keep type descriptions alive after the lifetime
    /// of the shader generator.
    static ShaderGeneratorPtr create(TypeSystemPtr typeSystem = nullptr)
    {
        return std::make_shared<RuzinoSlangShaderGenerator>(
            typeSystem ? typeSystem : TypeSystem::create());
    }

    /// Emit a shader variable.
    void emitVariableDeclaration(
        const ShaderPort* variable,
        const string& qualifier,
        GenContext& context,
        ShaderStage& stage,
        bool assignValue = true) const override;

    ShaderPtr generate(
        const string& name, ElementPtr element, GenContext& context) const override;

    ShaderNodeImplPtr createShaderNodeImplForNodeGraph(const NodeGraph& graph) const override;
    ShaderNodeImplPtr createShaderNodeImplForImplementation(const Implementation& impl) const override;

    // For slang, use import instead
    void emitLibraryInclude(
        const FilePath& filename,
        GenContext& context,
        ShaderStage& stage) const override;

   protected:
    void emitVertexStage(
        const ShaderGraph& graph,
        GenContext& context,
        ShaderStage& stage) const override;
    void emitPixelStage(
        const ShaderGraph& graph,
        GenContext& context,
        ShaderStage& stage) const override;

   private:
    HwResourceBindingContextPtr getResourceBindingContext(GenContext& context) const;
    void emitBindlessUniforms(GenContext& context, ShaderStage& stage) const;
};

MATERIALX_NAMESPACE_END

#endif
