// SPDX-License-Identifier: MIT
// A single graphics queue, one offscreen integer attachment, and one staging
// buffer. No display surface, presentation queue or window-system extensions.
#include "common.h"
#include "shaders.h"
#include <vulkan/vulkan.h>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
constexpr VkFormat color = VK_FORMAT_R8G8B8A8_UINT;
void result(VkResult rc, const char *where) {
    if (rc != VK_SUCCESS)
        throw std::runtime_error(string(where) + " returned VkResult " + std::to_string(rc));
}
#define VK_TRY(expression) result((expression), #expression)

template<typename T> T info(VkStructureType type) {
    T item{};
    item.sType = type;
    return item;
}

struct Vulkan {
    VkInstance instance{};
    PFN_vkGetPhysicalDeviceProperties2KHR properties2{};
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDevice device{};
    uint32_t family{};
    VkQueue queue{};
    VkImage image{};
    VkDeviceMemory image_memory{};
    VkImageView view{};
    VkBuffer buffer{};
    VkDeviceMemory staging{};
    bool coherent{};
    void *mapped{};
    VkRenderPass pass{};
    VkFramebuffer framebuffer{};
    VkShaderModule vertex{}, fragment{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkFence fence{};
    bool submitted{};

    ~Vulkan() {
        if (device) {
            if (submitted) (void)vkDeviceWaitIdle(device);
            if (fence) vkDestroyFence(device, fence, nullptr);
            if (pool) vkDestroyCommandPool(device, pool, nullptr);
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
            if (fragment) vkDestroyShaderModule(device, fragment, nullptr);
            if (vertex) vkDestroyShaderModule(device, vertex, nullptr);
            if (framebuffer) vkDestroyFramebuffer(device, framebuffer, nullptr);
            if (pass) vkDestroyRenderPass(device, pass, nullptr);
            if (mapped) vkUnmapMemory(device, staging);
            if (buffer) vkDestroyBuffer(device, buffer, nullptr);
            if (staging) vkFreeMemory(device, staging, nullptr);
            if (view) vkDestroyImageView(device, view, nullptr);
            if (image) vkDestroyImage(device, image, nullptr);
            if (image_memory) vkFreeMemory(device, image_memory, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    bool extension(VkPhysicalDevice candidate, const char *name) {
        uint32_t count = 0;
        VK_TRY(vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, nullptr));
        std::vector<VkExtensionProperties> extensions(count);
        VK_TRY(vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, extensions.data()));
        for (auto &entry : extensions)
            if (!std::strcmp(entry.extensionName, name)) return true;
        return false;
    }

    bool suitable(VkPhysicalDevice candidate) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        std::printf("VULKAN device=%s vendor=%#x device_id=%#x type=%u api=%u.%u.%u\n",
                    properties.deviceName, properties.vendorID, properties.deviceID,
                    static_cast<unsigned>(properties.deviceType), VK_API_VERSION_MAJOR(properties.apiVersion),
                    VK_API_VERSION_MINOR(properties.apiVersion), VK_API_VERSION_PATCH(properties.apiVersion));
        if (!extension(candidate, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME)) return false;
        auto driver = info<VkPhysicalDeviceDriverProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES);
        auto extended = info<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        extended.pNext = &driver;
        properties2(candidate, &extended);
        std::printf("VULKAN driver=%s id=%u info=%s\n", driver.driverName,
                    static_cast<unsigned>(driver.driverID), driver.driverInfo);
#ifdef R76S_LAB
        return properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU &&
               driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE &&
               string(properties.deviceName).find("llvmpipe") != string::npos;
#else
        if (properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
            properties.vendorID != 0x13b5 || driver.driverID != VK_DRIVER_ID_MESA_PANVK ||
            !mali_g52(properties.deviceName)) return false;
        return true;
#endif
    }

