#include "dxvk_shader.h"
#include "dxvk_device.h"
#include "dxvk_device_info.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <sstream>

namespace dxvk {
  
  DxvkShaderModule::DxvkShaderModule()
  : m_vkd(nullptr), m_stage() {

  }


  DxvkShaderModule::DxvkShaderModule(DxvkShaderModule&& other)
  : m_vkd(std::move(other.m_vkd)) {
    this->m_stage = other.m_stage;
    other.m_stage = VkPipelineShaderStageCreateInfo();
  }


  DxvkShaderModule::DxvkShaderModule(
    const Rc<vk::DeviceFn>&     vkd,
    const Rc<DxvkShader>&       shader,
    const SpirvCodeBuffer&      code)
  : m_vkd(vkd), m_stage() {
    m_stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    m_stage.pNext = nullptr;
    m_stage.flags = 0;
    m_stage.stage = shader->info().stage;
    m_stage.module = VK_NULL_HANDLE;
    m_stage.pName = "main";
    m_stage.pSpecializationInfo = nullptr;

    VkShaderModuleCreateInfo info;
    info.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.pNext    = nullptr;
    info.flags    = 0;
    info.codeSize = code.size();
    info.pCode    = code.data();
    
    if (m_vkd->vkCreateShaderModule(m_vkd->device(), &info, nullptr, &m_stage.module) != VK_SUCCESS)
      throw DxvkError("DxvkComputePipeline::DxvkComputePipeline: Failed to create shader module");
  }
  
  
  DxvkShaderModule::~DxvkShaderModule() {
    if (m_vkd != nullptr) {
      m_vkd->vkDestroyShaderModule(
        m_vkd->device(), m_stage.module, nullptr);
    }
  }
  
  
  DxvkShaderModule& DxvkShaderModule::operator = (DxvkShaderModule&& other) {
    this->m_vkd   = std::move(other.m_vkd);
    this->m_stage = other.m_stage;
    other.m_stage = VkPipelineShaderStageCreateInfo();
    return *this;
  }


  DxvkShader::DxvkShader(
    const DxvkShaderCreateInfo&   info,
          SpirvCodeBuffer&&       spirv)
  : m_info(info), m_code(spirv) {
    m_info.resourceSlots = nullptr;
    m_info.uniformData = nullptr;

    // Copy resource binding slot infos
    if (info.resourceSlotCount) {
      m_slots.resize(info.resourceSlotCount);
      for (uint32_t i = 0; i < info.resourceSlotCount; i++)
        m_slots[i] = info.resourceSlots[i];
      m_info.resourceSlots = m_slots.data();
    }

    // Copy uniform buffer data
    if (info.uniformSize) {
      m_uniformData.resize(info.uniformSize);
      std::memcpy(m_uniformData.data(), info.uniformData, info.uniformSize);
      m_info.uniformData = m_uniformData.data();
    }

    // Run an analysis pass over the SPIR-V code to gather some
    // info that we may need during pipeline compilation.
    SpirvCodeBuffer code = std::move(spirv);
    uint32_t o1VarId = 0;
    
    for (auto ins : code) {
      if (ins.opCode() == spv::OpDecorate) {
        if (ins.arg(2) == spv::DecorationBinding
         || ins.arg(2) == spv::DecorationSpecId)
          m_idOffsets.push_back(ins.offset() + 3);
        
        if (ins.arg(2) == spv::DecorationLocation && ins.arg(3) == 1) {
          m_o1LocOffset = ins.offset() + 3;
          o1VarId = ins.arg(1);
        }
        
        if (ins.arg(2) == spv::DecorationIndex && ins.arg(1) == o1VarId)
          m_o1IdxOffset = ins.offset() + 3;
      }

      if (ins.opCode() == spv::OpExecutionMode) {
        if (ins.arg(2) == spv::ExecutionModeStencilRefReplacingEXT)
          m_flags.set(DxvkShaderFlag::ExportsStencilRef);

        if (ins.arg(2) == spv::ExecutionModeXfb)
          m_flags.set(DxvkShaderFlag::HasTransformFeedback);
      }

      if (ins.opCode() == spv::OpCapability) {
        if (ins.arg(1) == spv::CapabilitySampleRateShading)
          m_flags.set(DxvkShaderFlag::HasSampleRateShading);

        if (ins.arg(1) == spv::CapabilityShaderViewportIndexLayerEXT)
          m_flags.set(DxvkShaderFlag::ExportsViewportIndexLayerFromVertexStage);
      }

      // Ignore the actual shader code, there's nothing interesting for us in there.
      if (ins.opCode() == spv::OpFunction)
        break;
    }
  }


