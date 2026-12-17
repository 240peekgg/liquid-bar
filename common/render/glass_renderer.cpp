#include "glass_renderer.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <unordered_map>

namespace liquiddock {

namespace {

static const uint32_t kFullscreenVertSpv[] =
#include "fullscreen.vert.spv.h"
;

static const uint32_t kRectVertSpv[] =
#include "rect.vert.spv.h"
;

static const uint32_t kBlurFragSpv[] =
#include "blur.frag.spv.h"
;

static const uint32_t kGlassFragSpv[] =
#include "glass.frag.spv.h"
;

static const uint32_t kSnowFragSpv[] =
#include "snow.frag.spv.h"
;

static const uint32_t kUiFragSpv[] =
#include "ui.frag.spv.h"
;

struct GlassPushConstants {
    float rect[4];
    float surfaceSize[2];
    float radius;
    float range;
    float strength;
    float frost;
    float dispersion;
    float rimIntensity;
    float tint[4];
    float opacity;
    float snowAmount;
    float blurRadius;
    int32_t horizontal;
};
static_assert(sizeof(GlassPushConstants) == 80, "PushConstants size must match GLSL std430");

struct SwapFormatPipelines {
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkPipeline glassPipe = VK_NULL_HANDLE;
    VkPipeline snowPipe = VK_NULL_HANDLE;
    VkPipeline uiPipe = VK_NULL_HANDLE;
};

struct SharedVkContext {
    int refCount = 0;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t graphicsFamily = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkSampler linearSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;

    VkShaderModule smFullscreenVert = VK_NULL_HANDLE;
    VkShaderModule smRectVert = VK_NULL_HANDLE;
    VkShaderModule smBlurFrag = VK_NULL_HANDLE;
    VkShaderModule smGlassFrag = VK_NULL_HANDLE;
    VkShaderModule smSnowFrag = VK_NULL_HANDLE;
    VkShaderModule smUiFrag = VK_NULL_HANDLE;

    VkFormat blurFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkRenderPass blurRenderPass = VK_NULL_HANDLE;
    VkPipeline blurPipe = VK_NULL_HANDLE;

