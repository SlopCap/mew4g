#include <string>
#include <fstream>
#include <unordered_set>
#include <vector>
#include <cstring>

#include "dxvk_asynccompiler.h"
#include "dxvk_device.h"
#include "dxvk_pipecompiler.h"
#include "dxvk_pipemanager.h"
#include "dxvk_state_cache.h"

namespace dxvk {

  namespace {
    const unsigned char* g_psoData = nullptr;
    size_t g_psoSize = 0;
    std::string g_psoCapturePath;
    dxvk::mutex g_psoFileMutex;
  }

  extern "C" void mew4g_dxvk_pso_configure(const void* data, size_t size, const char* path) {
    g_psoData = static_cast<const unsigned char*>(data);
    g_psoSize = size;
    g_psoCapturePath = path ? path : "";
  }

  namespace {
    constexpr uint32_t PsoMagic = 0x34575350; // PSW4
    constexpr uint32_t PsoVersion = 1;
    constexpr uint32_t PsoMaxRecord = 16 * 1024 * 1024;

    struct PsoDevice {
      uint32_t vendor, device, driver, api;
      uint8_t uuid[VK_UUID_SIZE];
      Sha1Digest features;
    };
    struct PsoHeader {
      uint32_t magic, version, type, size;
      PsoDevice device;
      Sha1Digest checksum;
    };
    struct PsoGraphics {
      Sha1Digest shaders[5];
      DxvkGraphicsPipelineStateInfo state;
      DxvkRenderPassFormat format;
    };
    struct PsoCompute {
      Sha1Digest shader;
      DxvkComputePipelineStateInfo state;
    };
    PsoDevice psoDevice(const DxvkDevice* device) {
      const auto& p = device->properties().core.properties;
      PsoDevice result = { };
      result.vendor = p.vendorID; result.device = p.deviceID;
      result.driver = p.driverVersion; result.api = p.apiVersion;
      std::memcpy(result.uuid, p.pipelineCacheUUID, sizeof(result.uuid));
      const auto& f = device->features();
      // Ignore sType/pNext pointers; hash the enabled feature values only.
      std::vector<Sha1Data> chunks;
      chunks.push_back({ MEW4G_PSO_REVISION, sizeof(MEW4G_PSO_REVISION) - 1 });
      chunks.push_back({ &f.core.features, sizeof(f.core.features) });
#define PSO_FEATURES(member, first) \
      chunks.push_back({ &f.member.first, sizeof(f.member) - offsetof(decltype(f.member), first) })
      PSO_FEATURES(shaderDrawParameters, shaderDrawParameters);
      PSO_FEATURES(ext4444Formats, formatA4R4G4B4);
      PSO_FEATURES(extCustomBorderColor, customBorderColors);
      PSO_FEATURES(extDepthClipEnable, depthClipEnable);
      PSO_FEATURES(extExtendedDynamicState, extendedDynamicState);
      PSO_FEATURES(extHostQueryReset, hostQueryReset);
      PSO_FEATURES(extMemoryPriority, memoryPriority);
      PSO_FEATURES(extNonSeamlessCubeMap, nonSeamlessCubeMap);
      PSO_FEATURES(extRobustness2, robustBufferAccess2);
      PSO_FEATURES(extShaderDemoteToHelperInvocation, shaderDemoteToHelperInvocation);
      PSO_FEATURES(extTransformFeedback, transformFeedback);
      PSO_FEATURES(extVertexAttributeDivisor, vertexAttributeInstanceRateDivisor);
      PSO_FEATURES(khrBufferDeviceAddress, bufferDeviceAddress);
      PSO_FEATURES(khrTimelineSemaphore, timelineSemaphore);
#undef PSO_FEATURES
      Sha1Hash hash = Sha1Hash::compute(chunks.size(), chunks.data());
      std::memcpy(result.features.data(), hash.digest(), result.features.size());
      return result;
    }
    Sha1Digest digest(const std::string& data) {
      Sha1Hash hash = Sha1Hash::compute(data.data(), data.size());
      Sha1Digest result;
      std::memcpy(result.data(), hash.digest(), result.size());
      return result;
    }
    std::string digestKey(const Sha1Digest& d) {
      return std::string(reinterpret_cast<const char*>(d.data()), d.size());
    }
    bool nullDigest(const Sha1Digest& d) {
      for (auto c : d) if (c) return false;
      return true;
    }
  }

  class Mew4gPsoCapture {
  public:
    explicit Mew4gPsoCapture(const DxvkDevice* device)
    : m_device(psoDevice(device)), m_file(g_psoCapturePath, std::ios::binary | std::ios::app) {
      if (!m_file)
        Logger::err(str::format("PSO capture: cannot open ", g_psoCapturePath));
    }

