#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;
using Vec4 = std::array<uint32_t, 4>;

static void check(VkResult result, const char *what) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(what) + " failed: VkResult=" + std::to_string(result));
    }
}

static std::vector<uint32_t> read_spirv() {
    std::ifstream file(GPU_TCG_SHADER_PATH, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("cannot open compiled compute shader");
    const auto size = file.tellg();
    if (size <= 0 || (size % 4) != 0) throw std::runtime_error("invalid SPIR-V file size");
    std::vector<uint32_t> words(static_cast<size_t>(size) / 4);
    file.seekg(0);
    file.read(reinterpret_cast<char *>(words.data()), size);
    if (!file) throw std::runtime_error("failed to read SPIR-V file");
    return words;
}

struct Buffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void *mapped = nullptr;
    VkDeviceSize size = 0;
    VkMemoryPropertyFlags memory_flags = 0;
};

struct Timing {
    double input_copy_ms = 0;
    double cache_flush_ms = 0;
    double command_record_ms = 0;
    double queue_submit_ms = 0;
    double host_fence_wait_ms = 0;
    double cache_invalidate_ms = 0;
    double readback_ms = 0;
    double end_to_end_ms = 0;
    double queue_elapsed_ms = 0;
    double gpu_compute_ms = 0;
};

class VulkanBench {
public:
    explicit VulkanBench(const std::string &device_filter) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "gpu_tcg_experimental";
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        check(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");

        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices(count)");
        if (!count) throw std::runtime_error("no Vulkan physical devices");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices(list)");
        for (auto candidate : devices) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(candidate, &props);
            if (device_filter.empty() || std::string(props.deviceName).find(device_filter) != std::string::npos) {
                physical = candidate;
                properties = props;
                break;
            }
        }
        if (!physical) throw std::runtime_error("requested Vulkan device not found");
        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> queues(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &qcount, queues.data());
        for (uint32_t i = 0; i < qcount; ++i) {
            if ((queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                queue_family = i;
                break;
            }
            if ((queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && queue_family == UINT32_MAX) queue_family = i;
        }
        if (queue_family == UINT32_MAX) throw std::runtime_error("selected device has no compute queue");

        VkPhysicalDeviceMemoryProperties memory_properties{};
        vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
        VkPhysicalDeviceFeatures features{};
        vkGetPhysicalDeviceFeatures(physical, &features);
        uint64_t local_heap_bytes = 0, other_heap_bytes = 0;
        for (uint32_t i = 0; i < memory_properties.memoryHeapCount; ++i) {
            if (memory_properties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                local_heap_bytes += memory_properties.memoryHeaps[i].size;
            else
                other_heap_bytes += memory_properties.memoryHeaps[i].size;
        }
        std::cout << "vendor_id=0x" << std::hex << properties.vendorID << " device_id=0x" << properties.deviceID
                  << std::dec << " api=" << VK_VERSION_MAJOR(properties.apiVersion) << '.'
                  << VK_VERSION_MINOR(properties.apiVersion) << " compute_queue_family=" << queue_family
                  << " compute_queue_count=" << queues[queue_family].queueCount
                  << " timestamp_valid_bits=" << queues[queue_family].timestampValidBits
                  << " max_compute_invocations=" << properties.limits.maxComputeWorkGroupInvocations
                  << " max_compute_group_x=" << properties.limits.maxComputeWorkGroupSize[0]
                  << " push_constant_bytes=" << properties.limits.maxPushConstantsSize
                  << " shader_int16=" << (features.shaderInt16 ? "yes" : "no")
                  << " shader_int64=" << (features.shaderInt64 ? "yes" : "no")
                  << " device_local_heap_bytes=" << local_heap_bytes
                  << " other_heap_bytes=" << other_heap_bytes << "\n";

        float priority = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = queue_family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        check(vkCreateDevice(physical, &dci, nullptr, &device), "vkCreateDevice");
        vkGetDeviceQueue(device, queue_family, 0, &queue);

        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = queue_family;
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        check(vkCreateCommandPool(device, &pci, nullptr, &command_pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = command_pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &cai, &command_buffer), "vkAllocateCommandBuffers");
        VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = 4;
        check(vkCreateQueryPool(device, &qpci, nullptr, &timestamp_pool), "vkCreateQueryPool");
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(device, &fci, nullptr, &fence), "vkCreateFence");

        auto words = read_spirv();
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = words.size() * sizeof(uint32_t);
        smci.pCode = words.data();
        check(vkCreateShaderModule(device, &smci, nullptr, &shader), "vkCreateShaderModule");
        VkDescriptorSetLayoutBinding bindings[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dlci.bindingCount = 3;
        dlci.pBindings = bindings;
        check(vkCreateDescriptorSetLayout(device, &dlci, nullptr, &descriptor_layout), "vkCreateDescriptorSetLayout");
        VkPushConstantRange push{};
        push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        push.size = 2 * sizeof(uint32_t);
        VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &descriptor_layout;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &push;
        check(vkCreatePipelineLayout(device, &plci, nullptr, &pipeline_layout), "vkCreatePipelineLayout");
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = shader;
        stage.pName = "main";
        VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpci.stage = stage;
        cpci.layout = pipeline_layout;
        check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline), "vkCreateComputePipelines");
        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 1;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &pool_size;
        check(vkCreateDescriptorPool(device, &dpci, nullptr, &descriptor_pool), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool = descriptor_pool;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts = &descriptor_layout;
        check(vkAllocateDescriptorSets(device, &dsai, &descriptor_set), "vkAllocateDescriptorSets");
    }

    ~VulkanBench() {
        if (device) vkDeviceWaitIdle(device);
        destroy_buffer(a); destroy_buffer(b); destroy_buffer(out);
        if (device) {
            if (descriptor_pool) vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (pipeline_layout) vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
            if (descriptor_layout) vkDestroyDescriptorSetLayout(device, descriptor_layout, nullptr);
            if (shader) vkDestroyShaderModule(device, shader, nullptr);
            if (fence) vkDestroyFence(device, fence, nullptr);
            if (timestamp_pool) vkDestroyQueryPool(device, timestamp_pool, nullptr);
            if (command_pool) vkDestroyCommandPool(device, command_pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    const char *name() const { return properties.deviceName; }
    VkDeviceSize max_storage_range() const { return properties.limits.maxStorageBufferRange; }
    bool coherent_memory() const { return coherent; }
    bool device_local_buffer_memory() const { return (a.memory_flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0; }

    void prepare(size_t count) {
        destroy_buffer(a); destroy_buffer(b); destroy_buffer(out);
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(count * sizeof(Vec4));
        a = create_buffer(bytes); b = create_buffer(bytes); out = create_buffer(bytes);
        VkDescriptorBufferInfo infos[3]{{a.handle, 0, bytes}, {b.handle, 0, bytes}, {out.handle, 0, bytes}};
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = descriptor_set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
    }

    Timing run(const std::vector<Vec4> &in_a, const std::vector<Vec4> &in_b,
               std::vector<Vec4> &result, uint32_t rounds) {
        const size_t bytes = in_a.size() * sizeof(Vec4);
        const auto total_start = Clock::now();
        auto stage_start = Clock::now();
        std::memcpy(a.mapped, in_a.data(), bytes);
        std::memcpy(b.mapped, in_b.data(), bytes);
        auto stage_done = Clock::now();
        Timing timing;
        timing.input_copy_ms = std::chrono::duration<double, std::milli>(stage_done - stage_start).count();
        stage_start = stage_done;
        flush(a); flush(b);
        stage_done = Clock::now();
        timing.cache_flush_ms = std::chrono::duration<double, std::milli>(stage_done - stage_start).count();
        stage_start = stage_done;
        check(vkResetFences(device, 1, &fence), "vkResetFences");
        check(vkResetCommandBuffer(command_buffer, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(command_buffer, &bi), "vkBeginCommandBuffer");
        vkCmdResetQueryPool(command_buffer, timestamp_pool, 0, 4);
        VkBufferMemoryBarrier pre[2]{};
        for (auto &barrier : pre) {
            barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        }
        pre[0].buffer = a.handle; pre[0].size = VK_WHOLE_SIZE;
        pre[1].buffer = b.handle; pre[1].size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 2, pre, 0, nullptr);
        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1,
                                &descriptor_set, 0, nullptr);
        uint32_t params[2]{static_cast<uint32_t>(in_a.size()), rounds};
        vkCmdPushConstants(command_buffer, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
        vkCmdWriteTimestamp(command_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamp_pool, 0);
        vkCmdWriteTimestamp(command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, timestamp_pool, 1);
        vkCmdDispatch(command_buffer, static_cast<uint32_t>((in_a.size() + 63) / 64), 1, 1);
        vkCmdWriteTimestamp(command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, timestamp_pool, 2);
        VkBufferMemoryBarrier post{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        post.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        post.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.buffer = out.handle; post.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &post, 0, nullptr);
        check(vkEndCommandBuffer(command_buffer), "vkEndCommandBuffer");
        stage_done = Clock::now();
        timing.command_record_ms = std::chrono::duration<double, std::milli>(stage_done - stage_start).count();
        stage_start = stage_done;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command_buffer;
        check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
        stage_done = Clock::now();
        timing.queue_submit_ms = std::chrono::duration<double, std::milli>(stage_done - stage_start).count();
        stage_start = stage_done;
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        stage_done = Clock::now();
        timing.host_fence_wait_ms = std::chrono::duration<double, std::milli>(stage_done - stage_start).count();
        stage_start = stage_done;
        invalidate(out);
        stage_done = Clock::now();
        timing.cache_invalidate_ms = std::chrono::duration<double, std::milli>(stage_done - stage_start).count();
        stage_start = stage_done;
        std::memcpy(result.data(), out.mapped, bytes);
        const auto done = Clock::now();
        timing.readback_ms = std::chrono::duration<double, std::milli>(done - stage_start).count();
        uint64_t timestamps[4]{};
        check(vkGetQueryPoolResults(device, timestamp_pool, 0, 4, sizeof(timestamps), timestamps,
                                    sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
              "vkGetQueryPoolResults");
        timing.end_to_end_ms = std::chrono::duration<double, std::milli>(done - total_start).count();
        timing.queue_elapsed_ms = static_cast<double>(timestamps[3] - timestamps[0]) * properties.limits.timestampPeriod / 1.0e6;
        timing.gpu_compute_ms = static_cast<double>(timestamps[2] - timestamps[1]) * properties.limits.timestampPeriod / 1.0e6;
        return timing;
    }

private:
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
        VkPhysicalDeviceMemoryProperties mem{};
        vkGetPhysicalDeviceMemoryProperties(physical, &mem);
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & required) == required &&
                (mem.memoryTypes[i].propertyFlags & preferred) == preferred) return i;
        }
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & required) == required) return i;
        throw std::runtime_error("no compatible Vulkan memory type");
    }
    Buffer create_buffer(VkDeviceSize size) {
        Buffer bfr{}; bfr.size = size;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device, &bci, nullptr, &bfr.handle), "vkCreateBuffer");
        VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device, bfr.handle, &req);
        VkPhysicalDeviceMemoryProperties mem{}; vkGetPhysicalDeviceMemoryProperties(physical, &mem);
        uint32_t type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        coherent = (mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        bfr.memory_flags = mem.memoryTypes[type].propertyFlags;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size; mai.memoryTypeIndex = type;
        check(vkAllocateMemory(device, &mai, nullptr, &bfr.memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device, bfr.handle, bfr.memory, 0), "vkBindBufferMemory");
        check(vkMapMemory(device, bfr.memory, 0, size, 0, &bfr.mapped), "vkMapMemory");
        return bfr;
    }
    void flush(const Buffer &buf) {
        if (coherent) return;
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = buf.memory; range.offset = 0; range.size = VK_WHOLE_SIZE;
        check(vkFlushMappedMemoryRanges(device, 1, &range), "vkFlushMappedMemoryRanges");
    }
    void invalidate(const Buffer &buf) {
        if (coherent) return;
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = buf.memory; range.offset = 0; range.size = VK_WHOLE_SIZE;
        check(vkInvalidateMappedMemoryRanges(device, 1, &range), "vkInvalidateMappedMemoryRanges");
    }
    void destroy_buffer(Buffer &buf) {
        if (!device) return;
        if (buf.mapped) vkUnmapMemory(device, buf.memory);
        if (buf.handle) vkDestroyBuffer(device, buf.handle, nullptr);
        if (buf.memory) vkFreeMemory(device, buf.memory, nullptr);
        buf = {};
    }

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queue_family = UINT32_MAX;
    VkCommandPool command_pool = VK_NULL_HANDLE;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkQueryPool timestamp_pool = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptor_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
    VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
    Buffer a{}, b{}, out{};
    bool coherent = false;
};