    std::unordered_map<uint32_t, SwapFormatPipelines> swapPipelines;
    std::string deviceName;

    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const {
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(physDevice, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & props) == props)) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    VkShaderModule createShaderModule(const uint32_t *code, size_t sizeBytes) const {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = sizeBytes;
        ci.pCode = code;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &ci, nullptr, &mod) != VK_SUCCESS) return VK_NULL_HANDLE;
        return mod;
    }

    VkPipeline createGraphicsPipeline(VkShaderModule vert, VkShaderModule frag,
                                      VkRenderPass rp, bool premulBlend) const {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (premulBlend) {
            cba.blendEnable = VK_TRUE;
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;

        VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dynStates;

        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pi.stageCount = 2;
        pi.pStages = stages;
        pi.pVertexInputState = &vi;
        pi.pInputAssemblyState = &ia;
        pi.pViewportState = &vp;
        pi.pRasterizationState = &rs;
        pi.pMultisampleState = &ms;
        pi.pColorBlendState = &cb;
        pi.pDynamicState = &dyn;
        pi.layout = pipeLayout;
        pi.renderPass = rp;
        pi.subpass = 0;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &pipe) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return pipe;
    }

    SwapFormatPipelines *getOrCreateSwapPipelines(VkFormat fmt) {
        auto it = swapPipelines.find(static_cast<uint32_t>(fmt));
        if (it != swapPipelines.end()) return &it->second;

        SwapFormatPipelines sp{};
        VkAttachmentDescription att{};
        att.format = fmt;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;

        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dep;
        if (vkCreateRenderPass(device, &rpci, nullptr, &sp.renderPass) != VK_SUCCESS) return nullptr;

        sp.glassPipe = createGraphicsPipeline(smRectVert, smGlassFrag, sp.renderPass, true);
        sp.snowPipe = createGraphicsPipeline(smRectVert, smSnowFrag, sp.renderPass, true);
        sp.uiPipe = createGraphicsPipeline(smRectVert, smUiFrag, sp.renderPass, true);
        if (!sp.glassPipe || !sp.snowPipe || !sp.uiPipe) {
            if (sp.glassPipe) vkDestroyPipeline(device, sp.glassPipe, nullptr);
            if (sp.snowPipe) vkDestroyPipeline(device, sp.snowPipe, nullptr);
            if (sp.uiPipe) vkDestroyPipeline(device, sp.uiPipe, nullptr);
            vkDestroyRenderPass(device, sp.renderPass, nullptr);
            return nullptr;
        }
        auto [ins, _] = swapPipelines.emplace(static_cast<uint32_t>(fmt), sp);
        return &ins->second;
    }

    bool acquire() {
        if (refCount > 0) {
            ++refCount;
            return true;
        }

        VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        appInfo.pApplicationName = "liquid-dock";
        appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        appInfo.apiVersion = VK_API_VERSION_1_2;

        const char *instExts[] = {
            VK_KHR_SURFACE_EXTENSION_NAME,
            VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME
        };
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &appInfo;
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = instExts;
        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
            std::cerr << "[liquid-dock] vkCreateInstance failed\n";
            return false;
        }

        uint32_t devCount = 0;
        vkEnumeratePhysicalDevices(instance, &devCount, nullptr);
        if (devCount == 0) {
            std::cerr << "[liquid-dock] No Vulkan physical devices found\n";
            releaseForce();
            return false;
        }
        std::vector<VkPhysicalDevice> devs(devCount);
        vkEnumeratePhysicalDevices(instance, &devCount, devs.data());

        int bestScore = -1;
        for (VkPhysicalDevice pd : devs) {
            uint32_t qCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, nullptr);
            std::vector<VkQueueFamilyProperties> qprops(qCount);
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qCount, qprops.data());
            uint32_t gFam = UINT32_MAX;
            for (uint32_t i = 0; i < qCount; ++i) {
                if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                    gFam = i;
                    break;
                }
            }
            if (gFam == UINT32_MAX) continue;

            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(pd, &props);
            int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 100 :
                        (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 50 : 10;
            if (score > bestScore) {
                bestScore = score;
                physDevice = pd;
                graphicsFamily = gFam;
                deviceName = props.deviceName;
            }
        }
        if (physDevice == VK_NULL_HANDLE) {
            std::cerr << "[liquid-dock] No suitable Vulkan graphics queue found\n";
            releaseForce();
            return false;
        }

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = graphicsFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        const char *devExts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = devExts;
        if (vkCreateDevice(physDevice, &dci, nullptr, &device) != VK_SUCCESS) {
            std::cerr << "[liquid-dock] vkCreateDevice failed\n";
            releaseForce();
            return false;
        }
        vkGetDeviceQueue(device, graphicsFamily, 0, &queue);

        VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = graphicsFamily;
        if (vkCreateCommandPool(device, &cpci, nullptr, &cmdPool) != VK_SUCCESS) {
            releaseForce();
            return false;
        }

        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device, &sci, nullptr, &linearSampler) != VK_SUCCESS) {
            releaseForce();
            return false;
        }

        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dslci.bindingCount = 2;
        dslci.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(device, &dslci, nullptr, &descLayout) != VK_SUCCESS) {
            releaseForce();
            return false;
        }

        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr.offset = 0;
        pcr.size = sizeof(GlassPushConstants);

        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &descLayout;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(device, &plci, nullptr, &pipeLayout) != VK_SUCCESS) {
            releaseForce();
            return false;
        }

        smFullscreenVert = createShaderModule(kFullscreenVertSpv, sizeof(kFullscreenVertSpv));
        smRectVert = createShaderModule(kRectVertSpv, sizeof(kRectVertSpv));
        smBlurFrag = createShaderModule(kBlurFragSpv, sizeof(kBlurFragSpv));
        smGlassFrag = createShaderModule(kGlassFragSpv, sizeof(kGlassFragSpv));
        smSnowFrag = createShaderModule(kSnowFragSpv, sizeof(kSnowFragSpv));
        smUiFrag = createShaderModule(kUiFragSpv, sizeof(kUiFragSpv));
        if (!smFullscreenVert || !smRectVert || !smBlurFrag || !smGlassFrag || !smSnowFrag || !smUiFrag) {
            std::cerr << "[liquid-dock] Failed to create Vulkan shader modules\n";
            releaseForce();
            return false;
        }

        // Prefer RGBA16F for banding-free linear-light Gaussian blur; fallback to RGBA8
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(physDevice, VK_FORMAT_R16G16B16A16_SFLOAT, &fp);
        VkFormatFeatureFlags req = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        blurFormat = ((fp.optimalTilingFeatures & req) == req)
                         ? VK_FORMAT_R16G16B16A16_SFLOAT
                         : VK_FORMAT_R8G8B8A8_UNORM;

        VkAttachmentDescription batt{};
        batt.format = blurFormat;
        batt.samples = VK_SAMPLE_COUNT_1_BIT;
        batt.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        batt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        batt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        batt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        batt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        batt.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkAttachmentReference bref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription bsub{};
        bsub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        bsub.colorAttachmentCount = 1;
        bsub.pColorAttachments = &bref;

        VkSubpassDependency bdeps[2]{};
        bdeps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        bdeps[0].dstSubpass = 0;
        bdeps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        bdeps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        bdeps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        bdeps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        bdeps[1].srcSubpass = 0;
        bdeps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        bdeps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        bdeps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        bdeps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        bdeps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        VkRenderPassCreateInfo brpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        brpci.attachmentCount = 1;
        brpci.pAttachments = &batt;
        brpci.subpassCount = 1;
        brpci.pSubpasses = &bsub;
        brpci.dependencyCount = 2;
        brpci.pDependencies = bdeps;
        if (vkCreateRenderPass(device, &brpci, nullptr, &blurRenderPass) != VK_SUCCESS) {
            releaseForce();
            return false;
        }

        blurPipe = createGraphicsPipeline(smFullscreenVert, smBlurFrag, blurRenderPass, false);
        if (!blurPipe) {
            releaseForce();
            return false;
        }

        refCount = 1;
        return true;
    }

    void releaseForce() {
        if (device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device);
            for (auto &[k, sp] : swapPipelines) {
                if (sp.glassPipe) vkDestroyPipeline(device, sp.glassPipe, nullptr);
                if (sp.snowPipe) vkDestroyPipeline(device, sp.snowPipe, nullptr);
                if (sp.uiPipe) vkDestroyPipeline(device, sp.uiPipe, nullptr);
                if (sp.renderPass) vkDestroyRenderPass(device, sp.renderPass, nullptr);
            }
            swapPipelines.clear();
            if (blurPipe) vkDestroyPipeline(device, blurPipe, nullptr);
            if (blurRenderPass) vkDestroyRenderPass(device, blurRenderPass, nullptr);
            if (smFullscreenVert) vkDestroyShaderModule(device, smFullscreenVert, nullptr);
            if (smRectVert) vkDestroyShaderModule(device, smRectVert, nullptr);
            if (smBlurFrag) vkDestroyShaderModule(device, smBlurFrag, nullptr);
            if (smGlassFrag) vkDestroyShaderModule(device, smGlassFrag, nullptr);
            if (smSnowFrag) vkDestroyShaderModule(device, smSnowFrag, nullptr);
            if (smUiFrag) vkDestroyShaderModule(device, smUiFrag, nullptr);
            if (pipeLayout) vkDestroyPipelineLayout(device, pipeLayout, nullptr);
            if (descLayout) vkDestroyDescriptorSetLayout(device, descLayout, nullptr);
            if (linearSampler) vkDestroySampler(device, linearSampler, nullptr);
            if (cmdPool) vkDestroyCommandPool(device, cmdPool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance != VK_NULL_HANDLE) {
            vkDestroyInstance(instance, nullptr);
        }
        *this = SharedVkContext{};
    }

    void release() {
        if (refCount <= 0) return;
        if (--refCount == 0) {
            releaseForce();
        }
    }
};

