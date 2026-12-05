//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef MATERIALX_LIGHTCOMPOUNDNODESLANG_H
#define MATERIALX_LIGHTCOMPOUNDNODESLANG_H

#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Nodes/CompoundNode.h>
#include <MaterialXGenShader/Shader.h>

#include "../Export.h"

MATERIALX_NAMESPACE_BEGIN

class RuzinoSlangShaderGenerator;

/// LightCompound node implementation for SLANG
class HD_RUZINO_API LightCompoundNodeSlang : public CompoundNode {
   public:
    LightCompoundNodeSlang();

    static ShaderNodeImplPtr create();

    void initialize(const InterfaceElement& element, GenContext& context)
        override;

    void createVariables(
        const ShaderNode& node,
        GenContext& context,
        Shader& shader) const override;

    void emitFunctionDefinition(
        const ShaderNode& node,
        GenContext& context,
        ShaderStage& stage) const override;
    void emitFunctionCall(
        const ShaderNode& node,
        GenContext& context,
        ShaderStage& stage) const override;

   protected:
    VariableBlock _lightUniforms;
};

MATERIALX_NAMESPACE_END

#endif