    void graphics(const DxvkGraphicsPipelineShaders& shaders,
        const DxvkGraphicsPipelineStateInfo& state, const DxvkRenderPassFormat& format) {
      std::lock_guard<dxvk::mutex> lock(m_mutex);
      PsoGraphics entry = { };
      entry.state = state;
      entry.format = format;
      const Rc<DxvkShader> list[] = { shaders.vs, shaders.tcs, shaders.tes, shaders.gs, shaders.fs };
      for (size_t i = 0; i < 5; i++)
        if (list[i] != nullptr && !writeShader(list[i], entry.shaders[i])) return;
      writePipeline(2, &entry, sizeof(entry));
    }

    void compute(const DxvkComputePipelineShaders& shaders, const DxvkComputePipelineStateInfo& state) {
      std::lock_guard<dxvk::mutex> lock(m_mutex);
      PsoCompute entry = { };
      entry.state = state;
      if (shaders.cs != nullptr && writeShader(shaders.cs, entry.shader))
        writePipeline(3, &entry, sizeof(entry));
    }

  private:
    void writePipeline(uint32_t type, const void* data, size_t size) {
      Sha1Hash hash = Sha1Hash::compute(data, size);
      std::string key(reinterpret_cast<const char*>(&type), sizeof(type));
      key.append(reinterpret_cast<const char*>(hash.digest()), hash.digestLength());
      if (m_pipelines.insert(key).second)
        write(type, data, size);
    }
    bool writeShader(const Rc<DxvkShader>& shader, Sha1Digest& id) {
      if (!shader->getShaderKey().type()) return false;
      std::string data = shader->captureData();
      if (data.size() > PsoMaxRecord) return false;
      id = digest(data);
      if (m_shaders.insert(digestKey(id)).second)
        return write(1, data.data(), data.size());
      return bool(m_file);
    }
    bool write(uint32_t type, const void* data, size_t size) {
      if (!m_file) return false;
      PsoHeader h = { };
      h.magic = PsoMagic; h.version = PsoVersion; h.type = type; h.size = uint32_t(size);
      h.device = m_device;
      Sha1Hash hash = Sha1Hash::compute(data, size);
      std::memcpy(h.checksum.data(), hash.digest(), h.checksum.size());
      std::lock_guard<dxvk::mutex> fileLock(g_psoFileMutex);
      m_file.write(reinterpret_cast<const char*>(&h), sizeof(h));
      m_file.write(reinterpret_cast<const char*>(data), size);
      m_file.flush();
      if (!m_file) Logger::err("PSO capture: write failed");
      return bool(m_file);
    }
    PsoDevice m_device;
    std::ofstream m_file;
    dxvk::mutex m_mutex;
    std::unordered_set<std::string> m_shaders;
    std::unordered_set<std::string> m_pipelines;
  };

  namespace {

    const char* method_name(DxvkShaderCompileMethod method) {
      switch (method) {
        case DxvkShaderCompileMethod::Dyasync: return "dyasync";
        case DxvkShaderCompileMethod::Async:   return "async";
        case DxvkShaderCompileMethod::None:    return "none";
      }

      return "none";
    }

    DxvkShaderCompileMethod method_from_name(
      const std::string&            name,
            DxvkShaderCompileMethod fallback) {
      if (name == "none")
        return DxvkShaderCompileMethod::None;

      if (name == "dyasync")
        return DxvkShaderCompileMethod::Dyasync;

      if (name == "async")
        return DxvkShaderCompileMethod::Async;

      return fallback;
    }

    // The environment variable wins over the configuration file. A name
    // neither of them recognizes falls through to the next source rather
    // than silently disabling background compilation.
    DxvkShaderCompileMethod resolve_compile_method(const DxvkDevice* device) {
      return method_from_name(
        env::getEnvVar("DXVK_SHADER_COMPILATION_METHOD"),
        method_from_name(
          device->config().shaderCompilationMethod,
          DxvkShaderCompileMethod::Dyasync));
    }

    bool is_state_cache_enabled(const DxvkDevice* device) {
      return env::getEnvVar("DXVK_STATE_CACHE") != "0"
          && device->config().enableStateCache;
    }

  }


