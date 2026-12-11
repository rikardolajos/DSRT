#include "Mandrill.h"

using namespace Mandrill;

class DSRT : public App
{
public:
	struct PushConstants {
		glm::vec3 lightPosition;
		float aoDistance;
		unsigned renderMode;
		unsigned frame;
		unsigned blur;
	};

	DSRT() : App("Deferred Shading and Ray Tracing", 1920, 1080)
	{
		// Create a Vulkan instance and device
		mpDevice = make_ptr<Device>(mpWindow);

		// Create a swapchain with 2 frames in flight (default)
		mpSwapchain = mpDevice->createSwapchain();

		// Create scene
		mpScene = mpDevice->createScene();

		// Describe every image the frame is built from
		mpGraph = mpDevice->createRenderGraph();
		addGraphResources();

		// The resources each pass reads and writes decide the order they run in
		mpGraph->addPass("G-buffer", {}, { "position", "normal", "albedo", "depth" },
			[this](VkCommandBuffer cmd) { gBufferPass(cmd); });
		mpGraph->addPass("Ray tracing", { "position", "normal" }, { "shadowAO" },
			[this](VkCommandBuffer cmd) { rayTracingPass(cmd); });
		mpGraph->addPass("Resolve", { "position", "normal", "albedo", "shadowAO" }, { "output" },
			[this](VkCommandBuffer cmd) { resolvePass(cmd); });

		mpGraph->compile();

		// Create the passes that render into the graph's resources
		createPasses();

		// Setup specialization constants with scene information for ray tracing shaders
		mSpecializationConstants.resize(5, 1);

		for (uint32_t i = 0; i < mSpecializationConstants.size(); i++) {
			VkSpecializationMapEntry entry = {
				.constantID = i,
				.offset = i * static_cast<uint32_t>(sizeof(uint32_t)),
				.size = static_cast<uint32_t>(sizeof(uint32_t)),
			};
			mSpecializationMapEntries.push_back(entry);
		}

		mSpecializationInfo = {
			.mapEntryCount = count(mSpecializationMapEntries),
			.pMapEntries = mSpecializationMapEntries.data(),
			.dataSize = mSpecializationConstants.size() * sizeof(uint32_t),
			.pData = mSpecializationConstants.data(),
		};

		// Create three shaders (and pipelines) for G-buffer, ray tracing, and resolve pass respectively
		std::vector<ShaderDesc> shaderDesc;
		shaderDesc.emplace_back("DSRT/GBuffer.vert", "main", VK_SHADER_STAGE_VERTEX_BIT);
		shaderDesc.emplace_back("DSRT/GBuffer.frag", "main", VK_SHADER_STAGE_FRAGMENT_BIT);
		auto pGBufferShader = mpDevice->createShader(shaderDesc);

		shaderDesc.clear();
		shaderDesc.emplace_back("DSRT/RayGen.rgen", "main", VK_SHADER_STAGE_RAYGEN_BIT_KHR);
		shaderDesc.emplace_back("DSRT/RayMiss.rmiss", "main", VK_SHADER_STAGE_MISS_BIT_KHR);
		shaderDesc.emplace_back("DSRT/RayClosestHit.rchit", "main", VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR,
			&mSpecializationInfo);
		auto pRayTracingShader = mpDevice->createShader(shaderDesc);

		shaderDesc.clear();
		shaderDesc.emplace_back("DSRT/Resolve.vert", "main", VK_SHADER_STAGE_VERTEX_BIT);
		shaderDesc.emplace_back("DSRT/Resolve.frag", "main", VK_SHADER_STAGE_FRAGMENT_BIT);
		auto pResolveShader = mpDevice->createShader(shaderDesc);

		// Create pipelines, in the order of the pass enum
		PipelineDesc pipelineDesc;
		pipelineDesc.depthTestEnable = VK_TRUE;
		mPipelines.emplace_back(mpDevice->createPipeline(mpGBufferPass, pGBufferShader, pipelineDesc));

		RayTracingPipelineDesc rtPipelineDesc(
			1, // missGroupCount
			1, // hitGroupCount
			1  // maxRecursionDepth
		);
		rtPipelineDesc.setRayGen(0);
		rtPipelineDesc.setMissGroup(0, 1);
		rtPipelineDesc.setHitGroup(0, 2);
		mpRayTracingPipeline = mpDevice->createRayTracingPipeline(pRayTracingShader, rtPipelineDesc);
		mPipelines.emplace_back(mpRayTracingPipeline);

		pipelineDesc.depthTestEnable = VK_FALSE;
		mPipelines.emplace_back(mpDevice->createPipeline(mpResolvePass, pResolveShader, pipelineDesc));

		// Load scene
		auto meshIndices = mpScene->addMeshFromFile(GetResourcePath("scenes/crytek_sponza/sponza.obj"));
		uint32_t nodeIndex = mpScene->addNode();
		auto& node = mpScene->getNode(nodeIndex);
		node.setPipeline(mPipelines[GBUFFER_PASS]); // Render scene with G-buffer pipeline
		for (auto meshIndex : meshIndices) {
			node.addMesh(meshIndex);
		}
		// Scale down the model
		node.setTransform(glm::scale(glm::vec3(0.01f)));

		mpScene->compile();

		// Activate back-face culling for G-buffer pass
		mPipelines[GBUFFER_PASS]->setCullMode(VK_CULL_MODE_BACK_BIT);

		// Setup camera
		mpCamera = mpDevice->createCamera();
		mpCamera->setPosition(glm::vec3(5.0f, 0.0f, 0.0f));
		mpCamera->setTarget(glm::vec3(0.0f, 0.0f, 0.0f));
		mpCamera->setFov(60.0f);

		// Create descriptors for scene and camera, and sync to device
		mpScene->createDescriptors(mpCamera);
		mpScene->syncToDevice();

		// Set specialization constants now that the scene parameters are calculated
		mSpecializationConstants[0] = mpScene->getVertexCount();   // VERTEX_COUNT
		mSpecializationConstants[1] = mpScene->getIndexCount();    // INDEX_COUNT
		mSpecializationConstants[2] = mpScene->getMaterialCount(); // MATERIAL_COUNT
		mSpecializationConstants[3] = mpScene->getTextureCount();  // TEXTURE_COUNT
		mSpecializationConstants[4] = mpScene->getMeshCount();     // MESH_COUNT
		mpRayTracingPipeline->recreate();                          // Rebuild layouts

		// Create acceleration structure
		mpAccelerationStructure =
			mpDevice->createAccelerationStructure(mpScene, VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR);

		// Attach the scene's resources now that the acceleration structure is built
		mpScene->createRayTracingDescriptors(pRayTracingShader, mpCamera, mpAccelerationStructure);

		// Hand the graph's images to the shaders that read and write them
		setShaderResources();

		// Initialize GUI, which is drawn by the pass that produces the final image
		App::createGUI(mpDevice, mpResolvePass);
	}

