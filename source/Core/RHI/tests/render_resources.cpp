#include "RHI/ResourceManager/render_resources.hpp"

#include <gtest/gtest.h>

#include <thread>

#include "RHI/internal/nvrhi_equality.hpp"

namespace {
using namespace Ruzino;
using namespace nvrhi;

class RenderResourcesTest : public testing::Test {
   protected:
    static void SetUpTestSuite()
    {
        ASSERT_EQ(RHI::init(), 0);
        ASSERT_NE(RHI::get_device(), nullptr);
    }
    static void TearDownTestSuite()
    {
        EXPECT_EQ(RHI::shutdown(), 0);
    }

    IDevice* device = RHI::get_device();
    TextureDesc texture = TextureDesc()
                              .setWidth(16)
                              .setHeight(16)
                              .setFormat(Format::RGBA8_UNORM)
                              .setInitialState(ResourceStates::ShaderResource)
                              .setKeepInitialState(true);
    BufferDesc buffer = BufferDesc()
                            .setByteSize(256)
                            .setStructStride(16)
                            .setInitialState(ResourceStates::ShaderResource)
                            .setKeepInitialState(true);

    BindingLayoutDesc layout(uint16_t count = 1)
    {
        return BindingLayoutDesc()
            .setVisibility(ShaderType::Compute)
            .addItem(BindingLayoutItem::Texture_SRV(0).setSize(count));
    }