  DxvkPipelineManager::DxvkPipelineManager(
          DxvkDevice*         device,
          DxvkRenderPassPool* passManager)
    : m_device       (device)
    , m_passManager  (passManager)
    , m_cache        (new DxvkPipelineCache(device->vkd()))
    , m_stateCache   (is_state_cache_enabled(device)
          ? new DxvkStateCache(device, this, passManager)
          : nullptr)
    , m_compileMethod(resolve_compile_method(device))
    , m_dyasync      (m_compileMethod == DxvkShaderCompileMethod::Dyasync
          ? new DxvkPipelineCompiler(device)
          : nullptr)
    , m_async        (m_compileMethod == DxvkShaderCompileMethod::Async
          ? new DxvkAsyncCompiler(device)
          : nullptr) {
    Logger::info(str::format(
      "DXVK: Shader compilation method: ", method_name(m_compileMethod)));
  }


  DxvkPipelineManager::~DxvkPipelineManager() = default;

  Rc<DxvkShader> DxvkPipelineManager::resolveShader(const Rc<DxvkShader>& shader) const {
    if (shader == nullptr) return nullptr;
    auto it = m_shaderAliases.find(shader.ptr());
    return it == m_shaderAliases.end() ? shader : it->second.second;
  }

  void DxvkPipelineManager::captureGraphics(const DxvkGraphicsPipelineShaders& shaders,
      const DxvkGraphicsPipelineStateInfo& state, const DxvkRenderPassFormat& format) {
    if (m_psoCapture) m_psoCapture->graphics(shaders, state, format);
  }

  void DxvkPipelineManager::captureCompute(const DxvkComputePipelineShaders& shaders,
      const DxvkComputePipelineStateInfo& state) {
    if (m_psoCapture) m_psoCapture->compute(shaders, state);
  }

  void DxvkPipelineManager::warmEmbeddedPipelines() {
    if (!g_psoCapturePath.empty()) {
      m_psoCapture.reset(new Mew4gPsoCapture(m_device));
      Logger::info(str::format("PSO capture: recording to ", g_psoCapturePath));
      // Capture the current playthrough rather than pre-populating it from a bake.
      return;
    }
    if (!g_psoData || !g_psoSize) return;

    struct Record { uint32_t type; const unsigned char* data; size_t size; Sha1Digest hash; };
    std::vector<Record> records;
    PsoDevice current = psoDevice(m_device);
    size_t offset = 0, skipped = 0;
    while (offset < g_psoSize) {
      if (g_psoSize - offset < sizeof(PsoHeader)) {
        Logger::warn("PSO warmup: truncated record header"); return;
      }
      PsoHeader h;
      std::memcpy(&h, g_psoData + offset, sizeof(h));
      offset += sizeof(h);
      if (h.magic != PsoMagic || h.version != PsoVersion || h.size > PsoMaxRecord
       || h.size > g_psoSize - offset) {
        Logger::warn("PSO warmup: incompatible or truncated capture"); return;
      }
      Sha1Hash actual = Sha1Hash::compute(g_psoData + offset, h.size);
      if (std::memcmp(h.checksum.data(), actual.digest(), h.checksum.size())) {
        Logger::warn("PSO warmup: corrupt capture record"); return;
      }
      if (!std::memcmp(&h.device, &current, sizeof(current)))
        records.push_back({ h.type, g_psoData + offset, h.size, h.checksum });
      else
        skipped++;
      offset += h.size;
    }
    if (records.empty()) {
      Logger::warn("PSO warmup: no records match this GPU and driver"); return;
    }
    std::unordered_map<std::string, Rc<DxvkShader>> shaders;
    for (const auto& record : records) {
      if (record.type != 1) continue;
      std::string data(reinterpret_cast<const char*>(record.data), record.size);
      Rc<DxvkShader> shader = DxvkShader::fromCaptureData(data);
      if (shader == nullptr) { skipped++; continue; }
      auto inserted = shaders.emplace(digestKey(record.hash), shader);
      if (inserted.second)
        m_warmShaders.emplace(shader->getShaderKey(), shader);
    }
    auto findShader = [&](const Sha1Digest& id) -> Rc<DxvkShader> {
      auto it = shaders.find(digestKey(id));
      return it == shaders.end() ? nullptr : it->second;
    };
    size_t compiled = 0;
    for (const auto& record : records) {
      try {
        if (record.type == 2 && record.size == sizeof(PsoGraphics)) {
          PsoGraphics e;
          std::memcpy(&e, record.data, sizeof(e));
          DxvkGraphicsPipelineShaders s;
          s.vs = findShader(e.shaders[0]); s.tcs = findShader(e.shaders[1]);
          s.tes = findShader(e.shaders[2]); s.gs = findShader(e.shaders[3]); s.fs = findShader(e.shaders[4]);
          if (s.vs == nullptr || (!nullDigest(e.shaders[1]) && s.tcs == nullptr)
           || (!nullDigest(e.shaders[2]) && s.tes == nullptr)
           || (!nullDigest(e.shaders[3]) && s.gs == nullptr)
           || (!nullDigest(e.shaders[4]) && s.fs == nullptr) || !s.validate()
           || !m_passManager->validateRenderPassFormat(e.format)) { skipped++; continue; }
          auto rp = m_passManager->getRenderPass(e.format);
          if (createGraphicsPipeline(s)->compilePipeline(e.state, rp)) compiled++;
          else skipped++;
        } else if (record.type == 3 && record.size == sizeof(PsoCompute)) {
          PsoCompute e;
          std::memcpy(&e, record.data, sizeof(e));
          DxvkComputePipelineShaders s;
          s.cs = findShader(e.shader);
          if (s.cs == nullptr || s.cs->info().stage != VK_SHADER_STAGE_COMPUTE_BIT) { skipped++; continue; }
          if (createComputePipeline(s)->compilePipeline(e.state)) compiled++;
          else skipped++;
        } else if (record.type != 1) {
          skipped++;
        }
      } catch (const DxvkError& e) {
        Logger::warn(str::format("PSO warmup: pipeline skipped: ", e.message()));
        skipped++;
      } catch (const std::exception& e) {
        Logger::warn(str::format("PSO warmup: pipeline skipped: ", e.what()));
        skipped++;
      }
    }
    Logger::info(str::format("PSO warmup: compiled ", compiled, " entries; skipped ", skipped));
  }


