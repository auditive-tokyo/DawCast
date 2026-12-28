#include "FFmpegMuxer.h"
#include <algorithm>
#include <array>
#include <cmath>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

// ─── Impl
// ─────────────────────────────────────────────────────────────────────

struct FFmpegMuxer::Impl {
  AVFormatContext *fmtCtx = nullptr;

  // Video
  AVCodecContext *videoCtx = nullptr;
  AVStream *videoStream = nullptr;
  AVFrame *videoFrame = nullptr;
  SwsContext *swsCtx = nullptr;
  int swsSrcWidth = 0; // swsCtx 生成時の入力寸法（変わったら再生成）
  int swsSrcHeight = 0;
  int64_t videoFrameIdx = 0;
  int64_t lastVideoPts = -1; // 最後にエンコーダへ送った映像の PTS（1/fps 単位）

  // 音声・映像共通の時刻原点（秒）。
  // 映像・音声のどちらかが先に到着した方を原点とする。
  // 両者が同じ mach_absolute_time スケールの値を使うため、
  // 映像 PTSseconds - firstTs と 音声 PTS_seconds - firstTs が常に一致する。
  double firstTs = -1.0;

  // Audio
  AVCodecContext *audioCtx = nullptr;
  AVStream *audioStream = nullptr;
  AVFrame *audioFrame = nullptr;
  SwrContext *swrCtx = nullptr;
  AVAudioFifo *audioFifo = nullptr;
  int64_t audioPts = 0; // FIFO から emit した累積サンプル数
  int64_t audioStartSamples =
      0; // 映像 firstTs を 0 とした時の音声開始サンプル位置
  bool audioStartAligned = false; // 上記オフセットを確定したか

  FFmpegMuxer::Settings settings;
  bool opened = false;
  bool headerWritten = false;

  // 録画の内訳。close() でログに書く。コマ落ちの原因の切り分けに使う。
  struct Stats {
    int64_t newFrames = 0;   // 画素付きで届き、エンコードしたフレーム
    int64_t idleNotices = 0; // 「画面に変化なし」の通知（画素なし）
    int64_t idleRepeats = 0; // 上の通知を受けて複製したフレーム
    int64_t gapRepeats = 0;  // 何も届かなかった枠を、次のフレームの前に複製で埋めた数
    int64_t tailRepeats = 0; // 停止時、音の終わりまで複製した数
    int64_t lateFrames = 0;  // 前のフレームと同じ枠に来たため捨てたフレーム
    int64_t maxGapSlots = 0; // 何も届かなかった枠が続いた最大数
    int64_t skippedSlots = 0; // 空きが長すぎて埋めなかった枠
    double maxWriteMs = 0.0;  // writeVideoFrame 1 回の最大処理時間
    double totalWriteMs = 0.0;
    float inputPeak = 0.0f;  // エンコード前の音のピーク（1.0 = 0 dBFS）
    int64_t inputOvers = 0;  // エンコード前に 0 dBFS を超えたサンプル数
  } stats;

  void flushRemainingAudioFifo();
  void appendSilenceToFifo(int numSamples);
  void alignTailLengths();
  int64_t ptsFor(double timestampSeconds) const;
  void sendVideoFrame(int64_t pts);
  int64_t repeatVideoUpTo(int64_t pts);
  void logStats() const;
};

// ─── helpers
// ──────────────────────────────────────────────────────────────────

/** エンコーダにフレームを送り、出てきた AVPacket を全部書き出す。
 *  frame == nullptr でフラッシュ（ドレイン）になる。
 *  エンコーダに渡せなかったとき（フレームを捨てたとき）は false を返す。 */