  namespace {
    struct CapturedShaderHeader {
      uint32_t version, keyType;
      Sha1Digest keyHash;
      uint32_t stage, slotCount, inputMask, outputMask;
      uint32_t pushOffset, pushSize, uniformSize;
      int32_t xfbStream;
      uint32_t xfbStrides[MaxNumXfbBuffers];
      uint32_t codeWords, codeCompressedWords;
    };
  }

  std::string DxvkShader::captureData() const {
    CapturedShaderHeader h = { };
    h.version = 2;
    h.keyType = m_key.type();
    std::memcpy(h.keyHash.data(), m_key.sha1().digest(), h.keyHash.size());
    h.stage = m_info.stage;
    h.slotCount = m_info.resourceSlotCount;
    h.inputMask = m_info.inputMask;
    h.outputMask = m_info.outputMask;
    h.pushOffset = m_info.pushConstOffset;
    h.pushSize = m_info.pushConstSize;
    h.uniformSize = m_info.uniformSize;
    h.xfbStream = m_info.xfbRasterizedStream;
    std::memcpy(h.xfbStrides, m_info.xfbStrides, sizeof(h.xfbStrides));
    h.codeWords = uint32_t(m_code.originalDwords());
    h.codeCompressedWords = uint32_t(m_code.compressedDwords());
    std::string data(reinterpret_cast<const char*>(&h), sizeof(h));
    if (!m_slots.empty())
      data.append(reinterpret_cast<const char*>(m_slots.data()), m_slots.size() * sizeof(m_slots[0]));
    if (!m_uniformData.empty())
      data.append(m_uniformData.data(), m_uniformData.size());
    data.append(reinterpret_cast<const char*>(m_code.compressedData()),
                m_code.compressedDwords() * sizeof(uint32_t));
    return data;
  }

