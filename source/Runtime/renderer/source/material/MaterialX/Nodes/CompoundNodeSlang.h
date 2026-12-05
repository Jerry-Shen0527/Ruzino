//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef MATERIALX_COMPOUNDNODE_SLANG_H
#define MATERIALX_COMPOUNDNODE_SLANG_H

#include <MaterialXGenShader/Shader.h>
#include <MaterialXGenShader/Nodes/CompoundNode.h>

#include "api.h"

MATERIALX_NAMESPACE_BEGIN

/// Compound node implementation
class HD_RUZINO_API CompoundNodeSlang : public CompoundNode {
   public:
    static ShaderNodeImplPtr create();

    void setValues(
        const Node& node,
        ShaderNode& shaderNode,
        GenContext& context) const override;

    void emitFunctionDefinition(
        const ShaderNode& node,
        GenContext& context,
        ShaderStage& stage) const override;

    void emitFunctionCall(
        const ShaderNode& node,
        GenContext& context,
        ShaderStage& stage) const override;
};

MATERIALX_NAMESPACE_END

#endif