static bool drainEncoder(AVCodecContext *ctx, const AVStream *stream,
                         AVFormatContext *fmt, const AVFrame *frame) {
  if (!ctx || !stream || !fmt)
    return false;
  const int sendResult = avcodec_send_frame(ctx, frame);
  if (sendResult < 0) {
    std::array<char, AV_ERROR_MAX_STRING_SIZE> err{};
    av_strerror(sendResult, err.data(), err.size());
    juce::Logger::writeToLog(
        "FFmpegMuxer: avcodec_send_frame failed (" +
        juce::String(ctx->codec ? ctx->codec->name : "?") + ", " +
        juce::String(frame ? "frame" : "flush") + "): " +
        juce::String(err.data()));
    return false;
  }

  AVPacket *pkt = av_packet_alloc();
  if (!pkt)
    return true;

  while (avcodec_receive_packet(ctx, pkt) == 0) {
    // 映像は fps 固定なので、パケットの長さは常に 1 コマ。
    // エンコーダが 0 のまま返すと、最後のコマの長さが 0 で書かれ、
    // ファイル上の映像が 1 コマ分短くなる。
    if (ctx->codec_type == AVMEDIA_TYPE_VIDEO && pkt->duration <= 0)
      pkt->duration = 1;
    av_packet_rescale_ts(pkt, ctx->time_base, stream->time_base);
    pkt->stream_index = stream->index;
    av_interleaved_write_frame(fmt, pkt);
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  return true;
}

/** close() 時に FIFO に残った音声サンプルをエンコードして書き出す。*/
void FFmpegMuxer::Impl::flushRemainingAudioFifo() {
  const int frameSize =
      audioCtx->frame_size > 0 ? audioCtx->frame_size : 1024;
  const int remaining = av_audio_fifo_size(audioFifo);
  if (remaining <= 0)
    return;

  // PCM（可変長）や最後だけ短くできるエンコーダには、残りをそのまま渡す。
  // それ以外は frameSize に足りない分を無音で埋める。
  const bool canSmall =
      (audioCtx->codec->capabilities &
       (AV_CODEC_CAP_SMALL_LAST_FRAME | AV_CODEC_CAP_VARIABLE_FRAME_SIZE)) != 0;
  const int toEncode = canSmall ? std::min(remaining, frameSize) : frameSize;

  av_frame_unref(audioFrame);
  audioFrame->nb_samples = toEncode;
  audioFrame->format = audioCtx->sample_fmt;
  audioFrame->sample_rate = audioCtx->sample_rate;
  av_channel_layout_copy(&audioFrame->ch_layout, &audioCtx->ch_layout);
  av_frame_get_buffer(audioFrame, 0);

  std::array<void *, AV_NUM_DATA_POINTERS> planes;
  for (int i = 0; i < AV_NUM_DATA_POINTERS; ++i)
    planes[static_cast<size_t>(i)] = audioFrame->data[i];
  const int got = av_audio_fifo_read(audioFifo, planes.data(), toEncode);
  if (got < toEncode)
    av_samples_set_silence(audioFrame->data, got, toEncode - got,
                           audioCtx->ch_layout.nb_channels,
                           audioCtx->sample_fmt);

  audioFrame->pts = audioStartSamples + audioPts; // ループ側と同じ起点
  audioPts += toEncode;
  drainEncoder(audioCtx, audioStream, fmtCtx, audioFrame);
}

/** FIFO の末尾に無音を numSamples 足す。close() で音を映像の長さに揃えるのに使う。 */
void FFmpegMuxer::Impl::appendSilenceToFifo(int numSamples) {
  uint8_t **data = nullptr;
  const int channels = audioCtx->ch_layout.nb_channels;
  if (av_samples_alloc_array_and_samples(&data, nullptr, channels, numSamples,
                                         audioCtx->sample_fmt, 0) < 0)
    return;
  av_samples_set_silence(data, 0, numSamples, channels, audioCtx->sample_fmt);
  std::array<void *, AV_NUM_DATA_POINTERS> planes{};
  const int planeCount = av_sample_fmt_is_planar(audioCtx->sample_fmt) ? channels : 1;
  for (int i = 0; i < planeCount && i < AV_NUM_DATA_POINTERS; ++i)
    planes[static_cast<size_t>(i)] = data[i];
  av_audio_fifo_write(audioFifo, planes.data(), numSamples);
  av_freep(&data[0]);
  av_freep(&data);
}

/** close() の前に、映像と音の終わりを揃える。
 *  映像が短いときは最後のフレームを複製して音の終わりまで延ばす。
 *  音が短いとき（止めた直後にフレームが届く）は、音の末尾に無音を足す。
 *  どちらかがずれていると、編集アプリで末尾の長さが合わない。 */
void FFmpegMuxer::Impl::alignTailLengths() {
  const int sampleRate = audioCtx->sample_rate;
  const int64_t audioEndSamples =
      audioStartSamples + audioPts + av_audio_fifo_size(audioFifo);
  const int64_t endSlot =
      static_cast<int64_t>(std::llround(static_cast<double>(audioEndSamples) *
                                        settings.fps / sampleRate)) -
      1;
  stats.tailRepeats += repeatVideoUpTo(endSlot);

  const auto videoEndSamples = static_cast<int64_t>(std::llround(
      static_cast<double>(lastVideoPts + 1) * sampleRate / settings.fps));
  const int64_t missing = videoEndSamples - audioEndSamples;
  if (missing > 0 && missing <= sampleRate) // 1 秒を超える差は想定外なので触らない
    appendSilenceToFifo(static_cast<int>(missing));
}

/** firstTs を 0 とした時刻を、1/fps 単位の PTS（四捨五入）に直す。 */
int64_t FFmpegMuxer::Impl::ptsFor(double timestampSeconds) const {
  return static_cast<int64_t>(
      std::llround((timestampSeconds - firstTs) * settings.fps));
}

/** videoFrame（直近のフレームの画素が入っている）を pts でエンコーダに送る。 */
void FFmpegMuxer::Impl::sendVideoFrame(int64_t pts) {
  if (videoFrame == nullptr) // close() から呼ばれる経路で、開き損ねていたとき
    return;
  videoFrame->pts = pts;
  videoFrame->duration = 1;
  drainEncoder(videoCtx, videoStream, fmtCtx, videoFrame);
  lastVideoPts = pts;
}

/** lastVideoPts の次から pts まで、直近のフレームを複製して送る。
 *  送った数を返す。空きが長すぎる（ディスプレイのスリープなど）ときは、
 *  一度に大量のエンコードでキャプチャを止めないよう、埋めずに飛ばす。 */
int64_t FFmpegMuxer::Impl::repeatVideoUpTo(int64_t pts) {
  if (lastVideoPts < 0 || pts <= lastVideoPts)
    return 0;
  const int64_t slots = pts - lastVideoPts;
  const int64_t maxSlots = static_cast<int64_t>(settings.fps) * 10;
  if (slots > maxSlots) {
    stats.skippedSlots += slots;
    juce::Logger::writeToLog("FFmpegMuxer: " + juce::String(slots) +
                             " empty video slots not filled (too long)");
    lastVideoPts = pts;
    return 0;
  }
  for (int64_t p = lastVideoPts + 1; p <= pts; ++p)
    sendVideoFrame(p);
  return slots;
}

void FFmpegMuxer::Impl::logStats() const {
  const int64_t written = lastVideoPts + 1;
  const double avgWriteMs =
      stats.newFrames > 0 ? stats.totalWriteMs / static_cast<double>(stats.newFrames)
                          : 0.0;
  const double peakDb = stats.inputPeak > 0.0f
                            ? 20.0 * std::log10(static_cast<double>(stats.inputPeak))
                            : -144.0;
  juce::Logger::writeToLog(
      "FFmpegMuxer: video slots=" + juce::String(written) +
      " new=" + juce::String(stats.newFrames) +
      " idleNotices=" + juce::String(stats.idleNotices) +
      " idleRepeats=" + juce::String(stats.idleRepeats) +
      " gapRepeats=" + juce::String(stats.gapRepeats) +
      " tailRepeats=" + juce::String(stats.tailRepeats) +
      " late=" + juce::String(stats.lateFrames) +
      " maxGap=" + juce::String(stats.maxGapSlots) +
      " skipped=" + juce::String(stats.skippedSlots) +
      " writeMs(avg/max)=" + juce::String(avgWriteMs, 2) + "/" +
      juce::String(stats.maxWriteMs, 2));
  juce::Logger::writeToLog(
      "FFmpegMuxer: audio codec=" +
      juce::String(audioCtx && audioCtx->codec ? audioCtx->codec->name : "?") +
      " bitrate=" + juce::String(audioCtx ? audioCtx->bit_rate : 0) +
      " inputPeak=" + juce::String(peakDb, 2) + " dBFS" +
      " inputOvers=" + juce::String(stats.inputOvers));
}

// ─── FFmpegMuxer ─────────────────────────────────────────────────────────────

FFmpegMuxer::FFmpegMuxer() : impl(std::make_unique<Impl>()) {}
FFmpegMuxer::~FFmpegMuxer() { close(); }

bool FFmpegMuxer::open(const Settings &settings) {
  close(); // 前回の状態をリセット
  impl->settings = settings;

  const std::string path = settings.outputFile.getFullPathName().toStdString();

  // ── format context ────────────────────────────────────────────
  if (avformat_alloc_output_context2(&impl->fmtCtx, nullptr, nullptr,
                                     path.c_str()) < 0)
    return false;
  AVFormatContext *fmt = impl->fmtCtx;

  // ── video stream ──────────────────────────────────────────────
  {
    // H.264: VideoToolbox HW encoder（fallback: libx264）
    // ProRes: VideoToolbox HW encoder（fallback: prores_ks SW）
    const char *hwName =
        settings.useProRes ? "prores_videotoolbox" : "h264_videotoolbox";
    const char *swName = settings.useProRes ? "prores_ks" : "libx264";
    const AVCodecID swId =
        settings.useProRes ? AV_CODEC_ID_PRORES : AV_CODEC_ID_H264;

    const AVCodec *codec = avcodec_find_encoder_by_name(hwName);
    const bool usingHWCodec = (codec != nullptr);
    if (!codec)
      codec = avcodec_find_encoder_by_name(swName);
    if (!codec)
      codec = avcodec_find_encoder(swId);
    if (!codec) {
      close();
      return false;
    }

    impl->videoStream = avformat_new_stream(fmt, nullptr);
    if (!impl->videoStream) {
      close();
      return false;
    }

    impl->videoCtx = avcodec_alloc_context3(codec);
    if (!impl->videoCtx) {
      close();
      return false;
    }

    AVCodecContext *vc = impl->videoCtx;
    vc->width = settings.width;
    vc->height = settings.height;
    vc->time_base = {1, settings.fps};
    vc->framerate = {settings.fps, 1};

    if (settings.useProRes) {
      // prores_videotoolbox: uyvy422 (packed 4:2:2, BGRA→UYVYはswscale対応済み)
      // prores_ks (SW):      yuv422p10le (planar 10-bit 4:2:2)
      vc->pix_fmt = usingHWCodec ? AV_PIX_FMT_UYVY422 : AV_PIX_FMT_YUV422P10LE;
      av_opt_set(vc->priv_data, "profile", "3", 0); // ProRes 422 HQ
    } else {
      vc->pix_fmt = AV_PIX_FMT_YUV420P;
      av_opt_set(vc->priv_data, "realtime", "1", 0); // VT: リアルタイムモード
    }

    // 色の情報をファイルに書く（BT.709、limited range）。書かないと、
    // 読み込むアプリによって色の解釈が変わることがある。
    // swscale の変換係数も BT.709 にそろえる（writeVideoFrame）。
    vc->color_range = AVCOL_RANGE_MPEG;
    vc->colorspace = AVCOL_SPC_BT709;
    vc->color_primaries = AVCOL_PRI_BT709;
    vc->color_trc = AVCOL_TRC_BT709;

    if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
      vc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    if (avcodec_open2(vc, codec, nullptr) < 0) {
      close();
      return false;
    }
    if (avcodec_parameters_from_context(impl->videoStream->codecpar, vc) < 0) {
      close();
      return false;
    }
    impl->videoStream->time_base = vc->time_base;

    // ビデオフレームバッファ確保
    impl->videoFrame = av_frame_alloc();
    if (!impl->videoFrame) {
      close();
      return false;
    }
    impl->videoFrame->format = vc->pix_fmt;
    impl->videoFrame->width = vc->width;
    impl->videoFrame->height = vc->height;
    if (av_frame_get_buffer(impl->videoFrame, 0) < 0) {
      close();
      return false;
    }

    // swscale は初回フレームで実キャプチャ寸法が判明してから
    // 遅延生成する（writeVideoFrame() 内）。キャプチャ寸法は Retina /
    // 非 Retina / DAW ウィンドウサイズにより不定のため。
  }

  // ── audio stream ──────────────────────────────────────────────
  {
    // PCM: pcm_s24le（.mov）。
    // AAC: macOS の AudioToolbox の aac_at → FFmpeg 内蔵の aac の順で試す。
    // 内蔵の aac は、指定したビットレートより大幅に低く出る
    // （320k を指定して 140k 程度、192k で 125k 程度だった）。
    const AVCodec *acodec = nullptr;
    if (settings.pcmAudio) {
      acodec = avcodec_find_encoder(AV_CODEC_ID_PCM_S24LE);
    } else {
      acodec = avcodec_find_encoder_by_name("aac_at");
      if (!acodec)
        acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    }
    if (!acodec) {
      close();
      return false;
    }

    impl->audioStream = avformat_new_stream(fmt, nullptr);
    if (!impl->audioStream) {
      close();
      return false;
    }

    impl->audioCtx = avcodec_alloc_context3(acodec);
    if (!impl->audioCtx) {
      close();
      return false;
    }

    AVCodecContext *ac = impl->audioCtx;
    {
      const AVSampleFormat *fmts = nullptr;
      int nFmts = 0;
      if (avcodec_get_supported_config(nullptr, acodec,
                                       AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                       reinterpret_cast<const void **>(&fmts), // NOSONAR - required by avcodec_get_supported_config (FFmpeg C API)
                                       &nFmts) == 0 && nFmts > 0)
        ac->sample_fmt = fmts[0];
      else
        ac->sample_fmt = AV_SAMPLE_FMT_FLTP;
    }
    ac->sample_rate = static_cast<int>(settings.sampleRate);
    if (!settings.pcmAudio)
      ac->bit_rate = 320000;
    ac->time_base = {1, ac->sample_rate};
    av_channel_layout_default(&ac->ch_layout, settings.numChannels);

    if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
      ac->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    if (avcodec_open2(ac, acodec, nullptr) < 0) {
      close();
      return false;
    }
    if (avcodec_parameters_from_context(impl->audioStream->codecpar, ac) < 0) {
      close();
      return false;
    }
    impl->audioStream->time_base = ac->time_base;

    // フレームバッファ（AAC: 1024 samples / frame）
    const int frameSize = ac->frame_size > 0 ? ac->frame_size : 1024;
    impl->audioFrame = av_frame_alloc();
    if (!impl->audioFrame) {
      close();
      return false;
    }
    impl->audioFrame->nb_samples = frameSize;
    impl->audioFrame->format = ac->sample_fmt;
    impl->audioFrame->sample_rate = ac->sample_rate;
    av_channel_layout_copy(&impl->audioFrame->ch_layout, &ac->ch_layout);
    if (av_frame_get_buffer(impl->audioFrame, 0) < 0) {
      close();
      return false;
    }

    // swresample: float planar → エンコーダの sample format
    {
      AVChannelLayout layout{};
      av_channel_layout_default(&layout, settings.numChannels);
      if (swr_alloc_set_opts2(&impl->swrCtx, &layout, ac->sample_fmt,
                              ac->sample_rate, &layout, AV_SAMPLE_FMT_FLTP,
                              ac->sample_rate, 0, nullptr) < 0) {
        av_channel_layout_uninit(&layout);
        close();
        return false;
      }
      av_channel_layout_uninit(&layout);
    }
    if (swr_init(impl->swrCtx) < 0) {
      close();
      return false;
    }

    // audio FIFO（サイズ可変入力を frame_size 単位でエンコードするため）
    impl->audioFifo = av_audio_fifo_alloc(ac->sample_fmt, settings.numChannels,
                                          frameSize * 4);
    if (!impl->audioFifo) {
      close();
      return false;
    }
  }

  // ── ファイルオープン & ヘッダ書き出し ─────────────────────────
  if (!(fmt->oformat->flags & AVFMT_NOFILE) &&
      avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0) {
    close();
    return false;
  }
  if (avformat_write_header(fmt, nullptr) < 0) {
    close();
    return false;
  }

  impl->opened = true;
  impl->headerWritten = true;
  impl->videoFrameIdx = 0;
  impl->lastVideoPts = -1;
  impl->stats = {};
  impl->firstTs = -1.0;
  impl->audioPts = 0;
  juce::Logger::writeToLog(
      "FFmpegMuxer: opened " + settings.outputFile.getFileName() + " (" +
      juce::String(settings.width) + "x" + juce::String(settings.height) +
      " @" + juce::String(settings.fps) + "fps, video=" +
      juce::String(impl->videoCtx->codec->name) + ", audio=" +
      juce::String(impl->audioCtx->codec->name) + ")");
  return true;
}

void FFmpegMuxer::close() {
  if (!impl)
    return;

  if (impl->opened) {
    if (impl->audioStartAligned && impl->audioCtx && impl->audioFifo &&
        impl->lastVideoPts >= 0)
      impl->alignTailLengths();

    // 残留音声データをフラッシュ
    if (impl->audioFifo && impl->audioCtx && impl->audioFrame)
      while (av_audio_fifo_size(impl->audioFifo) > 0)
        impl->flushRemainingAudioFifo();

    // エンコーダをドレイン（nullptr でフラッシュ）
    drainEncoder(impl->videoCtx, impl->videoStream, impl->fmtCtx, nullptr);
    drainEncoder(impl->audioCtx, impl->audioStream, impl->fmtCtx, nullptr);

    if (impl->headerWritten)
      av_write_trailer(impl->fmtCtx);

    impl->logStats();
  }

  // ── リソース解放 ──────────────────────────────────────────────
  if (impl->swsCtx) {
    sws_freeContext(impl->swsCtx);
    impl->swsCtx = nullptr;
  }
  impl->swsSrcWidth = 0;
  impl->swsSrcHeight = 0;
  if (impl->swrCtx) {
    swr_free(&impl->swrCtx);
  }
  if (impl->audioFifo) {
    av_audio_fifo_free(impl->audioFifo);
    impl->audioFifo = nullptr;
  }
  if (impl->videoFrame) {
    av_frame_free(&impl->videoFrame);
  }
  if (impl->audioFrame) {
    av_frame_free(&impl->audioFrame);
  }
  if (impl->videoCtx) {
    avcodec_free_context(&impl->videoCtx);
  }
  if (impl->audioCtx) {
    avcodec_free_context(&impl->audioCtx);
  }

  if (impl->fmtCtx) {
    if (!(impl->fmtCtx->oformat->flags & AVFMT_NOFILE) && impl->fmtCtx->pb)
      avio_closep(&impl->fmtCtx->pb);
    avformat_free_context(impl->fmtCtx);
    impl->fmtCtx = nullptr;
  }

  impl->videoStream = nullptr;
  impl->audioStream = nullptr;
  impl->videoFrameIdx = 0;
  impl->lastVideoPts = -1;
  impl->firstTs = -1.0;
  impl->audioPts = 0;
  impl->audioStartSamples = 0;
  impl->audioStartAligned = false;
  impl->opened = false;
  impl->headerWritten = false;
}

void FFmpegMuxer::writeVideoFrame(const uint8_t *pixelData, int stride,
                                  int srcWidth, int srcHeight,
                                  double timestampSeconds) {
  if (!impl->opened || !impl->videoCtx || !impl->videoFrame)
    return;

  if (srcWidth <= 0 || srcHeight <= 0)
    return;

  const double startMs = juce::Time::getMillisecondCounterHiRes();

  // 実タイムスタンプ（CMSampleBufferGetPresentationTimeStamp）を使って PTS
  // を計算。 フレームカウンタ（++）では SCK の可変間隔配信による誤差が蓄積し
  // A/V ズレが起きる。
  // firstTs は必ず「映像の最初のフレーム」で決定する。
  // そうしないとトラック先頭の映像 PTS が 0 より大きなり、
  // プレイヤーがその間を黒画面で埋めてしまう。
  if (impl->firstTs < 0.0)
    impl->firstTs = timestampSeconds;

  const int64_t pts = impl->ptsFor(timestampSeconds);
  if (pts <= impl->lastVideoPts) {
    // 前のフレームと同じ枠（PTS は増え続けないとエンコーダが受け付けない）
    ++impl->stats.lateFrames;
    return;
  }

  // 前のフレームとの間の枠を、前のフレームの複製で埋める。
  // ScreenCaptureKit は画面に変化がないとフレームを送らないことがあり、
  // そのままだと可変フレームレートになる（編集アプリで扱いにくい）。
  // videoFrame にはまだ前のフレームの画素が入っているので、先に送る。
  if (impl->lastVideoPts >= 0) {
    const int64_t gap = pts - impl->lastVideoPts - 1;
    impl->stats.maxGapSlots = std::max(impl->stats.maxGapSlots, gap);
    impl->stats.gapRepeats += impl->repeatVideoUpTo(pts - 1);
  }

  // 初回 or キャプチャ寸法が変わったときに swscale コンテキストを作る。
  // エンコーダ出力寸法（settings.width/height）は一定。
  // キャプチャ == 出力 なら 1:1 コピー、それ以外は BICUBIC リサイズ。
  if (impl->swsCtx == nullptr || impl->swsSrcWidth != srcWidth ||
      impl->swsSrcHeight != srcHeight) {
    if (impl->swsCtx) {
      sws_freeContext(impl->swsCtx);
      impl->swsCtx = nullptr;
    }
    impl->swsCtx = sws_getContext(srcWidth, srcHeight, AV_PIX_FMT_BGRA,
                                  impl->settings.width, impl->settings.height,
                                  impl->videoCtx->pix_fmt, SWS_BICUBIC, nullptr,
                                  nullptr, nullptr);
    if (!impl->swsCtx)
      return;
    // RGB（full range）→ YUV の係数を BT.709 / limited range にする
    // （既定は BT.601 で、BT.709 のタグと合わない）。
    sws_setColorspaceDetails(impl->swsCtx, sws_getCoefficients(SWS_CS_DEFAULT),
                             1, sws_getCoefficients(SWS_CS_ITU709), 0, 0,
                             1 << 16, 1 << 16);
    impl->swsSrcWidth = srcWidth;
    impl->swsSrcHeight = srcHeight;
  }

  if (av_frame_make_writable(impl->videoFrame) < 0)
    return;

  // BGRA → エンコーダの入力フォーマットに変換
  const std::array<const uint8_t *, 4> srcData = {pixelData, nullptr, nullptr, nullptr};
  const std::array<int, 4> srcLinesize = {stride, 0, 0, 0};

  sws_scale(impl->swsCtx, srcData.data(), srcLinesize.data(), 0, srcHeight,
            impl->videoFrame->data, impl->videoFrame->linesize);

  impl->sendVideoFrame(pts);
  ++impl->stats.newFrames;

  const double elapsedMs = juce::Time::getMillisecondCounterHiRes() - startMs;
  impl->stats.totalWriteMs += elapsedMs;
  impl->stats.maxWriteMs = std::max(impl->stats.maxWriteMs, elapsedMs);
}

void FFmpegMuxer::repeatLastVideoFrame(double timestampSeconds) {
  if (!impl->opened || !impl->videoCtx || !impl->videoFrame)
    return;
  ++impl->stats.idleNotices;
  if (impl->firstTs < 0.0 || impl->lastVideoPts < 0)
    return; // まだ画素付きのフレームが 1 枚も来ていない
  impl->stats.idleRepeats +=
      impl->repeatVideoUpTo(impl->ptsFor(timestampSeconds));
}

void FFmpegMuxer::writeAudioSamples(const juce::AudioBuffer<float> &buffer,
                                    double timestampSeconds) {
  if (!impl->opened || !impl->audioCtx || !impl->audioFifo)
    return;

  const int numSamples = buffer.getNumSamples();
  const int numChannels =
      std::min(buffer.getNumChannels(), impl->settings.numChannels);

  // エンコード前のピークと、0 dBFS を超えたサンプル数を記録する（ログ用）。
  // 音量は変えない。
  for (int ch = 0; ch < numChannels; ++ch) {
    const float *src = buffer.getReadPointer(ch);
    for (int i = 0; i < numSamples; ++i) {
      const float a = std::abs(src[i]);
      impl->stats.inputPeak = std::max(impl->stats.inputPeak, a);
      if (a > 1.0f)
        ++impl->stats.inputOvers;
    }
  }

  // float planar 入力ポインタ配列を作成
  std::array<const uint8_t *, 8> inPtrs = {}; // NOSONAR - uint8_t* required by swr_convert (FFmpeg C API)
  for (int ch = 0; ch < numChannels; ++ch)
    inPtrs[static_cast<size_t>(ch)] = reinterpret_cast<const uint8_t *>(buffer.getReadPointer(ch)); // NOSONAR

  // swr_convert 結果を受け取る一時フレーム
  AVFrame *tmp = av_frame_alloc();
  if (!tmp)
    return;
  tmp->nb_samples = swr_get_out_samples(impl->swrCtx, numSamples);
  tmp->format = impl->audioCtx->sample_fmt;
  tmp->sample_rate = impl->audioCtx->sample_rate;
  av_channel_layout_copy(&tmp->ch_layout, &impl->audioCtx->ch_layout);
  if (av_frame_get_buffer(tmp, 0) < 0) {
    av_frame_free(&tmp);
    return;
  }

  tmp->nb_samples =
      swr_convert(impl->swrCtx, tmp->data, tmp->nb_samples, inPtrs.data(), numSamples);

  {
    std::array<void *, AV_NUM_DATA_POINTERS> planes;
    for (int i = 0; i < AV_NUM_DATA_POINTERS; ++i)
      planes[static_cast<size_t>(i)] = tmp->data[i];
    av_audio_fifo_write(impl->audioFifo, planes.data(), tmp->nb_samples);
  }
  const int tmpSamples = tmp->nb_samples;
  av_frame_free(&tmp);

  // 音声と映像の時刻原点を一度だけ揃える。
  // - firstTs : 必ず映像の最初のフレームで決定（writeVideoFrame でセット）
  // - audioStartSamples : FIFO の先頭のサンプルが、firstTs を 0 とした時に
  //   何サンプル目か。一度決めれば、以降は audioPts（FIFO から取り出した
  //   サンプル数）を足すだけで、単調増加・等間隔の PTS になる。
  //
  // 映像がまだ到着していない間は firstTs が未確定のため FIFO に溜めておくだけで
  // エンコードはしない。これによりトラック先頭の映像 PTS = 0 を保て、
  // プレイヤーが冒頭に黒画面を挿入しない。
  if (impl->firstTs < 0.0)
    return; // 映像の最初のフレームを待つ
  if (!impl->audioStartAligned) {
    // timestampSeconds はこのチャンクの先頭の時刻。FIFO にはその前に届いた
    // サンプルも溜まっているので、FIFO の先頭の時刻はそれより早い。
    // このチャンクの時刻をそのまま使うと、溜まっていた分（キャプチャの
    // 立ち上がりにかかった時間）だけ音が映像より遅れる。
    const int sampleRate = impl->audioCtx->sample_rate;
    const int queued = av_audio_fifo_size(impl->audioFifo);
    const double headTs =
        timestampSeconds -
        static_cast<double>(queued - tmpSamples) / sampleRate;
    const auto headOffset = static_cast<int64_t>(
        std::llround((headTs - impl->firstTs) * sampleRate));
    if (headOffset >= 0) {
      impl->audioStartSamples = headOffset;
    } else {
      // 映像の最初のフレームより前の音は捨てる（負の PTS は書けない）
      const int drop =
          static_cast<int>(std::min<int64_t>(-headOffset, queued));
      av_audio_fifo_drain(impl->audioFifo, drop);
      if (drop < -headOffset)
        return; // まだ全部が映像より前。次のチャンクで続きを捨てる
      impl->audioStartSamples = 0;
    }
    impl->audioStartAligned = true;
    juce::Logger::writeToLog(
        "FFmpegMuxer: audio aligned, offset=" +
        juce::String(headOffset) + " samples (" +
        juce::String(static_cast<double>(headOffset) * 1000.0 / sampleRate, 1) +
        " ms from first video frame)");
  }

  // FIFO に frame_size 分たまったらエンコード
  const int frameSize =
      impl->audioCtx->frame_size > 0 ? impl->audioCtx->frame_size : 1024;

  while (av_audio_fifo_size(impl->audioFifo) >= frameSize) {
    if (av_frame_make_writable(impl->audioFrame) < 0)
      break;
    impl->audioFrame->nb_samples = frameSize;
    {
      std::array<void *, AV_NUM_DATA_POINTERS> planes;
      for (int i = 0; i < AV_NUM_DATA_POINTERS; ++i)
        planes[static_cast<size_t>(i)] = impl->audioFrame->data[i];
      av_audio_fifo_read(impl->audioFifo, planes.data(), frameSize);
    }

    impl->audioFrame->pts = impl->audioStartSamples + impl->audioPts;
    impl->audioPts += frameSize;

    drainEncoder(impl->audioCtx, impl->audioStream, impl->fmtCtx,
                 impl->audioFrame);
  }
}
