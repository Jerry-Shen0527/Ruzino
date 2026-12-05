//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#ifndef MATERIALX_SOURCECODENODESLANG_H
#define MATERIALX_SOURCECODENODESLANG_H

#include <MaterialXGenShader/Nodes/SourceCodeNode.h>

#include "api.h"

MATERIALX_NAMESPACE_BEGIN

/// @class SourceCodeNodeSlang
/// Implemention for a node using data-driven static source code.
/// This is the default implementation used for all nodes that
/// do not have a custom ShaderNodeImpl class.
class HD_RUZINO_API SourceCodeNodeSlang : public SourceCodeNode {
   public:
    static ShaderNodeImplPtr create();

    void emitFunctionDefinition(
        const ShaderNode& node,
        GenContext& context,
        ShaderStage& stage) const override;
   protected:
    void resolveSourceCode(
        const InterfaceElement& element,
        GenContext& context) override;
};

MATERIALX_NAMESPACE_END

#endif
