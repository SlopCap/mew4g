#pragma once

#include <vector>

#include "spirv_code_buffer.h"

namespace dxvk {

  /**
   * \brief Compressed SPIR-V code buffer
   *
   * Implements a fast in-memory compression
   * to keep memory footprint low.
   */
  class SpirvCompressedBuffer {

  public:

    SpirvCompressedBuffer();

    SpirvCompressedBuffer(SpirvCodeBuffer& code);
    
    ~SpirvCompressedBuffer();
    
    SpirvCodeBuffer decompress() const;

    size_t originalDwords() const { return m_size; }
    size_t compressedDwords() const { return m_code.size(); }
    const uint32_t* compressedData() const { return m_code.data(); }

    // Bounds-checked decode for data loaded from disk or an embedded capture.
    static bool decompressChecked(
      const uint32_t*       data,
            size_t          size,
            size_t          numDwords,
            std::vector<uint32_t>& result);

  private:

    size_t                m_size;
    std::vector<uint32_t> m_code;

    void encodeDword(uint32_t dw);

    uint32_t decodeDword(size_t& offset) const;

  };

}