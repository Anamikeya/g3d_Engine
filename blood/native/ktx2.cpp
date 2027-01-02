// KTX2 textures, which phones keep compressed in memory. Results wait here
// until the Blood side has made room for them and calls g3dn_ktx2_take.
#include "encoder/basisu_comp.h"
#include "transcoder/basisu_transcoder.h"

#include <climits>
#include <cstdlib>
#include <cstring>
#include <vector>

#define API extern "C"

static std::vector<uint8_t> waiting;

API void g3dn_ktx2_take(uint8_t *out, size_t size)
{
    if (size == waiting.size() && size)
        memcpy(out, waiting.data(), size);
    std::vector<uint8_t>().swap(waiting);
}

// `pixels` holds the RGBA levels from the largest down, and `sizes` their
// widths and heights. `fine` is UASTC: 4 times the size of ETC1S, for normal
// maps. Returns the size of the file, or 0 if it cannot be done.
API size_t g3dn_ktx2_encode(const uint8_t *pixels, size_t, const uint32_t *sizes, size_t count, uint32_t srgb, uint32_t fine,
                            uint32_t alpha)
{
    basisu::basisu_encoder_init();
    basisu::job_pool jobs(1); // one thread, so that every machine writes the same file
    basisu::basis_compressor_params p;
    p.m_pJob_pool = &jobs;
    p.m_multithreading = false;
    p.m_status_output = false;
    p.m_check_for_alpha = false;
    p.m_force_alpha = alpha != 0;
    p.m_perceptual = srgb != 0;
    p.m_mip_srgb = srgb != 0;
    p.m_uastc = fine != 0;
    p.m_source_mipmap_images.resize(1);
    for (size_t i = 0; i + 1 < count; i += 2) {
        basisu::image level(pixels, sizes[i], sizes[i + 1], 4);
        pixels += (size_t)4 * sizes[i] * sizes[i + 1];
        if (i)
            p.m_source_mipmap_images[0].push_back(level);
        else
            p.m_source_images.push_back(level);
    }
    if (fine) {
        p.m_pack_uastc_flags = basisu::cPackUASTCLevelDefault;
        p.m_rdo_uastc = true; // a little less exact, and a third smaller
        p.m_rdo_uastc_quality_scalar = 0.5f;
        p.m_rdo_uastc_multithreading = false;
        p.m_ktx2_uastc_supercompression = basist::KTX2_SS_ZSTANDARD;
        p.m_ktx2_zstd_supercompression_level = 18;
    } else {
        p.m_quality_level = srgb ? 160 : 220;
        p.m_compression_level = 2;
    }
    p.m_create_ktx2_file = true;
    p.m_ktx2_srgb_transfer_func = srgb != 0;
    basisu::basis_compressor compressor;
    if (!compressor.init(p) || compressor.process() != basisu::basis_compressor::cECSuccess)
        return 0;
    const basisu::uint8_vec &file = compressor.get_output_ktx2_file();
    waiting.assign(file.data(), file.data() + file.size());
    return waiting.size();
}

// The largest level as RGBA. Returns 0 if the data is damaged, not of the kinds
// that glTF uses, or larger than `limit`.
API uint32_t g3dn_ktx2_decode(const uint8_t *data, size_t size, uint32_t limit, uint32_t *width, uint32_t *height)
{
    basist::basisu_transcoder_init();
    basist::ktx2_transcoder file;
    if (size > INT_MAX || !file.init(data, (uint32_t)size))
        return 0;
    uint32_t w = file.get_width(), h = file.get_height();
    if (!w || !h || w > limit || h > limit || file.get_faces() != 1 || file.get_layers() > 1)
        return 0;
    if (file.is_uastc()) {
        // The library trusts these sizes: a wrong one stops the program, a huge one takes all memory.
        const basist::ktx2_level_index &level = file.get_level_index()[0];
        uint64_t blocks = (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * 16;
        if (level.m_uncompressed_byte_length != blocks ||
            (file.get_header().m_supercompression_scheme == basist::KTX2_SS_NONE && level.m_byte_length != blocks))
            return 0;
    }
    std::vector<uint32_t> pixels((size_t)w * h);
    if (!file.start_transcoding() ||
        !file.transcode_image_level(0, 0, 0, pixels.data(), w * h, basist::transcoder_texture_format::cTFRGBA32))
        return 0;
    *width = w;
    *height = h;
    const uint8_t *bytes = reinterpret_cast<const uint8_t *>(pixels.data());
    waiting.assign(bytes, bytes + 4 * pixels.size());
    return 1;
}