    BindingSetDesc bind(ITexture* image)
    {
        return BindingSetDesc().addItem(BindingSetItem::Texture_SRV(0, image));
    }
};

TEST_F(RenderResourcesTest, LayoutArrayAndLivenessArePartOfIdentity)
{
    RenderResources resources;
    resources.set_device(device);
    auto a = device->createBindingLayout(layout(2));
    auto b = device->createBindingLayout(layout(2));
    auto x = device->createTexture(texture);
    auto y = device->createTexture(texture);
    auto desc = bind(x);
    desc.addItem(BindingSetItem::Texture_SRV(0, y));
    desc.bindings[1].arrayElement = 1;
    auto first = resources.create(desc, a);
    auto other = resources.create(desc, b);
    ASSERT_TRUE(first && other);
    EXPECT_NE(first.Get(), other.Get());
    EXPECT_EQ(other.Get(), resources.create(desc, b).Get());
    EXPECT_EQ(first.Get(), resources.create(desc, a).Get());

    // Both descriptors are valid. Only the array indices change.
    desc.bindings[0].arrayElement = 1;
    desc.bindings[1].arrayElement = 0;
    auto swapped = resources.create(desc, a);
    ASSERT_TRUE(swapped);
    EXPECT_NE(first.Get(), swapped.Get());
    EXPECT_EQ(swapped->getDesc()->bindings[0].arrayElement, 1u);
    desc.trackLiveness = false;
    auto borrowed = resources.create(desc, a);
    ASSERT_TRUE(borrowed);
    EXPECT_FALSE(borrowed->getDesc()->trackLiveness);
    EXPECT_NE(borrowed.Get(), resources.create(desc, a).Get());
    const auto stats = resources.stats().bindings;
    EXPECT_EQ(stats.entries, 3u);
    EXPECT_EQ(stats.hits, 2u);
    EXPECT_EQ(stats.misses, 3u);
}

TEST_F(RenderResourcesTest, LruAndEvictionReleaseOnlyCacheReferences)
{
    BindingSetCache cache(2);
    auto a = device->createBindingLayout(layout());
    auto b = device->createBindingLayout(layout());
    auto x = device->createTexture(texture);
    auto y = device->createTexture(texture);
    auto first = cache.get(device, bind(x), a);
    auto second = cache.get(device, bind(x), b);
    EXPECT_EQ(first.Get(), cache.get(device, bind(x), a).Get());
    auto third = cache.get(device, bind(y), a);
    EXPECT_EQ(cache.stats().evictions, 1u);
    EXPECT_EQ(first.Get(), cache.get(device, bind(x), a).Get());
    EXPECT_NE(second.Get(), cache.get(device, bind(x), b).Get());
    cache.invalidate(x);
    EXPECT_EQ(cache.stats().entries, 0u);
    EXPECT_EQ(first->getLayout(), a.Get());
    EXPECT_EQ(second->getDesc()->bindings[0].resourceHandle, x.Get());
    EXPECT_EQ(third->getDesc()->bindings[0].resourceHandle, y.Get());
}

TEST_F(RenderResourcesTest, ScratchIsReturnedAndPublishedOutputStaysExclusive)
{
    RenderResources resources;
    resources.set_device(device);
    TextureHandle output, scratch;
    std::unique_ptr<RenderResources::CommandListLease> context;
    {
        RenderResources::Pass pass(resources);
        EXPECT_THROW(
            { RenderResources::Pass nested(resources); }, std::logic_error);
        output = resources.create(texture);
        scratch = resources.create(texture);
        EXPECT_NE(scratch.Get(), output.Get());
        pass.publish(output.Get());
        pass.publish(output.Get());
        auto temp = resources.create(buffer);
        auto command = resources.create(CommandListDesc{});
        context =
            std::make_unique<RenderResources::CommandListLease>(resources);
        pass.submitted();
    }
    EXPECT_TRUE(resources.owns(output));
    EXPECT_FALSE(resources.owns(scratch));
    EXPECT_EQ(resources.stats().commands.active, 1u);
    EXPECT_EQ(resources.stats().commands.idle, 1u);
    EXPECT_EQ(resources.stats().buffers.idle, 1u);
    auto next = resources.create(texture);
    EXPECT_EQ(next.Get(), scratch.Get());
    context.reset();
    resources.release(output);
    resources.release(next);
    resources.release(next);
    EXPECT_EQ(resources.stats().textures.idle, 2u);
    EXPECT_EQ(resources.stats().textures.active, 0u);
    EXPECT_EQ(resources.stats().textures.hits, 1u);
    EXPECT_FALSE(resources.owns(device->createTexture(texture)));
}

TEST_F(RenderResourcesTest, ReuseFollowsPassAndRequestDespiteRetirementOrder)
{
    RenderResources resources;
    resources.set_device(device);
    using Pass = RenderResources::Pass;
    Pass::ReuseHints a, b, c;
    TextureHandle first, second, other;
    BufferHandle constants;
    {
        Pass pass(resources, a);
        first = resources.create(texture);
        constants = resources.create(buffer);
        second = resources.create(texture);
        pass.publish(first.Get());
        pass.publish(second.Get());
        pass.publish(constants.Get());
        pass.submitted();
    }
    {
        Pass pass(resources, b);
        other = resources.create(texture);
        pass.publish(other.Get());
        pass.submitted();
    }
    // A later pass can reuse a retired physical allocation in the same frame.
    resources.release(first);
    {
        Pass pass(resources, c);
        EXPECT_EQ(resources.create(texture).Get(), first.Get());
        resources.release(second);
        pass.submitted();
    }
    resources.release(other);
    auto extra = resources.create(buffer);
    resources.release(constants);
    resources.release(extra);
    // Idle textures are now [other, first, second]. Neither FIFO nor LIFO
    // would select the right first output.
    {
        Pass pass(resources, a);
        EXPECT_EQ(resources.create(texture).Get(), first.Get());
        EXPECT_EQ(resources.create(texture).Get(), second.Get());
        EXPECT_EQ(resources.create(buffer).Get(), constants.Get());
        pass.submitted();
    }
    {
        Pass pass(resources, b);
        EXPECT_EQ(resources.create(texture).Get(), other.Get());
        pass.submitted();
    }
    EXPECT_EQ(resources.stats().textures.misses, 3u);
    EXPECT_EQ(resources.stats().textures.active, 0u);
}

TEST_F(RenderResourcesTest, HintsNeverPinHistoryOrBypassDescriptorAndGc)
{
    RenderResourceLimits limits;
    limits.idle_frames = 1;
    RenderResources resources(limits);
    resources.set_device(device);
    RenderResources::Pass::ReuseHints hints;
    auto produce = [&](const TextureDesc& desc) {
        RenderResources::Pass pass(resources, hints);
        auto result = resources.create(desc);
        pass.publish(result.Get());
        pass.submitted();
        return result;
    };
    auto history = produce(texture);
    auto spare = resources.create(texture);
    resources.release(spare);
    auto current = produce(texture);
    EXPECT_NE(history.Get(), current.Get());
    EXPECT_EQ(spare.Get(), current.Get());
    EXPECT_EQ(resources.stats().textures.misses, 2u);
    resources.release(current);
    auto wider = texture;
    wider.width *= 2;
    auto resized = produce(wider);
    ASSERT_TRUE(resized);
    EXPECT_EQ(resized->getDesc().width, wider.width);
    resources.release(resized);
    resources.gc();
    EXPECT_EQ(resources.stats().textures.idle, 0u);
    EXPECT_TRUE(resources.owns(history));
    auto next = produce(wider);
    EXPECT_NE(next.Get(), resized.Get());
    resources.release(next);
    resources.release(history);
}

TEST_F(
    RenderResourcesTest,
    FailureDiscardsScratchAndDoesNotCaptureAnotherThread)
{
    RenderResources resources;
    resources.set_device(device);
    BufferHandle independent;
    try {
        RenderResources::Pass pass(resources);
        std::thread worker([&] { independent = resources.create(buffer); });
        worker.join();
        auto local = resources.create(buffer);
        auto command = resources.create(CommandListDesc{});
        throw std::runtime_error("callback failed");
    }
    catch (const std::runtime_error&) {
    }
    EXPECT_TRUE(resources.owns(independent));
    EXPECT_EQ(resources.stats().buffers.active, 1u);
    EXPECT_EQ(resources.stats().buffers.idle, 0u);
    EXPECT_EQ(resources.stats().commands.active, 0u);
    EXPECT_EQ(resources.stats().commands.idle, 0u);
    resources.release(independent);
}

TEST_F(RenderResourcesTest, IdleBudgetAndGcInvalidateEveryRelatedBinding)
{
    RenderResourceLimits limits;
    limits.idle_frames = 2;
    limits.idle_buffer_bytes = 1;
    RenderResources resources(limits);
    resources.set_device(device);
    auto a = resources.create(layout());
    auto b = device->createBindingLayout(layout());
    EXPECT_EQ(a.Get(), resources.create(layout()).Get());
    auto image = resources.create(texture);
    auto keep = resources.create(bind(image), a);
    auto other = resources.create(bind(image), b);
    auto live = resources.create(texture);
    auto unrelated = resources.create(bind(live), a);
    resources.release(image);
    resources.release(resources.create(buffer));
    EXPECT_EQ(resources.stats().buffers.idle, 0u);
    EXPECT_EQ(resources.stats().bindings.entries, 3u);
    EXPECT_GT(resources.stats().textures.idle_bytes, 0u);
    resources.gc();
    EXPECT_EQ(resources.stats().textures.idle, 1u);
    EXPECT_EQ(unrelated.Get(), resources.create(bind(live), a).Get());
    EXPECT_EQ(keep.Get(), resources.create(bind(image), a).Get());
    EXPECT_EQ(other.Get(), resources.create(bind(image), b).Get());
    resources.gc();
    EXPECT_EQ(resources.stats().textures.idle_bytes, 0u);
    EXPECT_EQ(resources.stats().bindings.entries, 1u);
    EXPECT_EQ(resources.stats().bindings.evictions, 2u);
    EXPECT_EQ(unrelated.Get(), resources.create(bind(live), a).Get());
    EXPECT_TRUE(resources.owns(live));
    resources.release(live);
    resources.terminate();
    EXPECT_EQ(resources.stats().bindings.entries, 0u);
    EXPECT_EQ(keep->getLayout(), a.Get());
    EXPECT_EQ(other->getLayout(), b.Get());
}

TEST_F(RenderResourcesTest, NativeBindingsAgeOutAndContextCanOutlivePool)
{
    std::unique_ptr<RenderResources::CommandListLease> lease;
    {
        RenderResourceLimits limits;
        limits.idle_frames = 1;
        RenderResources resources(limits);
        resources.set_device(device);
        lease = std::make_unique<RenderResources::CommandListLease>(resources);
        auto image = device->createTexture(texture);
        auto a = resources.create(layout());
        auto set = resources.create(bind(image), a);
        resources.gc();
        EXPECT_EQ(resources.stats().bindings.entries, 0u);
        EXPECT_EQ(set->getLayout(), a.Get());
        EXPECT_EQ(resources.stats().commands.active, 1u);
    }
    lease.reset();
}

TEST_F(RenderResourcesTest, ImmutableObjectsAreReusableWhileHeld)
{
    RenderResources resources;
    resources.set_device(device);
    auto sampler = resources.create(SamplerDesc{});
    EXPECT_EQ(sampler.Get(), resources.create(SamplerDesc{}).Get());
    auto first = resources.create(layout());
    EXPECT_EQ(first.Get(), resources.create(layout()).Get());
    EXPECT_NE(first.Get(), resources.create(layout(2)).Get());
    auto changed = texture;
    changed.isTiled = !texture.isTiled;
    EXPECT_NE(texture, changed);
    GraphicsPipelineDesc graphics;
    auto variant = graphics;
    graphics.renderState.rasterState.programmableSamplePositionsEnable = true;
    variant = graphics;
    variant.renderState.rasterState.samplePositionsX[0] = 1;
    EXPECT_NE(graphics, variant);
    rt::PipelineDesc ray;
    auto clustered = ray;
    clustered.allowClusters = true;
    EXPECT_NE(ray, clustered);
}
TEST_F(RenderResourcesTest, BytecodeAndFramebufferFormatSeparatePipelines)
{
    RenderResources resources;
    resources.set_device(device);
    ShaderFactory factory(&resources);
    resources.shader_factory = &factory;
    auto program = [&](ShaderType stage, const char* source) {
        ProgramDesc desc;
        desc.set_shader_type(stage).set_entry_name("main").add_source_code(
            source);
        return resources.create(desc);
    };
    auto vs = program(ShaderType::Vertex, R"(
        [shader("vertex")]
        float4 main(uint id : SV_VertexID) : SV_Position {
            return float4(float(id), 0, 0, 1);
        })");
    auto red = program(ShaderType::Pixel, R"(
        [shader("fragment")]
        float4 main() : SV_Target0 { return float4(1, 0, 0, 1); })");
    auto green = program(ShaderType::Pixel, R"(
        [shader("fragment")]
        float4 main() : SV_Target0 { return float4(0, 1, 0, 1); })");
    for (const auto& p : { vs, red, green }) {
        ASSERT_TRUE(p);
        ASSERT_TRUE(p->get_error_string().empty()) << p->get_error_string();
        ASSERT_GT(p->getBufferSize(), 0u);
    }

    auto shader = [&](const ProgramHandle& p) {
        auto desc = p->get_shader_desc();
        desc.debugName = "same name across recompiles";
        return resources.create(
            desc, p->getBufferPointer(), p->getBufferSize());
    };
    GraphicsPipelineDesc pipeline;
    pipeline.VS = shader(vs);
    pipeline.PS = shader(red);
    pipeline.renderState.depthStencilState.disableDepthTest()
        .disableDepthWrite();
    ASSERT_TRUE(pipeline.VS && pipeline.PS);
    EXPECT_EQ(pipeline.PS.Get(), shader(red).Get());
    auto changed = shader(green);
    ASSERT_TRUE(changed);
    EXPECT_NE(pipeline.PS.Get(), changed.Get());

    auto framebuffer = [&](Format format) {
        auto desc = texture;
        desc.setIsRenderTarget(true).setFormat(format);
        auto target = device->createTexture(desc);
        return resources.create(FramebufferDesc().addColorAttachment(target));
    };
    auto a = framebuffer(Format::RGBA8_UNORM);
    auto b = framebuffer(Format::RGBA8_UNORM);
    auto c = framebuffer(Format::RGBA16_FLOAT);
    ASSERT_TRUE(a && b && c);
    auto first = resources.create(pipeline, a);
    ASSERT_TRUE(first);
    EXPECT_EQ(first.Get(), resources.create(pipeline, b).Get());
    auto different_format = resources.create(pipeline, c);
    ASSERT_TRUE(different_format);
    EXPECT_NE(first.Get(), different_format.Get());
}

}  // namespace