	~DSRT()
	{
		App::destroyGUI(mpDevice);
	}

	void update(float delta) override
	{
		mpSwapchain->waitForFence();

		if (!keyboardCapturedByGUI() && !mouseCapturedByGUI()) {
			mpCamera->update(mpWindow, delta, getCursorDelta());
		}

		mTime += delta;

		mLightPosition = glm::vec3(
			7.0f * sinf(mTime / 3.0f),
			2.5f * sinf(mTime / 5.0f) + 2.5f,
			0.0f
		);
	}

	void render() override
	{
		// Check if camera and graph resources need to be updated
		if (mpSwapchain->recreated()) {
			mpCamera->setAspectRatio(mpSwapchain->getAspectRatio());

			// Adding the resources again at the new extent and compiling again recreates them
			addGraphResources();
			mpGraph->compile();

			updatePasses();
			setShaderResources();
		}

		// Acquire frame from swapchain
		VkCommandBuffer cmd = mpSwapchain->acquireNextImage();

		// Record every pass of the graph, in the order the graph resolved
		mpGraph->execute(cmd);

		// The output resource was declared with a final layout of transfer source, so it is ready to be presented
		mpSwapchain->present(cmd, mpGraph->getResource("output"));

		mCurrentFrame += 1;
	}

	void appGUI(ImGuiContext* pContext) override
	{
		ImGui::SetCurrentContext(pContext);

		// Render the base GUI, the menu bar with it's subwindows
		App::baseGUI(mpDevice, mpSwapchain, mPipelines);

		if (ImGui::Begin("DSRT")) {
			const char* renderModes[] = {
				"Resolved",
				"Position",
				"Normal",
				"Albedo",
				"Shadow",
				"Ambient Occlusion",
			};
			ImGui::Combo("Render mode", &mRenderMode, renderModes, IM_ARRAYSIZE(renderModes));
			ImGui::SliderFloat("AO Distance", &mAoDistance, 0.1f, 20.0f);
			ImGui::Checkbox("AO Blur", &mBlur);
		}

		ImGui::End();
	}