SharedVkContext g_vk;

void cmdTransitionImage(VkCommandBuffer cmd, VkImage img, VkImageLayout oldLayout, VkImageLayout newLayout) {
    if (oldLayout == newLayout) return;
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkPipelineStageFlags srcStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkPipelineStageFlags dstStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    if (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        srcStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        srcStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (oldLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        dstStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    }
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

} // namespace

GlassRenderer::~GlassRenderer() {
    shutdown();
}

bool GlassRenderer::init(wl_display *wlDisplay, wl_surface *wlSurface, int width, int height) {
    m_width = std::max(1, width);
    m_height = std::max(1, height);

    if (!g_vk.acquire()) return false;

    VkWaylandSurfaceCreateInfoKHR wsci{VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
    wsci.display = wlDisplay;
    wsci.surface = wlSurface;
    if (vkCreateWaylandSurfaceKHR(g_vk.instance, &wsci, nullptr, &m_vkSurface) != VK_SUCCESS) {
        std::cerr << "[liquid-dock] vkCreateWaylandSurfaceKHR failed\n";
        shutdown();
        return false;
    }

    VkBool32 presentSupported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.physDevice, g_vk.graphicsFamily, m_vkSurface, &presentSupported);
    if (!presentSupported) {
        std::cerr << "[liquid-dock] Vulkan queue does not support Wayland presentation\n";
        shutdown();
        return false;
    }

    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = g_vk.cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(g_vk.device, &cbai, &m_cmdBuf) != VK_SUCCESS) {
        shutdown();
        return false;
    }

    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateSemaphore(g_vk.device, &sci, nullptr, &m_imgAvailSem) != VK_SUCCESS ||
        vkCreateSemaphore(g_vk.device, &sci, nullptr, &m_renderDoneSem) != VK_SUCCESS ||
        vkCreateFence(g_vk.device, &fci, nullptr, &m_inFlightFence) != VK_SUCCESS) {
        shutdown();
        return false;
    }

    VkDescriptorPoolSize dps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 12};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 6;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &dps;
    if (vkCreateDescriptorPool(g_vk.device, &dpci, nullptr, &m_descPool) != VK_SUCCESS) {
        shutdown();
        return false;
    }

    VkDescriptorSetLayout layouts[5] = {
        g_vk.descLayout, g_vk.descLayout, g_vk.descLayout, g_vk.descLayout, g_vk.descLayout
    };
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool = m_descPool;
    dsai.descriptorSetCount = 5;
    dsai.pSetLayouts = layouts;
    VkDescriptorSet sets[5]{};
    if (vkAllocateDescriptorSets(g_vk.device, &dsai, sets) != VK_SUCCESS) {
        shutdown();
        return false;
    }
    m_dsBlurH = sets[0];
    m_dsBlurV = sets[1];
    m_dsGlass = sets[2];
    m_dsGlassSharp = sets[3];
    m_dsUi = sets[4];

    if (!createSwapchain()) {
        shutdown();
        return false;
    }

    m_ready = true;
    std::cerr << "[liquid-dock] Vulkan Liquid Glass renderer initialized ("
              << m_width << "x" << m_height << ", GPU: " << g_vk.deviceName << ")\n";
    return true;
}

