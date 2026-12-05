//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#include "SourceCodeNodeSlang.h"

#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/ShaderGenerator.h>
#include <MaterialXGenShader/ShaderStage.h>

MATERIALX_NAMESPACE_BEGIN

ShaderNodeImplPtr SourceCodeNodeSlang::create()
{
    return std::make_shared<SourceCodeNodeSlang>();
}

namespace {

MaterialX::FilePath getRelative(
    const MaterialX::FilePath& path,
    const MaterialX::FilePath& searchPath)
{
    // Normalize both paths first to ensure consistent comparison
    MaterialX::FilePath normalizedPath = path.getNormalized();
    MaterialX::FilePath normalizedSearchPath = searchPath.getNormalized();

    // If the path is already relative, just return it
    if (!normalizedPath.isAbsolute()) {
        return normalizedPath;
    }

    // Convert both paths to strings with the same format for comparison
    string pathStr = normalizedPath.asString(FilePath::FormatPosix);
    string searchPathStr = normalizedSearchPath.asString(FilePath::FormatPosix);

    // Check if the path starts with the search path
    if (pathStr.find(searchPathStr) == 0) {
        // Path is within searchPath, so extract the relative part
        string relativePart = pathStr.substr(searchPathStr.length());

        // Remove leading slash if present
        if (!relativePart.empty() &&
            (relativePart[0] == '/' || relativePart[0] == '\\')) {
            relativePart = relativePart.substr(1);
        }

        return FilePath(relativePart);
    }

    // If the path isn't under the search path, return the original path
    return path;
}

}  // namespace

void SourceCodeNodeSlang::resolveSourceCode(
    const InterfaceElement& element,
    GenContext& context)
{
    SourceCodeNode::resolveSourceCode(element, context);
    _sourceFilename = getRelative(
        _sourceFilename,
        FilePath::getCurrentPath() /
            FilePath("usd/hd_RUZINO/resources/libraries"));
}

void SourceCodeNodeSlang::emitFunctionDefinition(
    const ShaderNode&,
    GenContext& context,
    ShaderStage& stage) const
{
    DEFINE_SHADER_STAGE(stage, Stage::PIXEL)
    {
        if (!_functionSource.empty() && !_sourceFilename.isEmpty()) {
            stage.addSourceDependency(_sourceFilename);
            if (!_inlined) {
                const ShaderGenerator& shadergen = context.getShaderGenerator();
                shadergen.emitLibraryInclude(_sourceFilename, context, stage);
                shadergen.emitLineBreak(stage);
            }
        }
    }
}

MATERIALX_NAMESPACE_END