static Vec4 calculate(Vec4 x, Vec4 y, uint32_t rounds) {
    for (uint32_t r = 0; r < rounds; ++r) {
        for (size_t lane = 0; lane < 4; ++lane) {
            x[lane] = x[lane] * y[lane] + (r + 1u);
            y[lane] = (y[lane] ^ x[lane]);
            y[lane] = (y[lane] << 3) | (y[lane] >> 29);
        }
    }
    for (size_t lane = 0; lane < 4; ++lane) x[lane] ^= y[lane];
    return x;
}

int main(int argc, char **argv) try {
    const std::string filter = argc > 1 ? argv[1] : "";
    VulkanBench gpu(filter);
    std::cout << "device=\"" << gpu.name() << "\" api=Vulkan-1.1 maxStorageBufferRange="
              << gpu.max_storage_range() << " bytes\n";
    constexpr uint32_t rounds = 512;
    std::cout << "rounds=" << rounds << " lanes_per_item=4 local_size=64; GPU mapped buffers are host-visible; end-to-end includes input copy, submit, fence, invalidation and output copy\n";
    std::cout << "count,cpu_ms_median,gpu_compute_ms_median,gpu_queue_elapsed_ms_median,input_copy_ms_median,flush_ms_median,command_record_ms_median,queue_submit_call_ms_median,host_fence_wait_ms_median,invalidate_ms_median,readback_ms_median,gpu_end_to_end_ms_median,speedup,equivalent,gpu_mapped_buffer_bytes\n";
    std::ofstream raw("gpu_samples.csv", std::ios::app);
    if (!raw) throw std::runtime_error("cannot open gpu_samples.csv for appending");
    raw << "device,count,sample,input_copy_ms,flush_ms,command_record_ms,queue_submit_call_ms,host_fence_wait_ms,invalidate_ms,readback_ms,queue_elapsed_ms,gpu_compute_ms,end_to_end_ms,all_results_equal\n";
    for (size_t count : {size_t(256), size_t(4096), size_t(65536), size_t(262144)}) {
        std::vector<Vec4> a(count), b(count), cpu(count), actual(count);
        for (size_t i = 0; i < count; ++i) {
            for (size_t lane = 0; lane < 4; ++lane) {
                a[i][lane] = static_cast<uint32_t>(i * 17 + lane * 101 + 3);
                b[i][lane] = static_cast<uint32_t>(i * 31 + lane * 53 + 7);
            }
        }
        const size_t bytes = count * sizeof(Vec4) * 3;
        gpu.prepare(count);
        if (count == 256) {
            std::cout << "mapped_memory_coherent=" << (gpu.coherent_memory() ? "yes" : "no")
                      << " mapped_memory_device_local=" << (gpu.device_local_buffer_memory() ? "yes" : "no") << "\n";
        }
        auto cpu_pass = [&] {
            const auto start = Clock::now();
            for (size_t i = 0; i < count; ++i) cpu[i] = calculate(a[i], b[i], rounds);
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        };
        (void)cpu_pass(); // warm-up
        std::array<double, 5> cpu_samples{};
        for (double &sample : cpu_samples) sample = cpu_pass();
        std::sort(cpu_samples.begin(), cpu_samples.end());
        const double cpu_ms = cpu_samples[2];
        (void)gpu.run(a, b, actual, rounds); // pipeline/warm-up
        std::array<Timing, 10> samples{};
        for (size_t sample_index = 0; sample_index < samples.size(); ++sample_index) {
            samples[sample_index] = gpu.run(a, b, actual, rounds);
            const bool sample_equal = cpu == actual;
            raw << '"' << gpu.name() << "\"," << count << ',' << sample_index << ','
                << std::setprecision(9) << samples[sample_index].input_copy_ms << ','
                << samples[sample_index].cache_flush_ms << ',' << samples[sample_index].command_record_ms << ','
                << samples[sample_index].queue_submit_ms << ',' << samples[sample_index].host_fence_wait_ms << ','
                << samples[sample_index].cache_invalidate_ms << ',' << samples[sample_index].readback_ms << ','
                << samples[sample_index].queue_elapsed_ms << ',' << samples[sample_index].gpu_compute_ms << ','
                << samples[sample_index].end_to_end_ms << ',' << (sample_equal ? "yes" : "NO") << '\n';
            raw.flush();
            if (!sample_equal) throw std::runtime_error("CPU/GPU result mismatch during timed sample");
        }
        auto median = [](std::array<Timing, 10> values, double Timing::*field) {
            std::sort(values.begin(), values.end(), [field](const Timing &l, const Timing &r) { return l.*field < r.*field; });
            return values[2].*field;
        };
        const double gpu_ms = median(samples, &Timing::end_to_end_ms);
        const bool equal = cpu == actual;
        const double speedup = cpu_ms / gpu_ms;
        std::cout << count << ',' << std::fixed << std::setprecision(3) << cpu_ms << ','
                  << median(samples, &Timing::gpu_compute_ms) << ',' << median(samples, &Timing::queue_elapsed_ms) << ','
                  << median(samples, &Timing::input_copy_ms) << ',' << median(samples, &Timing::cache_flush_ms) << ','
                  << median(samples, &Timing::command_record_ms) << ',' << median(samples, &Timing::queue_submit_ms) << ','
                  << median(samples, &Timing::host_fence_wait_ms) << ',' << median(samples, &Timing::cache_invalidate_ms) << ','
                  << median(samples, &Timing::readback_ms) << ','
                  << gpu_ms << ',' << std::setprecision(2) << speedup << ',' << (equal ? "yes" : "NO") << ',' << bytes << "\n";
        if (!equal) throw std::runtime_error("CPU/GPU result mismatch");
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr << "ERROR: " << e.what() << "\n";
    return 1;
}
