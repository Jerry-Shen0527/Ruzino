//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef MATERIALX_LIGHTNODESLANG_H
#define MATERIALX_LIGHTNODESLANG_H

#include "../SlangShaderGenerator.h"

MATERIALX_NAMESPACE_BEGIN

/// Light node implementation for SLANG
class HD_RUZINO_API LightNodeSlang : public HwImplementation {
   public:
    LightNodeSlang();

    static ShaderNodeImplPtr create();

    void createVariables(
        const ShaderNode& node,
        GenContext& context,
        Shader& shader) const override;

    void emitFunctionCall(
        const ShaderNode& node,
        GenContext& context,
        ShaderStage& stage) const override;
};

MATERIALX_NAMESPACE_END

#endif