	void appKeyCallback(GLFWwindow* pWindow, int key, int scancode, int action, int mods) override
	{
		App::baseKeyCallback(pWindow, key, scancode, action, mods, mpDevice, mpSwapchain, mPipelines);
	}

	void appCursorPosCallback(GLFWwindow* pWindow, double xPos, double yPos) override
	{
		App::baseCursorPosCallback(pWindow, xPos, yPos);
	}

	void appMouseButtonCallback(GLFWwindow* pWindow, int button, int action, int mods) override
	{
		App::baseMouseButtonCallback(pWindow, button, action, mods, mpCamera);
	}

private:
	enum {
		GBUFFER_PASS = 0,
		RT_PASS = 1,
		RESOLVE_PASS = 2,
	};

	void addGraphResources()
	{
		VkExtent2D extent = mpSwapchain->getExtent();

		// The G-buffer attachments are written as color attachments and read back as storage images, so they are
		// declared with both usages and the graph transitions them accordingly
		const VkImageUsageFlags attachmentAndStorage =
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;

		mpGraph->addResource("position", VK_FORMAT_R16G16B16A16_SFLOAT, extent, attachmentAndStorage);
		mpGraph->addResource("normal", VK_FORMAT_R16G16B16A16_SFLOAT, extent, attachmentAndStorage);
		mpGraph->addResource("albedo", VK_FORMAT_R8G8B8A8_UNORM, extent, attachmentAndStorage);
		mpGraph->addResource("depth", Helpers::findDepthFormat(mpDevice), extent,
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);

		// Shadow (red) and ambient occlusion (green) are written by the ray-generation shader with imageStore, so it
		// is a storage image only, which keeps it in the general layout when written
		mpGraph->addResource("shadowAO", VK_FORMAT_R8G8B8A8_UNORM, extent, VK_IMAGE_USAGE_STORAGE_BIT);

		// The final image leaves the graph as a blit into the swapchain image
		mpGraph->addResource("output", mpSwapchain->getImageFormat(), extent,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	}

	std::vector<ptr<Image>> gBufferAttachments() const
	{
		return { mpGraph->getResource("position"), mpGraph->getResource("normal"), mpGraph->getResource("albedo") };
	}

	void createPasses()
	{
		mpGBufferPass = mpDevice->createPass(gBufferAttachments(), mpGraph->getResource("depth"));
		mpResolvePass = mpDevice->createPass({ mpGraph->getResource("output") }, nullptr);
	}

	void updatePasses()
	{
		mpGBufferPass->update(gBufferAttachments(), mpGraph->getResource("depth"));
		mpResolvePass->update({ mpGraph->getResource("output") }, nullptr);
	}

	// Attach the graph's images to the shaders that use them, by the name they have in the shader
	void setShaderResources()
	{
		auto pRayTracingShader = mPipelines[RT_PASS]->getShader();
		pRayTracingShader->setResource("inPosition", mpGraph->getResource("position"));
		pRayTracingShader->setResource("inNormal", mpGraph->getResource("normal"));
		pRayTracingShader->setResource("outShadowDirectAndAO", mpGraph->getResource("shadowAO"));

		auto pResolveShader = mPipelines[RESOLVE_PASS]->getShader();
		pResolveShader->setResource("inPosition", mpGraph->getResource("position"));
		pResolveShader->setResource("inNormal", mpGraph->getResource("normal"));
		pResolveShader->setResource("inAlbedo", mpGraph->getResource("albedo"));
		pResolveShader->setResource("inShadowDirectAndAO", mpGraph->getResource("shadowAO"));
	}

	PushConstants getPushConstants() const
	{
		return {
			.lightPosition = mLightPosition,
			.aoDistance = mAoDistance,
			.renderMode = static_cast<unsigned>(mRenderMode),
			.frame = mCurrentFrame,
			.blur = mBlur ? 1u : 0u,
		};
	}

	void gBufferPass(VkCommandBuffer cmd)
	{
		const std::vector<glm::vec4> clearColors = {
			glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), // position
			glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), // normal
			glm::vec4(0.2f, 0.6f, 1.0f, 1.0f), // albedo
		};
		mpGBufferPass->begin(cmd, clearColors);
		mpScene->render(cmd, mpCamera);
		mpGBufferPass->end(cmd);
	}

	void rayTracingPass(VkCommandBuffer cmd)
	{
		mpRayTracingPipeline->bind(cmd);

		PushConstants pushConstants = getPushConstants();
		vkCmdPushConstants(cmd, mpRayTracingPipeline->getLayout(), VK_SHADER_STAGE_RAYGEN_BIT_KHR, 0,
			sizeof(PushConstants), &pushConstants);

		// Bind the scene's resources and the graph's images in one go
		mpRayTracingPipeline->getShader()->bindResources(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR);

		// Trace rays
		auto rayGenSBT = mpRayTracingPipeline->getRayGenSBT();
		auto missSBT = mpRayTracingPipeline->getMissSBT();
		auto hitSBT = mpRayTracingPipeline->getHitSBT();
		auto callSBT = mpRayTracingPipeline->getCallSBT();
		vkCmdTraceRaysKHR(cmd, &rayGenSBT, &missSBT, &hitSBT, &callSBT, mpSwapchain->getExtent().width,
			mpSwapchain->getExtent().height, 1);
	}

	void resolvePass(VkCommandBuffer cmd)
	{
		PushConstants pushConstants = getPushConstants();

		mpResolvePass->begin(cmd, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));

		// Render full-screen triangle to resolve final composition
		mPipelines[RESOLVE_PASS]->bind(cmd);
		mPipelines[RESOLVE_PASS]->getShader()->bindResources(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, 0);
		vkCmdPushConstants(cmd, mPipelines[RESOLVE_PASS]->getLayout(), VK_SHADER_STAGE_FRAGMENT_BIT, 0,
			sizeof(PushConstants), &pushConstants);
		vkCmdDraw(cmd, 3, 1, 0, 0);

		// Draw GUI on top of the final image
		App::renderGUI(cmd);

		mpResolvePass->end(cmd);
	}

	ptr<Device> mpDevice;
	ptr<Swapchain> mpSwapchain;

	ptr<RenderGraph> mpGraph;

	ptr<Pass> mpGBufferPass;
	ptr<Pass> mpResolvePass;

	std::vector<ptr<Pipeline>> mPipelines;
	ptr<RayTracingPipeline> mpRayTracingPipeline;

	ptr<AccelerationStructure> mpAccelerationStructure;
	ptr<Scene> mpScene;
	ptr<Camera> mpCamera;

	std::vector<uint32_t> mSpecializationConstants;
	std::vector<VkSpecializationMapEntry> mSpecializationMapEntries;
	VkSpecializationInfo mSpecializationInfo;

	float mTime = 0.0f;
	glm::vec3 mLightPosition = glm::vec3(0.0f, 0.0f, 0.0f);
	float mAoDistance = 5.0f;
	bool mBlur = false;

	int mRenderMode = 0;
	unsigned mCurrentFrame = 0;
};

int main()
{
	DSRT app = DSRT();
	app.run();
	return 0;
}