    void initialize() {
        auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName = "r76s-gpu-verify";
        // Mesa 26.1.6's v7 PanVK reports Vulkan 1.0 even when the ICD
        // manifest and the Vulkan loader advertise newer API versions.
        app.apiVersion = VK_API_VERSION_1_0;
        const char *property_extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        auto create = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        create.pApplicationInfo = &app;
        create.enabledExtensionCount = 1;
        create.ppEnabledExtensionNames = &property_extension;
        VkResult rc = vkCreateInstance(&create, nullptr, &instance);
        if (rc == VK_ERROR_INCOMPATIBLE_DRIVER) throw Unavailable("Vulkan instance has no compatible ICD");
        if (rc == VK_ERROR_EXTENSION_NOT_PRESENT) throw Unavailable("Vulkan properties2 is missing");
        result(rc, "vkCreateInstance");
        properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
            vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR"));
        available(properties2, "Vulkan properties2 query is missing");
        uint32_t count = 0;
        rc = vkEnumeratePhysicalDevices(instance, &count, nullptr);
        if (rc == VK_ERROR_INCOMPATIBLE_DRIVER) throw Unavailable("No compatible Vulkan device");
        // Debian's loader can coalesce an ICD refusing this experimental
        // architecture into VK_ERROR_INITIALIZATION_FAILED during enumeration.
        // Keep the original code visible and never count this as a render.
        if (rc == VK_ERROR_INITIALIZATION_FAILED && !std::getenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER"))
            throw Unavailable("vkEnumeratePhysicalDevices returned VkResult -3 without experimental PanVK");
        result(rc, "vkEnumeratePhysicalDevices");
        available(count > 0, "No Vulkan physical device");
        std::vector<VkPhysicalDevice> devices(count);
        VK_TRY(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
        for (auto candidate : devices) {
            if (suitable(candidate)) {
                gpu = candidate;
                break;
            }
        }
#ifdef R76S_LAB
        available(gpu, "Lab requires Lavapipe");
#else
        available(gpu, "Mesa PanVK Mali-G52 integrated GPU required");
#endif
        VkImageFormatProperties format{};
        rc = vkGetPhysicalDeviceImageFormatProperties(
            gpu, color, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &format);
        if (rc == VK_ERROR_FORMAT_NOT_SUPPORTED) throw Unavailable("Missing RGBA8_UINT attachment support");
        result(rc, "vkGetPhysicalDeviceImageFormatProperties");
        available(format.maxExtent.width >= width && format.maxExtent.height >= height &&
                  (format.sampleCounts & VK_SAMPLE_COUNT_1_BIT), "Vulkan attachment size unsupported");
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
        for (family=0; family<count; ++family)
            if (families[family].queueCount && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
        available(family < count, "No Vulkan graphics queue");
        const float priority = 1.0f;
        auto q = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        auto d = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        d.queueCreateInfoCount = 1;
        d.pQueueCreateInfos = &q;
        VK_TRY(vkCreateDevice(gpu, &d, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
#ifndef R76S_LAB
        available(extension(gpu, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME), "Missing Vulkan DRM properties");
        auto drm = info<VkPhysicalDeviceDrmPropertiesEXT>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT);
        auto extended = info<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        extended.pNext = &drm;
        properties2(gpu, &extended);
        available(drm.hasRender && drm.renderMajor >= 0 && drm.renderMinor >= 0,
                  "Vulkan physical device has no DRM render node");
        require_render_fd(drm.renderMajor, drm.renderMinor);
#endif
    }

    VkMemoryPropertyFlags allocate(const VkMemoryRequirements &needs, VkMemoryPropertyFlags required,
                                   VkMemoryPropertyFlags preferred, VkDeviceMemory *allocation) {
        uint32_t index = memory.memoryTypeCount;
        for (uint32_t i=0; i<memory.memoryTypeCount; ++i) {
            auto flags = memory.memoryTypes[i].propertyFlags;
            if (!(needs.memoryTypeBits & (1u << i)) || (flags & required) != required) continue;
            if (flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) continue;
            index = i;
            if ((flags & preferred) == preferred) break;
        }
        require(index < memory.memoryTypeCount, "No compatible Vulkan memory type");
        auto a = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        a.allocationSize = needs.size;
        a.memoryTypeIndex = index;
        VK_TRY(vkAllocateMemory(device, &a, nullptr, allocation));
        return memory.memoryTypes[index].propertyFlags;
    }

    void attachments() {
        auto spec = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        spec.imageType = VK_IMAGE_TYPE_2D;
        spec.format = color;
        spec.extent = {width, height, 1};
        spec.mipLevels = spec.arrayLayers = 1;
        spec.samples = VK_SAMPLE_COUNT_1_BIT;
        spec.tiling = VK_IMAGE_TILING_OPTIMAL;
        spec.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        spec.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        spec.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VK_TRY(vkCreateImage(device, &spec, nullptr, &image));
        VkMemoryRequirements sizes{};
        vkGetImageMemoryRequirements(device, image, &sizes);
        allocate(sizes, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &image_memory);
        VK_TRY(vkBindImageMemory(device, image, image_memory, 0));
        auto v = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        v.image = image;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = color;
        v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_TRY(vkCreateImageView(device, &v, nullptr, &view));
        auto b = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        b.size = byte_count;
        b.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        b.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VK_TRY(vkCreateBuffer(device, &b, nullptr, &buffer));
        vkGetBufferMemoryRequirements(device, buffer, &sizes);
        auto flags = allocate(sizes, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &staging);
        coherent = flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VK_TRY(vkBindBufferMemory(device, buffer, staging, 0));
        VK_TRY(vkMapMemory(device, staging, 0, VK_WHOLE_SIZE, 0, &mapped));

        VkAttachmentDescription attachment{};
        attachment.format = color;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &ref;
        VkSubpassDependency deps[2]{};
        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].srcSubpass = 0;
        deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        auto render = info<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        render.attachmentCount = 1;
        render.pAttachments = &attachment;
        render.subpassCount = 1;
        render.pSubpasses = &subpass;
        render.dependencyCount = 2;
        render.pDependencies = deps;
        VK_TRY(vkCreateRenderPass(device, &render, nullptr, &pass));
        auto fb = info<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &view;
        fb.width = width;
        fb.height = height;
        fb.layers = 1;
        VK_TRY(vkCreateFramebuffer(device, &fb, nullptr, &framebuffer));
    }

    template<size_t N>
    void module(const uint32_t (&code)[N], VkShaderModule *out) {
        auto m = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        m.codeSize = sizeof(code);
        m.pCode = code;
        VK_TRY(vkCreateShaderModule(device, &m, nullptr, out));
    }

    void graphics() {
        module(vk_vert, &vertex);
        module(vk_frag, &fragment);
        VkPushConstantRange seed{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(uint32_t)};
        auto pl = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &seed;
        VK_TRY(vkCreatePipelineLayout(device, &pl, nullptr, &layout));
        VkPipelineShaderStageCreateInfo stages[2]{};
        for (int n=0; n<2; ++n) {
            stages[n].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[n].stage = n ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            stages[n].module = n ? fragment : vertex;
            stages[n].pName = "main";
        }
        auto vi = info<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        auto ia = info<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0, 0, float(width), float(height), 0, 1};
        VkRect2D rect{{0, 0}, {width, height}};
        auto vp = info<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        vp.viewportCount = vp.scissorCount = 1;
        vp.pViewports = &viewport;
        vp.pScissors = &rect;
        auto raster = info<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        auto ms = info<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState write{};
        write.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        auto blend = info<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blend.attachmentCount = 1;
        blend.pAttachments = &write;
        auto pipe = info<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        pipe.stageCount = 2;
        pipe.pStages = stages;
        pipe.pVertexInputState = &vi;
        pipe.pInputAssemblyState = &ia;
        pipe.pViewportState = &vp;
        pipe.pRasterizationState = &raster;
        pipe.pMultisampleState = &ms;
        pipe.pColorBlendState = &blend;
        pipe.layout = layout;
        pipe.renderPass = pass;
        VK_TRY(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipe, nullptr, &pipeline));
        auto p = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        p.queueFamilyIndex = family;
        VK_TRY(vkCreateCommandPool(device, &p, nullptr, &pool));
        auto c = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        c.commandPool = pool;
        c.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        c.commandBufferCount = 1;
        VK_TRY(vkAllocateCommandBuffers(device, &c, &command));
        auto f = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        VK_TRY(vkCreateFence(device, &f, nullptr, &fence));
    }

    void draw(uint32_t frame) {
        if (frame) {
            VK_TRY(vkResetCommandPool(device, pool, 0));
            VK_TRY(vkResetFences(device, 1, &fence));
        }
        auto begin = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VK_TRY(vkBeginCommandBuffer(command, &begin));
        VkClearValue clear{};
        clear.color.uint32[0] = 57;
        clear.color.uint32[1] = 90;
        clear.color.uint32[2] = 131;
        clear.color.uint32[3] = 4;
        auto rp = info<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        rp.renderPass = pass;
        rp.framebuffer = framebuffer;
        rp.renderArea = {{0, 0}, {width, height}};
        rp.clearValueCount = 1;
        rp.pClearValues = &clear;
        vkCmdBeginRenderPass(command, &rp, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        uint32_t seed = seed_for(frame);
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(seed), &seed);
        vkCmdDraw(command, 3, 1, 0, 0);
        vkCmdEndRenderPass(command);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        auto barrier = info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = buffer;
        barrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                             0, nullptr, 1, &barrier, 0, nullptr);
        VK_TRY(vkEndCommandBuffer(command));
        auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        VK_TRY(vkQueueSubmit(queue, 1, &submit, fence));
        submitted = true;
        VK_TRY(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
        submitted = false;
        if (!coherent) {
            auto invalidate = info<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
            invalidate.memory = staging;
            invalidate.size = VK_WHOLE_SIZE;
            VK_TRY(vkInvalidateMappedMemoryRanges(device, 1, &invalidate));
        }
        check_pixels(static_cast<const uint8_t *>(mapped), frame);
    }
};
}

void render_vulkan(uint32_t frames) {
    Vulkan context;
    context.initialize();
    context.attachments();
    context.graphics();
    for (uint32_t frame=0; frame<frames; ++frame) context.draw(frame);
}
