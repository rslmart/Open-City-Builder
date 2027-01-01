// The Vulkan entry points the driver uses, fetched at run time through the vkGetInstanceProcAddr the window system hands over
// (SDL_Vulkan_GetVkGetInstanceProcAddr): nothing links the Vulkan loader, so the game starts on a computer without one and
// takes the OpenGL driver there.
#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

namespace vkapi {

#define OCB_VK_GLOBAL(X)                       \
    X(vkCreateInstance)                        \
    X(vkEnumerateInstanceExtensionProperties)  \
    X(vkEnumerateInstanceLayerProperties)      \
    X(vkEnumerateInstanceVersion)

#define OCB_VK_INSTANCE(X)                          \
    X(vkDestroyInstance)                            \
    X(vkEnumeratePhysicalDevices)                   \
    X(vkGetPhysicalDeviceProperties)                \
    X(vkGetPhysicalDeviceQueueFamilyProperties)     \
    X(vkGetPhysicalDeviceMemoryProperties)          \
    X(vkGetPhysicalDeviceFormatProperties)          \
    X(vkGetPhysicalDeviceFeatures)                  \
    X(vkEnumerateDeviceExtensionProperties)         \
    X(vkCreateDevice)                               \
    X(vkGetDeviceProcAddr)                          \
    X(vkDestroySurfaceKHR)                          \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)         \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)    \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)         \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)    \
    X(vkCreateDebugUtilsMessengerEXT)               \
    X(vkDestroyDebugUtilsMessengerEXT)

#define OCB_VK_DEVICE(X)             \
    X(vkDestroyDevice)               \
    X(vkGetDeviceQueue)              \
    X(vkQueueSubmit)                 \
    X(vkQueueWaitIdle)               \
    X(vkDeviceWaitIdle)              \
    X(vkCreateCommandPool)           \
    X(vkDestroyCommandPool)          \
    X(vkResetCommandPool)            \
    X(vkAllocateCommandBuffers)      \
    X(vkBeginCommandBuffer)          \
    X(vkEndCommandBuffer)            \
    X(vkCreateFence)                 \
    X(vkDestroyFence)                \
    X(vkWaitForFences)               \
    X(vkResetFences)                 \
    X(vkCreateSemaphore)             \
    X(vkDestroySemaphore)            \
    X(vkCreateBuffer)                \
    X(vkDestroyBuffer)               \
    X(vkGetBufferMemoryRequirements) \
    X(vkCreateImage)                 \
    X(vkDestroyImage)                \
    X(vkGetImageMemoryRequirements)  \
    X(vkAllocateMemory)              \
    X(vkFreeMemory)                  \
    X(vkBindBufferMemory)            \
    X(vkBindImageMemory)             \
    X(vkMapMemory)                   \
    X(vkInvalidateMappedMemoryRanges) \
    X(vkCreateImageView)             \
    X(vkDestroyImageView)            \
    X(vkCreateSampler)               \
    X(vkDestroySampler)              \
    X(vkCreateShaderModule)          \
    X(vkDestroyShaderModule)         \
    X(vkCreateDescriptorSetLayout)   \
    X(vkDestroyDescriptorSetLayout)  \
    X(vkCreatePipelineLayout)        \
    X(vkDestroyPipelineLayout)       \
    X(vkCreateDescriptorPool)        \
    X(vkDestroyDescriptorPool)       \
    X(vkAllocateDescriptorSets)      \
    X(vkFreeDescriptorSets)          \
    X(vkUpdateDescriptorSets)        \
    X(vkCreateRenderPass)            \
    X(vkDestroyRenderPass)           \
    X(vkCreateFramebuffer)           \
    X(vkDestroyFramebuffer)          \
    X(vkCreatePipelineCache)         \
    X(vkGetPipelineCacheData)        \
    X(vkDestroyPipelineCache)        \
    X(vkCreateGraphicsPipelines)     \
    X(vkDestroyPipeline)             \
    X(vkCmdBeginRenderPass)          \
    X(vkCmdEndRenderPass)            \
    X(vkCmdBindPipeline)             \
    X(vkCmdBindDescriptorSets)       \
    X(vkCmdBindVertexBuffers)        \
    X(vkCmdBindIndexBuffer)          \
    X(vkCmdPushConstants)            \
    X(vkCmdDraw)                     \
    X(vkCmdDrawIndexed)              \
    X(vkCmdSetViewport)              \
    X(vkCmdSetScissor)               \
    X(vkCmdClearAttachments)         \
    X(vkCmdClearColorImage)          \
    X(vkCmdClearDepthStencilImage)   \
    X(vkCmdPipelineBarrier)          \
    X(vkCmdCopyBufferToImage)        \
    X(vkCmdCopyImageToBuffer)        \
    X(vkCmdCopyImage)                \
    X(vkCmdBlitImage)                \
    X(vkCmdResolveImage)             \
    X(vkCreateSwapchainKHR)          \
    X(vkDestroySwapchainKHR)         \
    X(vkGetSwapchainImagesKHR)       \
    X(vkAcquireNextImageKHR)         \
    X(vkQueuePresentKHR)

struct Functions {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#define OCB_VK_DECLARE(name) PFN_##name name = nullptr;
    OCB_VK_GLOBAL(OCB_VK_DECLARE)
    OCB_VK_INSTANCE(OCB_VK_DECLARE)
    OCB_VK_DEVICE(OCB_VK_DECLARE)
#undef OCB_VK_DECLARE
};

// false when the loader gives no vkCreateInstance (no usable Vulkan here)
bool LoadGlobal(Functions& fn, PFN_vkGetInstanceProcAddr getInstanceProcAddr);
void LoadInstance(Functions& fn, VkInstance instance);
void LoadDevice(Functions& fn, VkDevice device);
const char* ResultName(VkResult r);

}  // namespace vkapi