  namespace {
    bool psoCapabilitySupported(const DxvkDevice* device, uint32_t stage, uint32_t cap) {
      if (device == nullptr)
        return true;

      const auto& f = device->features();
      const auto& e = device->extensions();

      switch (cap) {
        case spv::CapabilityShader:
        case spv::CapabilityMatrix:
        case spv::CapabilityAddresses:
        case spv::CapabilityLinkage:
        case spv::CapabilityImageQuery:
        case spv::CapabilityDerivativeControl:
        case spv::CapabilityInterpolationFunction:
        case spv::CapabilityImage1D:
        case spv::CapabilitySampled1D:
        case spv::CapabilityImageBuffer:
        case spv::CapabilitySampledBuffer:
        case spv::CapabilityImageMSArray:
          return true;
        case spv::CapabilityGeometry:
          return f.core.features.geometryShader;
        case spv::CapabilityTessellation:
          return f.core.features.tessellationShader;
        case spv::CapabilityTransformFeedback:
        case spv::CapabilityGeometryStreams:
          return f.extTransformFeedback.transformFeedback;
        case spv::CapabilityDemoteToHelperInvocationEXT:
          return f.extShaderDemoteToHelperInvocation.shaderDemoteToHelperInvocation;
        case spv::CapabilityDrawParameters:
          return f.shaderDrawParameters.shaderDrawParameters;
        case spv::CapabilityFloat64:
          return f.core.features.shaderFloat64;
        case spv::CapabilityInt64:
          return f.core.features.shaderInt64;
        case spv::CapabilityInt16:
          return f.core.features.shaderInt16;
        case spv::CapabilityFloat16:
        case spv::CapabilityInt8:
          return false;
        case spv::CapabilitySampleRateShading:
          return f.core.features.sampleRateShading;
        case spv::CapabilityImageCubeArray:
        case spv::CapabilitySampledCubeArray:
          return f.core.features.imageCubeArray;
        case spv::CapabilityStorageImageExtendedFormats:
          return f.core.features.shaderStorageImageExtendedFormats;
        case spv::CapabilityStorageImageReadWithoutFormat:
          return f.core.features.shaderStorageImageReadWithoutFormat;
        case spv::CapabilityStorageImageWriteWithoutFormat:
          return f.core.features.shaderStorageImageWriteWithoutFormat;
        case spv::CapabilityStorageImageMultisample:
          return f.core.features.shaderStorageImageMultisample;
        case spv::CapabilityImageGatherExtended:
          return f.core.features.shaderImageGatherExtended;
        case spv::CapabilityClipDistance:
          return f.core.features.shaderClipDistance;
        case spv::CapabilityCullDistance:
          return f.core.features.shaderCullDistance;
        case spv::CapabilityMultiViewport:
          return f.core.features.multiViewport;
        case spv::CapabilityPhysicalStorageBufferAddressesEXT:
          return f.khrBufferDeviceAddress.bufferDeviceAddress;
        case spv::CapabilityStencilExportEXT:
          return e.extShaderStencilExport;
        case spv::CapabilityShaderViewportIndexLayerEXT:
          return e.extShaderViewportIndexLayer;
        case spv::CapabilityGroupNonUniform:
        case spv::CapabilityGroupNonUniformVote:
        case spv::CapabilityGroupNonUniformArithmetic:
        case spv::CapabilityGroupNonUniformBallot:
        case spv::CapabilityGroupNonUniformShuffle:
        case spv::CapabilityGroupNonUniformShuffleRelative:
        case spv::CapabilityGroupNonUniformClustered:
        case spv::CapabilityGroupNonUniformQuad: {
          const auto& subgroup = device->adapter()->devicePropertiesExt().coreSubgroup;
          return (subgroup.supportedStages & stage)
              && (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT);
        }
        case spv::CapabilitySignedZeroInfNanPreserve: {
          if (!e.khrShaderFloatControls)
            return false;
          const auto& fc = device->adapter()->devicePropertiesExt().khrShaderFloatControls;
          return fc.shaderSignedZeroInfNanPreserveFloat32 || fc.shaderSignedZeroInfNanPreserveFloat64;
        }
        case spv::CapabilityDenormPreserve: {
          if (!e.khrShaderFloatControls)
            return false;
          const auto& fc = device->adapter()->devicePropertiesExt().khrShaderFloatControls;
          return fc.shaderDenormPreserveFloat32 || fc.shaderDenormPreserveFloat64;
        }
        case spv::CapabilityDenormFlushToZero: {
          if (!e.khrShaderFloatControls)
            return false;
          const auto& fc = device->adapter()->devicePropertiesExt().khrShaderFloatControls;
          return fc.shaderDenormFlushToZeroFloat32 || fc.shaderDenormFlushToZeroFloat64;
        }
        default:
          return true;
      }
    }
  }

