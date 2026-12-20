// Video only. The game clocks these frames and plays the original VP6 audio.
#include <new>
#include <cstdint>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}
#ifdef _WIN32
#define API extern "C" __declspec(dllexport)
#else
#define API extern "C" __attribute__((visibility("default")))
#endif

namespace {
constexpr int width = 1920, height = 1080;
struct Decoder {
    AVFormatContext *input = nullptr;
    AVCodecContext *codec = nullptr;
    AVFrame *frame = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    SwsContext *scale = nullptr;
    int video = -1;
    bool draining = false;

    ~Decoder() {
        sws_freeContext(scale);
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&codec);
        avformat_close_input(&input);
    }

    bool open(const char *path) {
        auto *mov = av_find_input_format("mov");
        if (!mov || !packet || !frame || !(input = avformat_alloc_context()))
            return false;
        input->protocol_whitelist = av_strdup("file");
        if (!input->protocol_whitelist || avformat_open_input(&input, path, mov, nullptr) < 0 ||
            avformat_find_stream_info(input, nullptr) < 0)
            return false;
        video = av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (video < 0)
            return false;
        auto *stream = input->streams[video];
        auto *params = stream->codecpar;
        if (params->codec_id != AV_CODEC_ID_H264 || params->width != width || params->height != height ||
            av_cmp_q(stream->avg_frame_rate, AVRational{30000, 1001}) != 0)
            return false;
        auto *decoder = avcodec_find_decoder(params->codec_id);
        if (!decoder || !(codec = avcodec_alloc_context3(decoder)) ||
            avcodec_parameters_to_context(codec, params) < 0)
            return false;
        codec->thread_count = 3;
        codec->max_pixels = 2048 * 1152;
        return avcodec_open2(codec, decoder, nullptr) >= 0;
    }

    int read() {
        for (;;) {
            int result = avcodec_receive_frame(codec, frame);
            if (result == 0)
                return true;
            if (result == AVERROR_EOF)
                return 0;
            if (draining || result != AVERROR(EAGAIN))
                return -1;
            result = av_read_frame(input, packet);
            if (result == AVERROR_EOF) {
                // Flush delayed B-frames exactly once.
                draining = true;
                if (avcodec_send_packet(codec, nullptr) < 0)
                    return -1;
            } else if (result < 0) {
                return -1;
            } else {
                int sent = packet->stream_index == video ? avcodec_send_packet(codec, packet) : 0;
                av_packet_unref(packet);
                if (sent < 0)
                    return -1;
            }
        }
    }

    int next(uint8_t *dst) {
        int status = read();
        if (status <= 0)
            return status;
        if (frame->width != width || frame->height != height ||
            frame->format != AV_PIX_FMT_YUV420P)
            return -1;
        scale = sws_getCachedContext(scale, width, height, AV_PIX_FMT_YUV420P,
                                     width, height, AV_PIX_FMT_BGRA, SWS_BILINEAR,
                                     nullptr, nullptr, nullptr);
        if (!scale)
            return -1;
        const int *matrix = sws_getCoefficients(frame->colorspace == AVCOL_SPC_UNSPECIFIED ?
                                               SWS_CS_ITU709 : int(frame->colorspace));
        if (sws_setColorspaceDetails(scale, matrix, frame->color_range == AVCOL_RANGE_JPEG,
                                     matrix, 1, 0, 65536, 65536) < 0)
            return -1;
        uint8_t *pixels[] = {dst, nullptr, nullptr, nullptr};
        int stride[] = {width * 4, 0, 0, 0};
        return sws_scale(scale, frame->data, frame->linesize, 0, height, pixels, stride) == height ? 1 : -1;
    }
};
}

API void *FFOpen(const char *path) {
    auto *stream = new (std::nothrow) Decoder;
    if (stream && path && stream->open(path))
        return stream;
    delete stream;
    return nullptr;
}
API int MovieNext(void *stream, uint8_t *pixels) {
    return stream && pixels ? static_cast<Decoder *>(stream)->next(pixels) : -1;
}
API void MovieClose(void *stream) { delete static_cast<Decoder *>(stream); }
