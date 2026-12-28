#include "ktx2.h"

#include "encoder/basisu_comp.h"
#include "transcoder/basisu_transcoder.h"

#include <climits>
#include <cstdlib>
#include <cstring>

static uint8_t *copy_out(const void *data, size_t size)
{
    uint8_t *out = static_cast<uint8_t *>(malloc(size ? size : 1));
    if (out)
        memcpy(out, data, size);
    return out;
}

uint8_t *g3d_ktx2_encode(const g3d_ktx2_level *levels, int count, g3d_ktx2_options options, size_t *size)
{
    basisu::basisu_encoder_init();
    basisu::job_pool jobs(1); /* one thread, so that every machine writes the same file */
    basisu::basis_compressor_params p;
    p.m_pJob_pool = &jobs;
    p.m_multithreading = false;
    p.m_status_output = false;
    p.m_check_for_alpha = false;
    p.m_force_alpha = options.alpha;
    p.m_perceptual = options.srgb;
    p.m_mip_srgb = options.srgb;
    p.m_uastc = options.fine;
    p.m_source_mipmap_images.resize(1);
    for (int i = 0; i < count; i++) {
        basisu::image level(levels[i].pixels, (uint32_t)levels[i].width, (uint32_t)levels[i].height, 4);
        if (i)
            p.m_source_mipmap_images[0].push_back(level);
        else
            p.m_source_images.push_back(level);
    }
    if (options.fine) {
        p.m_pack_uastc_flags = basisu::cPackUASTCLevelDefault;
        p.m_rdo_uastc = true; /* a little less exact, and a third smaller */
        p.m_rdo_uastc_quality_scalar = 0.5f;
        p.m_rdo_uastc_multithreading = false;
        p.m_ktx2_uastc_supercompression = basist::KTX2_SS_ZSTANDARD;
        p.m_ktx2_zstd_supercompression_level = 18;
    } else {
        p.m_quality_level = options.srgb ? 160 : 220;
        p.m_compression_level = 2;
    }
    p.m_create_ktx2_file = true;
    p.m_ktx2_srgb_transfer_func = options.srgb;
    basisu::basis_compressor compressor;
    if (!compressor.init(p) || compressor.process() != basisu::basis_compressor::cECSuccess)
        return nullptr;
    const basisu::uint8_vec &file = compressor.get_output_ktx2_file();
    *size = file.size();
    return copy_out(file.data(), file.size());
}

uint8_t *g3d_ktx2_decode(const uint8_t *data, size_t size, int limit, int *width, int *height)
{
    basist::basisu_transcoder_init();
    basist::ktx2_transcoder file;
    if (size > INT_MAX || !file.init(data, (uint32_t)size))
        return nullptr;
    uint32_t w = file.get_width(), h = file.get_height();
    if (!w || !h || w > (uint32_t)limit || h > (uint32_t)limit || file.get_faces() != 1 || file.get_layers() > 1)
        return nullptr;
    if (file.is_uastc()) {
        /* The library trusts these sizes: a wrong one stops the program, a huge one takes all memory. */
        const basist::ktx2_level_index &level = file.get_level_index()[0];
        uint64_t blocks = (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * 16;
        if (level.m_uncompressed_byte_length != blocks ||
            (file.get_header().m_supercompression_scheme == basist::KTX2_SS_NONE && level.m_byte_length != blocks))
            return nullptr;
    }
    basisu::vector<uint32_t> pixels(w * h);
    if (!file.start_transcoding() ||
        !file.transcode_image_level(0, 0, 0, pixels.data(), w * h, basist::transcoder_texture_format::cTFRGBA32))
        return nullptr;
    *width = (int)w;
    *height = (int)h;
    return copy_out(pixels.data(), (size_t)w * h * 4);
}