  Rc<DxvkShader> DxvkShader::fromCaptureData(
    const std::string&  data,
    const DxvkDevice*   device) {
    if (data.size() < sizeof(CapturedShaderHeader))
      return nullptr;
    CapturedShaderHeader h;
    std::memcpy(&h, data.data(), sizeof(h));
    const uint32_t validStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT
      | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT
      | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    if (h.version != 2 || !h.stage || (h.stage & (h.stage - 1)) || !(h.stage & validStages)
     || !h.keyType || (h.keyType & (h.keyType - 1)) || !(h.keyType & validStages)
     || h.slotCount > MaxNumResourceSlots || h.uniformSize > 1024 * 1024
     || h.codeWords < 5 || h.codeWords > 2 * 1024 * 1024
     || h.codeCompressedWords < 1 || h.codeCompressedWords > h.codeWords * 2 + 64)
      return nullptr;
    if (device != nullptr) {
      const auto& features = device->features();
      if ((h.stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT
        || h.stage == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT)
       && !features.core.features.tessellationShader)
        return nullptr;
      if (h.stage == VK_SHADER_STAGE_GEOMETRY_BIT
       && !features.core.features.geometryShader)
        return nullptr;
      // xfbRasterizedStream is 0 for shaders without stream output, so it
      // cannot show whether a shader needs transform feedback. Nonzero
      // strides and the Xfb execution mode below can.
      bool usesXfb = false;
      for (uint32_t i = 0; i < MaxNumXfbBuffers && !usesXfb; i++)
        usesXfb = h.xfbStrides[i] != 0;
      if (usesXfb && !features.extTransformFeedback.transformFeedback)
        return nullptr;
    }
    size_t slotBytes = size_t(h.slotCount) * sizeof(DxvkResourceSlot);
    size_t codeBytes = size_t(h.codeCompressedWords) * 4;
    if (slotBytes > data.size() - sizeof(h) || h.uniformSize > data.size() - sizeof(h) - slotBytes)
      return nullptr;
    size_t expected = sizeof(h) + slotBytes + h.uniformSize + codeBytes;
    if (data.size() != expected)
      return nullptr;
    std::vector<DxvkResourceSlot> slots(h.slotCount);
    if (slotBytes)
      std::memcpy(slots.data(), data.data() + sizeof(h), slotBytes);
    std::vector<uint32_t> compressed(h.codeCompressedWords);
    std::memcpy(compressed.data(), data.data() + sizeof(h) + slotBytes + h.uniformSize, codeBytes);
    std::vector<uint32_t> words;
    if (!SpirvCompressedBuffer::decompressChecked(compressed.data(), compressed.size(), h.codeWords, words))
      return nullptr;
    if (words[0] != spv::MagicNumber)
      return nullptr;
    for (size_t i = 5; i < words.size();) {
      uint32_t count = words[i] >> spv::WordCountShift;
      if (!count || count > words.size() - i)
        return nullptr;
      uint32_t opcode = words[i] & spv::OpCodeMask;
      if (opcode == spv::OpCapability && count == 2
       && !psoCapabilitySupported(device, h.stage, words[i + 1]))
        return nullptr;
      if (opcode == spv::OpExecutionMode && count == 3
       && words[i + 2] == spv::ExecutionModeXfb && device != nullptr
       && !device->features().extTransformFeedback.transformFeedback)
        return nullptr;
      i += count;
    }
    DxvkShaderCreateInfo info = { };
    info.stage = VkShaderStageFlagBits(h.stage);
    info.resourceSlotCount = h.slotCount;
    info.resourceSlots = slots.data();
    info.inputMask = h.inputMask;
    info.outputMask = h.outputMask;
    info.pushConstOffset = h.pushOffset;
    info.pushConstSize = h.pushSize;
    info.uniformSize = h.uniformSize;
    info.uniformData = data.data() + sizeof(h) + slotBytes;
    info.xfbRasterizedStream = h.xfbStream;
    std::memcpy(info.xfbStrides, h.xfbStrides, sizeof(info.xfbStrides));
    SpirvCodeBuffer code(h.codeWords, words.data());
    Rc<DxvkShader> shader = new DxvkShader(info, std::move(code));
    shader->setShaderKey(DxvkShaderKey(VkShaderStageFlagBits(h.keyType), Sha1Hash(h.keyHash)));
    return shader;
  }