void GlassRenderer::destroySwapchain() {
    if (g_vk.device == VK_NULL_HANDLE) return;
    for (VkFramebuffer fb : m_swapFramebuffers) {
        if (fb) vkDestroyFramebuffer(g_vk.device, fb, nullptr);
    }
    m_swapFramebuffers.clear();
    for (VkImageView iv : m_swapViews) {
        if (iv) vkDestroyImageView(g_vk.device, iv, nullptr);
    }
    m_swapViews.clear();
    m_swapImages.clear();
    if (m_swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g_vk.device, m_swapchain, nullptr);
        m_swapchain = VK_NULL_HANDLE;
    }
}

bool GlassRenderer::createSwapchain() {
    if (m_vkSurface == VK_NULL_HANDLE || g_vk.device == VK_NULL_HANDLE) return false;
    vkDeviceWaitIdle(g_vk.device);
    destroySwapchain();

    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.physDevice, m_vkSurface, &caps) != VK_SUCCESS) {
        return false;
    }

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physDevice, m_vkSurface, &fmtCount, nullptr);
    if (fmtCount == 0) return false;
    std::vector<VkSurfaceFormatKHR> fmts(fmtCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physDevice, m_vkSurface, &fmtCount, fmts.data());

    VkSurfaceFormatKHR chosen = fmts[0];
    for (const auto &f : fmts) {
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    m_swapFormat = chosen.format;

    uint32_t pmCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physDevice, m_vkSurface, &pmCount, nullptr);
    std::vector<VkPresentModeKHR> pms(pmCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physDevice, m_vkSurface, &pmCount, pms.data());

    // Wayland frame callbacks pace presentation to 240Hz; MAILBOX / IMMEDIATE avoids blocking swap
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (auto pm : pms) {
        if (pm == VK_PRESENT_MODE_MAILBOX_KHR) { presentMode = pm; break; }
        if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR) presentMode = pm;
    }

    VkCompositeAlphaFlagBitsKHR compAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
        compAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) {
        compAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
    } else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
        compAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }

    m_swapExtent.width = std::clamp(static_cast<uint32_t>(std::max(1, m_width)),
                                    caps.minImageExtent.width, caps.maxImageExtent.width);
    m_swapExtent.height = std::clamp(static_cast<uint32_t>(std::max(1, m_height)),
                                     caps.minImageExtent.height, caps.maxImageExtent.height);

    uint32_t imgCount = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount) imgCount = caps.maxImageCount;

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = m_vkSurface;
    sci.minImageCount = imgCount;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = m_swapExtent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = compAlpha;
    sci.presentMode = presentMode;
    sci.clipped = VK_TRUE;

    if (vkCreateSwapchainKHR(g_vk.device, &sci, nullptr, &m_swapchain) != VK_SUCCESS) {
        std::cerr << "[liquid-dock] vkCreateSwapchainKHR failed\n";
        return false;
    }

    SwapFormatPipelines *sp = g_vk.getOrCreateSwapPipelines(m_swapFormat);
    if (!sp) return false;

    uint32_t realCount = 0;
    vkGetSwapchainImagesKHR(g_vk.device, m_swapchain, &realCount, nullptr);
    m_swapImages.resize(realCount);
    vkGetSwapchainImagesKHR(g_vk.device, m_swapchain, &realCount, m_swapImages.data());
    m_swapViews.resize(realCount, VK_NULL_HANDLE);
    m_swapFramebuffers.resize(realCount, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < realCount; ++i) {
        VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivci.image = m_swapImages[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = m_swapFormat;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(g_vk.device, &ivci, nullptr, &m_swapViews[i]) != VK_SUCCESS) return false;

        VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fbci.renderPass = sp->renderPass;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &m_swapViews[i];
        fbci.width = m_swapExtent.width;
        fbci.height = m_swapExtent.height;
        fbci.layers = 1;
        if (vkCreateFramebuffer(g_vk.device, &fbci, nullptr, &m_swapFramebuffers[i]) != VK_SUCCESS) return false;
    }

    m_needsSwapRecreate = false;
    return true;
}

void GlassRenderer::destroyTexture(VkTex &tex) {
    if (g_vk.device == VK_NULL_HANDLE) return;
    if (tex.fbo) vkDestroyFramebuffer(g_vk.device, tex.fbo, nullptr);
    if (tex.view) vkDestroyImageView(g_vk.device, tex.view, nullptr);
    if (tex.image) vkDestroyImage(g_vk.device, tex.image, nullptr);
    if (tex.memory) vkFreeMemory(g_vk.device, tex.memory, nullptr);
    tex = VkTex{};
}

