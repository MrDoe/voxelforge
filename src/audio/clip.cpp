#include "audio/clip.hpp"

#include "audio/synth.hpp"

#include <miniaudio.h>

#include <algorithm>
#include <cmath>

namespace vf::audio {

bool decodeClip(const std::string& path, int channels, Clip& out, std::string& err)
{
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, ma_uint32(channels),
                                                   ma_uint32(kSampleRate));
    ma_decoder dec;
    if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) {
        err = "cannot decode '" + path + "'";
        return false;
    }
    out = {};
    out.channels = channels;
    int16_t buf[4096 * 2];
    for (;;) {
        ma_uint64 got = 0;
        const ma_result r = ma_decoder_read_pcm_frames(&dec, buf, 4096, &got);
        out.pcm.insert(out.pcm.end(), buf, buf + got * ma_uint64(channels));
        if (r != MA_SUCCESS || got < 4096)
            break;
    }
    ma_decoder_uninit(&dec);
    if (out.pcm.empty()) {
        err = "'" + path + "' holds no audio";
        return false;
    }
    return true;
}

Clip clipFromSamples(const std::vector<float>& samples)
{
    Clip c;
    c.pcm.reserve(samples.size());
    for (const float v : samples)
        c.pcm.push_back(int16_t(std::lround(std::clamp(v, -1.f, 1.f) * 32767.f)));
    return c;
}

} // namespace vf::audio