  DxvkShader::~DxvkShader() {
    
  }
  
  
  void DxvkShader::defineResourceSlots(
          DxvkDescriptorSlotMapping& mapping) const {
    for (const auto& slot : m_slots)
      mapping.defineSlot(m_info.stage, slot);
    
    if (m_info.pushConstSize) {
      mapping.definePushConstRange(m_info.stage,
        m_info.pushConstOffset,
        m_info.pushConstSize);
    }
  }
  
  
  DxvkShaderModule DxvkShader::createShaderModule(
    const Rc<vk::DeviceFn>&          vkd,
    const DxvkDescriptorSlotMapping& mapping,
    const DxvkShaderModuleCreateInfo& info) {
    SpirvCodeBuffer spirvCode = m_code.decompress();
    uint32_t* code = spirvCode.data();
    
    // Remap resource binding IDs
    for (uint32_t ofs : m_idOffsets) {
      if (code[ofs] < MaxNumResourceSlots)
        code[ofs] = mapping.getBindingId(code[ofs]);
    }

    // For dual-source blending we need to re-map
    // location 1, index 0 to location 0, index 1
    if (info.fsDualSrcBlend && m_o1IdxOffset && m_o1LocOffset)
      std::swap(code[m_o1IdxOffset], code[m_o1LocOffset]);
    
    // Replace undefined input variables with zero
    for (uint32_t u : bit::BitMask(info.undefinedInputs))
      eliminateInput(spirvCode, u);

    return DxvkShaderModule(vkd, this, spirvCode);
  }
  
  
  void DxvkShader::dump(std::ostream& outputStream) const {
    m_code.decompress().store(outputStream);
  }