bool GlassRenderer::ensureTexture(VkTex &tex, int w, int h, VkFormat fmt, VkImageUsageFlags usage, bool withFbo) {
    if (tex.image && tex.w == w && tex.h == h) return true;
    destroyTexture(tex);

    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g_vk.device, &ici, nullptr, &tex.image) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(g_vk.device, tex.image, &mr);
    uint32_t memType = g_vk.findMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) { destroyTexture(tex); return false; }

    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &tex.memory) != VK_SUCCESS) {
        destroyTexture(tex);
        return false;
    }
    vkBindImageMemory(g_vk.device, tex.image, tex.memory, 0);

    VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ivci.image = tex.image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(g_vk.device, &ivci, nullptr, &tex.view) != VK_SUCCESS) {
        destroyTexture(tex);
        return false;
    }

    if (withFbo) {
        VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fbci.renderPass = g_vk.blurRenderPass;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &tex.view;
        fbci.width = static_cast<uint32_t>(w);
        fbci.height = static_cast<uint32_t>(h);
        fbci.layers = 1;
        if (vkCreateFramebuffer(g_vk.device, &fbci, nullptr, &tex.fbo) != VK_SUCCESS) {
            destroyTexture(tex);
            return false;
        }
    }

    tex.w = w;
    tex.h = h;
    tex.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    m_descDirty = true;
    return true;
}

void GlassRenderer::destroyStaging(VkStaging &st) {
    if (g_vk.device == VK_NULL_HANDLE) return;
    if (st.mapped && st.memory) vkUnmapMemory(g_vk.device, st.memory);
    if (st.buffer) vkDestroyBuffer(g_vk.device, st.buffer, nullptr);
    if (st.memory) vkFreeMemory(g_vk.device, st.memory, nullptr);
    st = VkStaging{};
}