  DxvkComputePipeline* DxvkPipelineManager::createComputePipeline(
          const DxvkComputePipelineShaders& shaders) {
    return shaders.cs == nullptr
      ? nullptr
      : findOrCreateComputePipeline(shaders);
  }


  DxvkComputePipeline* DxvkPipelineManager::findOrCreateComputePipeline(
          const DxvkComputePipelineShaders& shaders) {
    std::lock_guard<dxvk::mutex> lock(m_mutex);

    DxvkComputePipelineShaders canonical = shaders;
    canonical.cs = resolveShader(canonical.cs);
    return &m_computePipelines.try_emplace(canonical, this, canonical).first->second;
  }


  DxvkGraphicsPipeline* DxvkPipelineManager::createGraphicsPipeline(
          const DxvkGraphicsPipelineShaders& shaders) {
    return shaders.vs == nullptr
      ? nullptr
      : findOrCreateGraphicsPipeline(shaders);
  }


  DxvkGraphicsPipeline* DxvkPipelineManager::findOrCreateGraphicsPipeline(
          const DxvkGraphicsPipelineShaders& shaders) {
    std::lock_guard<dxvk::mutex> lock(m_mutex);

    DxvkGraphicsPipelineShaders canonical = shaders;
    canonical.vs = resolveShader(canonical.vs);
    canonical.tcs = resolveShader(canonical.tcs);
    canonical.tes = resolveShader(canonical.tes);
    canonical.gs = resolveShader(canonical.gs);
    canonical.fs = resolveShader(canonical.fs);
    return &m_graphicsPipelines.try_emplace(canonical, this, canonical).first->second;
  }


  void DxvkPipelineManager::registerShader(
          const Rc<DxvkShader>& shader) {
    Rc<DxvkShader> canonical = shader;
    {
      std::lock_guard<dxvk::mutex> lock(m_mutex);
      auto range = m_warmShaders.equal_range(shader->getShaderKey());
      if (range.first != range.second) {
        std::string data = shader->captureData();
        for (auto it = range.first; it != range.second; ++it) {
          if (data == it->second->captureData()) {
            canonical = it->second;
            m_shaderAliases[shader.ptr()] = { shader, canonical };
            break;
          }
        }
      }
    }
    if (m_stateCache != nullptr)
      m_stateCache->registerShader(canonical);
  }


  DxvkPipelineCount DxvkPipelineManager::getPipelineCount() const {
    DxvkPipelineCount result;
      result.numGraphicsPipelines = m_numGraphicsPipelines.load();
      result.numComputePipelines  = m_numComputePipelines.load();
      return result;
  }


  bool DxvkPipelineManager::isCompilingShaders() const {
    return m_stateCache != nullptr
        && m_stateCache->isCompilingShaders();
  }


  void DxvkPipelineManager::stopWorkerThreads() const {
    switch (m_stateCache != nullptr) {
      case true:  m_stateCache->stopWorkerThreads(); break;
      case false: break;
    }
  }

}