  void DxvkShader::eliminateInput(SpirvCodeBuffer& code, uint32_t location) {
    struct SpirvTypeInfo {
      spv::Op           op            = spv::OpNop;
      uint32_t          baseTypeId    = 0;
      uint32_t          compositeSize = 0;
      spv::StorageClass storageClass  = spv::StorageClassMax;
    };

    std::unordered_map<uint32_t, SpirvTypeInfo> types;
    std::unordered_map<uint32_t, uint32_t>      constants;
    std::unordered_set<uint32_t>                candidates;

    // Find the input variable in question
    size_t   inputVarOffset = 0;
    uint32_t inputVarTypeId = 0;
    uint32_t inputVarId     = 0;

    for (auto ins : code) {
      if (ins.opCode() == spv::OpDecorate) {
        if (ins.arg(2) == spv::DecorationLocation
         && ins.arg(3) == location)
          candidates.insert(ins.arg(1));
      }

      if (ins.opCode() == spv::OpConstant)
        constants.insert({ ins.arg(2), ins.arg(3) });

      if (ins.opCode() == spv::OpTypeFloat || ins.opCode() == spv::OpTypeInt)
        types.insert({ ins.arg(1), { ins.opCode(), 0, ins.arg(2), spv::StorageClassMax }});

      if (ins.opCode() == spv::OpTypeVector)
        types.insert({ ins.arg(1), { ins.opCode(), ins.arg(2), ins.arg(3), spv::StorageClassMax }});

      if (ins.opCode() == spv::OpTypeArray) {
        auto constant = constants.find(ins.arg(3));
        if (constant == constants.end())
          continue;
        types.insert({ ins.arg(1), { ins.opCode(), ins.arg(2), constant->second, spv::StorageClassMax }});
      }

      if (ins.opCode() == spv::OpTypePointer)
        types.insert({ ins.arg(1), { ins.opCode(), ins.arg(3), 0, spv::StorageClass(ins.arg(2)) }});

      if (ins.opCode() == spv::OpVariable && spv::StorageClass(ins.arg(3)) == spv::StorageClassInput) {
        if (candidates.find(ins.arg(2)) != candidates.end()) {
          inputVarOffset = ins.offset();
          inputVarTypeId = ins.arg(1);
          inputVarId     = ins.arg(2);
          break;
        }
      }

      if (ins.opCode() == spv::OpFunction)
        break;
    }

    if (!inputVarId)
      return;

    // Declare private pointer types
    auto pointerType = types.find(inputVarTypeId);
    if (pointerType == types.end())
      return;

    code.beginInsertion(inputVarOffset);
    std::vector<std::pair<uint32_t, SpirvTypeInfo>> privateTypes;

    for (auto p  = types.find(pointerType->second.baseTypeId);
              p != types.end();
              p  = types.find(p->second.baseTypeId)) {
      std::pair<uint32_t, SpirvTypeInfo> info = *p;
      info.first = 0;
      info.second.baseTypeId = p->first;
      info.second.storageClass = spv::StorageClassPrivate;

      for (auto t : types) {
        if (t.second.op           == info.second.op
         && t.second.baseTypeId   == info.second.baseTypeId
         && t.second.storageClass == info.second.storageClass)
          info.first = t.first;
      }

      if (!info.first) {
        info.first = code.allocId();

        code.putIns(spv::OpTypePointer, 4);
        code.putWord(info.first);
        code.putWord(info.second.storageClass);
        code.putWord(info.second.baseTypeId);
      }

      privateTypes.push_back(info);
    }

    // Define zero constants
    uint32_t constantId = 0;

    for (auto i = privateTypes.rbegin(); i != privateTypes.rend(); i++) {
      if (constantId) {
        uint32_t compositeSize = i->second.compositeSize;
        uint32_t compositeId   = code.allocId();

        code.putIns(spv::OpConstantComposite, 3 + compositeSize);
        code.putWord(i->second.baseTypeId);
        code.putWord(compositeId);

        for (uint32_t i = 0; i < compositeSize; i++)
          code.putWord(constantId);

        constantId = compositeId;
      } else {
        constantId = code.allocId();

        code.putIns(spv::OpConstant, 4);
        code.putWord(i->second.baseTypeId);
        code.putWord(constantId);
        code.putWord(0);
      }
    }

    // Erase and re-declare variable
    code.erase(4);

    code.putIns(spv::OpVariable, 5);
    code.putWord(privateTypes[0].first);
    code.putWord(inputVarId);
    code.putWord(spv::StorageClassPrivate);
    code.putWord(constantId);

    code.endInsertion();

    // Remove variable from interface list
    for (auto ins : code) {
      if (ins.opCode() == spv::OpEntryPoint) {
        uint32_t argIdx = 2 + code.strLen(ins.chr(2));

        while (argIdx < ins.length()) {
          if (ins.arg(argIdx) == inputVarId) {
            ins.setArg(0, spv::OpEntryPoint | ((ins.length() - 1) << spv::WordCountShift));

            code.beginInsertion(ins.offset() + argIdx);
            code.erase(1);
            code.endInsertion();
            break;
          }

          argIdx += 1;
        }
      }
    }

    // Remove location and other declarations
    for (auto iter = code.begin(); iter != code.end(); ) {
      auto ins = *(iter++);

      if (ins.opCode() == spv::OpDecorate && ins.arg(1) == inputVarId) {
        uint32_t numWords;

        switch (ins.arg(2)) {
          case spv::DecorationLocation:
          case spv::DecorationFlat:
          case spv::DecorationNoPerspective:
          case spv::DecorationCentroid:
          case spv::DecorationPatch:
          case spv::DecorationSample:
            numWords = ins.length();
            break;

          default:
            numWords = 0;
        }

        if (numWords) {
          code.beginInsertion(ins.offset());
          code.erase(numWords);

          iter = SpirvInstructionIterator(code.data(), code.endInsertion(), code.dwords());
        }
      }

      if (ins.opCode() == spv::OpFunction)
        break;
    }

    // Fix up pointer types used in access chain instructions
    std::unordered_map<uint32_t, uint32_t> accessChainIds;

    for (auto ins : code) {
      if (ins.opCode() == spv::OpAccessChain
       || ins.opCode() == spv::OpInBoundsAccessChain) {
        uint32_t depth = ins.length() - 4;

        if (ins.arg(3) == inputVarId) {
          // Access chains accessing the variable directly
          ins.setArg(1, privateTypes.at(depth).first);
          accessChainIds.insert({ ins.arg(2), depth });
        } else {
          // Access chains derived from the variable
          auto entry = accessChainIds.find(ins.arg(2));
          if (entry != accessChainIds.end()) {
            depth += entry->second;
            ins.setArg(1, privateTypes.at(depth).first);
            accessChainIds.insert({ ins.arg(2), depth });
          }
        }
      }
    }
  }
  
}