bool GlassRenderer::ensureStaging(VkStaging &st, VkDeviceSize bytes) {
    if (st.buffer && st.size >= bytes) return true;
    destroyStaging(st);

    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(g_vk.device, &bci, nullptr, &st.buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(g_vk.device, st.buffer, &mr);
    uint32_t memType = g_vk.findMemoryType(
        mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType == UINT32_MAX) { destroyStaging(st); return false; }

    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = memType;
    if (vkAllocateMemory(g_vk.device, &mai, nullptr, &st.memory) != VK_SUCCESS) {
        destroyStaging(st);
        return false;
    }
    vkBindBufferMemory(g_vk.device, st.buffer, st.memory, 0);
    if (vkMapMemory(g_vk.device, st.memory, 0, bytes, 0, &st.mapped) != VK_SUCCESS) {
        destroyStaging(st);
        return false;
    }
    st.size = bytes;
    return true;
}

void GlassRenderer::updateDescriptors() {
    auto writePair = [&](VkDescriptorSet ds, VkImageView v0, VkImageView v1) {
        if (!ds || !v0 || !v1) return;
        VkDescriptorImageInfo ii[2]{
            {g_vk.linearSampler, v0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {g_vk.linearSampler, v1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
        };
        VkWriteDescriptorSet w[2]{};
        for (int i = 0; i < 2; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = ds;
            w[i].dstBinding = static_cast<uint32_t>(i);
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &ii[i];
        }
        vkUpdateDescriptorSets(g_vk.device, 2, w, 0, nullptr);
    };

    if (m_sceneTex.view) {
        writePair(m_dsBlurH, m_sceneTex.view, m_sceneTex.view);
        writePair(m_dsGlassSharp, m_sceneTex.view, m_sceneTex.view);
    }
    if (m_blurTexA.view) {
        writePair(m_dsBlurV, m_blurTexA.view, m_blurTexA.view);
    }
    if (m_sceneTex.view && m_blurTexB.view) {
        writePair(m_dsGlass, m_sceneTex.view, m_blurTexB.view);
    }
    if (m_uiTex.view) {
        writePair(m_dsUi, m_uiTex.view, m_uiTex.view);
    }
    m_descDirty = false;
}

void GlassRenderer::shutdown() {
    if (g_vk.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g_vk.device);
        destroySwapchain();
        destroyTexture(m_sceneTex);
        destroyTexture(m_uiTex);
        destroyTexture(m_blurTexA);
        destroyTexture(m_blurTexB);
        destroyStaging(m_sceneStaging);
        destroyStaging(m_uiStaging);
        if (m_descPool) vkDestroyDescriptorPool(g_vk.device, m_descPool, nullptr);
        if (m_inFlightFence) vkDestroyFence(g_vk.device, m_inFlightFence, nullptr);
        if (m_imgAvailSem) vkDestroySemaphore(g_vk.device, m_imgAvailSem, nullptr);
        if (m_renderDoneSem) vkDestroySemaphore(g_vk.device, m_renderDoneSem, nullptr);
        if (m_cmdBuf) vkFreeCommandBuffers(g_vk.device, g_vk.cmdPool, 1, &m_cmdBuf);
    }
    if (m_vkSurface != VK_NULL_HANDLE && g_vk.instance != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g_vk.instance, m_vkSurface, nullptr);
    }
    if (m_vkSurface != VK_NULL_HANDLE || m_ready) {
        g_vk.release();
    }

    m_vkSurface = VK_NULL_HANDLE;
    m_swapchain = VK_NULL_HANDLE;
    m_cmdBuf = VK_NULL_HANDLE;
    m_imgAvailSem = VK_NULL_HANDLE;
    m_renderDoneSem = VK_NULL_HANDLE;
    m_inFlightFence = VK_NULL_HANDLE;
    m_descPool = VK_NULL_HANDLE;
    m_dsBlurH = m_dsBlurV = m_dsGlass = m_dsGlassSharp = m_dsUi = VK_NULL_HANDLE;
    m_pendingScene.clear();
    m_pendingUi.clear();
    m_pendingSceneW = m_pendingSceneH = 0;
    m_pendingUiW = m_pendingUiH = 0;
    m_sceneDirty = m_uiDirty = false;
    m_descDirty = true;
    m_needsSwapRecreate = false;
    m_hasBackdrop = false;
    m_cachedBlurRadius = -1.0f;
    m_ready = false;
}

void GlassRenderer::resize(int width, int height) {
    width = std::max(1, width);
    height = std::max(1, height);
    if (width == m_width && height == m_height) return;
    m_width = width;
    m_height = height;
    m_needsSwapRecreate = true;
}

void GlassRenderer::uploadBackdropRgba(const uint8_t *rgba, int width, int height) {
    if (!m_ready || !rgba || width <= 0 || height <= 0) return;
    size_t bytes = static_cast<size_t>(width) * height * 4;
    m_pendingScene.resize(bytes);
    std::memcpy(m_pendingScene.data(), rgba, bytes);
    m_pendingSceneW = width;
    m_pendingSceneH = height;
    m_sceneDirty = true;
    m_hasBackdrop = true;
}

void GlassRenderer::uploadUiBgraPremul(const uint8_t *bgra, int width, int height) {
    if (!m_ready || !bgra || width <= 0 || height <= 0) return;
    size_t bytes = static_cast<size_t>(width) * height * 4;
    m_pendingUi.resize(bytes);
    std::memcpy(m_pendingUi.data(), bgra, bytes);
    m_pendingUiW = width;
    m_pendingUiH = height;
    m_uiDirty = true;
}

bool GlassRenderer::renderFrame(const GlassStateSnapshot &optics,
                                const GlassPillDraw *pills, int pillCount,
                                bool drawGlass,
                                const GlassUiDraw *uiRect) {
    if (!m_ready || g_vk.device == VK_NULL_HANDLE) return false;

    constexpr uint64_t timeoutNs = 2'000'000'000;
    if (vkWaitForFences(g_vk.device, 1, &m_inFlightFence, VK_TRUE, timeoutNs) != VK_SUCCESS) return false;

    if (m_needsSwapRecreate || m_swapchain == VK_NULL_HANDLE) {
        if (!createSwapchain()) return false;
    }

    uint32_t imgIdx = 0;
    VkResult acq = vkAcquireNextImageKHR(g_vk.device, m_swapchain, timeoutNs, m_imgAvailSem, VK_NULL_HANDLE, &imgIdx);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
        if (!createSwapchain()) return false;
        acq = vkAcquireNextImageKHR(g_vk.device, m_swapchain, timeoutNs, m_imgAvailSem, VK_NULL_HANDLE, &imgIdx);
    }
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) return false;

    // Upload staging buffers cleanly after fence wait (zero CPU/GPU data race)
    bool doSceneCopy = false;
    if (m_sceneDirty && m_pendingSceneW > 0 && m_pendingSceneH > 0) {
        VkDeviceSize sz = static_cast<VkDeviceSize>(m_pendingSceneW) * m_pendingSceneH * 4;
        if (ensureTexture(m_sceneTex, m_pendingSceneW, m_pendingSceneH, VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, false) &&
            ensureStaging(m_sceneStaging, sz)) {
            std::memcpy(m_sceneStaging.mapped, m_pendingScene.data(), sz);
            doSceneCopy = true;
            m_sceneDirty = false;
            m_cachedBlurRadius = -1.0f;
        } else {
            return false;
        }
    }

    bool doUiCopy = false;
    if (m_uiDirty && m_pendingUiW > 0 && m_pendingUiH > 0) {
        VkDeviceSize sz = static_cast<VkDeviceSize>(m_pendingUiW) * m_pendingUiH * 4;
        if (ensureTexture(m_uiTex, m_pendingUiW, m_pendingUiH, VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, false) &&
            ensureStaging(m_uiStaging, sz)) {
            std::memcpy(m_uiStaging.mapped, m_pendingUi.data(), sz);
            doUiCopy = true;
            m_uiDirty = false;
        } else {
            return false;
        }
    }

    const float blurRad = std::clamp(optics.blur_radius, 0.0f, 26.0f);
    const bool canGlass = drawGlass && m_hasBackdrop && m_sceneTex.w > 0 && m_sceneTex.h > 0 && pillCount > 0;
    const bool needBlur = canGlass && optics.frost > 0.001f && blurRad > 0.5f;

    const bool refreshBlur = needBlur && m_cachedBlurRadius != blurRad;
    if (refreshBlur) {
        constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!ensureTexture(m_blurTexA, m_sceneTex.w, m_sceneTex.h, g_vk.blurFormat, usage, true) ||
            !ensureTexture(m_blurTexB, m_sceneTex.w, m_sceneTex.h, g_vk.blurFormat, usage, true)) return false;
    }

    if (m_descDirty) {
        updateDescriptors();
    }

    SwapFormatPipelines *sp = g_vk.getOrCreateSwapPipelines(m_swapFormat);
    if (!sp) return false;

    if (vkResetCommandBuffer(m_cmdBuf, 0) != VK_SUCCESS) return false;

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(m_cmdBuf, &bi) != VK_SUCCESS) return false;

    // 1. Copy staged textures to device-local images
    if (doSceneCopy) {
        cmdTransitionImage(m_cmdBuf, m_sceneTex.image, m_sceneTex.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy bic{};
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageExtent = {static_cast<uint32_t>(m_sceneTex.w), static_cast<uint32_t>(m_sceneTex.h), 1};
        vkCmdCopyBufferToImage(m_cmdBuf, m_sceneStaging.buffer, m_sceneTex.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
        cmdTransitionImage(m_cmdBuf, m_sceneTex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        m_sceneTex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (doUiCopy) {
        cmdTransitionImage(m_cmdBuf, m_uiTex.image, m_uiTex.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy bic{};
        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        bic.imageExtent = {static_cast<uint32_t>(m_uiTex.w), static_cast<uint32_t>(m_uiTex.h), 1};
        vkCmdCopyBufferToImage(m_cmdBuf, m_uiStaging.buffer, m_uiTex.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
        cmdTransitionImage(m_cmdBuf, m_uiTex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        m_uiTex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    // The blurred backdrop is independent of pill geometry and icon animations.
    if (refreshBlur) {
        VkViewport bvp{0.0f, 0.0f, float(m_sceneTex.w), float(m_sceneTex.h), 0.0f, 1.0f};
        VkRect2D bsc{{0, 0}, {static_cast<uint32_t>(m_sceneTex.w), static_cast<uint32_t>(m_sceneTex.h)}};

        GlassPushConstants bpc{};
        bpc.blurRadius = blurRad;

        // Horizontal pass -> m_blurTexA
        VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rpbi.renderPass = g_vk.blurRenderPass;
        rpbi.framebuffer = m_blurTexA.fbo;
        rpbi.renderArea = bsc;
        vkCmdBeginRenderPass(m_cmdBuf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.blurPipe);
        vkCmdSetViewport(m_cmdBuf, 0, 1, &bvp);
        vkCmdSetScissor(m_cmdBuf, 0, 1, &bsc);
        vkCmdBindDescriptorSets(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeLayout, 0, 1, &m_dsBlurH, 0, nullptr);
        bpc.horizontal = 1;
        vkCmdPushConstants(m_cmdBuf, g_vk.pipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(bpc), &bpc);
        vkCmdDraw(m_cmdBuf, 6, 1, 0, 0);
        vkCmdEndRenderPass(m_cmdBuf);
        m_blurTexA.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        // Vertical pass -> m_blurTexB
        rpbi.framebuffer = m_blurTexB.fbo;
        vkCmdBeginRenderPass(m_cmdBuf, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.blurPipe);
        vkCmdSetViewport(m_cmdBuf, 0, 1, &bvp);
        vkCmdSetScissor(m_cmdBuf, 0, 1, &bsc);
        vkCmdBindDescriptorSets(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeLayout, 0, 1, &m_dsBlurV, 0, nullptr);
        bpc.horizontal = 0;
        vkCmdPushConstants(m_cmdBuf, g_vk.pipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(bpc), &bpc);
        vkCmdDraw(m_cmdBuf, 6, 1, 0, 0);
        vkCmdEndRenderPass(m_cmdBuf);
        m_blurTexB.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    // 3. Main Wayland swapchain pass (clear transparent -> Liquid Glass pills -> snowdrifts -> Cairo UI overlay)
    VkClearValue clearCol{};
    clearCol.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    VkRenderPassBeginInfo srp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    srp.renderPass = sp->renderPass;
    srp.framebuffer = m_swapFramebuffers[imgIdx];
    srp.renderArea = {{0, 0}, m_swapExtent};
    srp.clearValueCount = 1;
    srp.pClearValues = &clearCol;
    vkCmdBeginRenderPass(m_cmdBuf, &srp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport svp{0.0f, 0.0f, float(m_swapExtent.width), float(m_swapExtent.height), 0.0f, 1.0f};
    VkRect2D ssc{{0, 0}, m_swapExtent};
    vkCmdSetViewport(m_cmdBuf, 0, 1, &svp);
    vkCmdSetScissor(m_cmdBuf, 0, 1, &ssc);

    if (canGlass) {
        VkDescriptorSet glassDs = (needBlur && m_blurTexB.view) ? m_dsGlass : m_dsGlassSharp;
        for (int i = 0; i < pillCount; ++i) {
            const auto &pill = pills[i];
            if (pill.w <= 2.0f || pill.h <= 2.0f || pill.opacity <= 0.002f) continue;

            GlassPushConstants pc{};
            pc.rect[0] = pill.x;
            pc.rect[1] = pill.y;
            pc.rect[2] = pill.w;
            pc.rect[3] = pill.h;
            pc.surfaceSize[0] = float(m_swapExtent.width);
            pc.surfaceSize[1] = float(m_swapExtent.height);
            pc.radius = pill.radius;
            pc.range = optics.bevel_width;
            pc.strength = optics.refraction_strength;
            pc.frost = needBlur ? optics.frost : 0.0f;
            pc.dispersion = optics.dispersion;
            pc.rimIntensity = optics.rim_intensity;
            pc.tint[0] = optics.tint_r;
            pc.tint[1] = optics.tint_g;
            pc.tint[2] = optics.tint_b;
            pc.tint[3] = optics.tint_a;
            pc.opacity = pill.opacity;
            pc.snowAmount = pill.snowAmount;

            vkCmdBindPipeline(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, sp->glassPipe);
            vkCmdBindDescriptorSets(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeLayout, 0, 1, &glassDs, 0, nullptr);
            vkCmdPushConstants(m_cmdBuf, g_vk.pipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDraw(m_cmdBuf, 6, 1, 0, 0);

            if (pill.snowAmount > 0.001f && pill.w > 20.0f && pill.opacity > 0.01f) {
                float snowH = 16.0f;
                GlassPushConstants spc = pc;
                spc.rect[1] = pill.y - snowH + 1.0f;
                spc.rect[3] = snowH;
                vkCmdBindPipeline(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, sp->snowPipe);
                vkCmdPushConstants(m_cmdBuf, g_vk.pipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                   0, sizeof(spc), &spc);
                vkCmdDraw(m_cmdBuf, 6, 1, 0, 0);
            }
        }
    }

    if (m_uiTex.view && m_uiTex.w > 0 && m_uiTex.h > 0) {
        GlassPushConstants upc{};
        if (uiRect) {
            upc.rect[0] = uiRect->x;
            upc.rect[1] = uiRect->y;
            upc.rect[2] = uiRect->w;
            upc.rect[3] = uiRect->h;
            upc.opacity = uiRect->opacity;
        } else {
            upc.rect[0] = 0.0f;
            upc.rect[1] = 0.0f;
            upc.rect[2] = float(m_swapExtent.width);
            upc.rect[3] = float(m_swapExtent.height);
            upc.opacity = 1.0f;
        }
        upc.surfaceSize[0] = float(m_swapExtent.width);
        upc.surfaceSize[1] = float(m_swapExtent.height);

        if (upc.rect[2] > 1.0f && upc.rect[3] > 1.0f && upc.opacity > 0.002f) {
            vkCmdBindPipeline(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, sp->uiPipe);
            vkCmdBindDescriptorSets(m_cmdBuf, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeLayout, 0, 1, &m_dsUi, 0, nullptr);
            vkCmdPushConstants(m_cmdBuf, g_vk.pipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(upc), &upc);
            vkCmdDraw(m_cmdBuf, 6, 1, 0, 0);
        }
    }

    vkCmdEndRenderPass(m_cmdBuf);
    if (vkEndCommandBuffer(m_cmdBuf) != VK_SUCCESS) return false;

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &m_imgAvailSem;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &m_cmdBuf;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &m_renderDoneSem;
    if (vkResetFences(g_vk.device, 1, &m_inFlightFence) != VK_SUCCESS) return false;
    if (vkQueueSubmit(g_vk.queue, 1, &si, m_inFlightFence) != VK_SUCCESS) {
        return false;
    }

    if (refreshBlur) m_cachedBlurRadius = blurRad;

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &m_renderDoneSem;
    pi.swapchainCount = 1;
    pi.pSwapchains = &m_swapchain;
    pi.pImageIndices = &imgIdx;
    VkResult pres = vkQueuePresentKHR(g_vk.queue, &pi);
    if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR) {
        m_needsSwapRecreate = true;
    }
    return pres == VK_SUCCESS || pres == VK_SUBOPTIMAL_KHR;
}

} // namespace liquiddock
