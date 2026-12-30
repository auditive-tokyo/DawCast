#pragma once
#include <CoreVideo/CoreVideo.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

/**
 * FFmpegMuxer
 *
 * 音声（PCM）と映像（H.264 / ProRes）を mux して動画ファイルに書き出す。
 * 映像は VideoToolbox（専用回路）だけで圧縮し、画素を CPU でコピー・変換しない。
 *
 * 1 つの録画で複数のファイルを同時に書くときは、ファイルごとにこのクラスを 1 つ使い、
 * すべてに同じ setStartTime() を渡す。
 */
class FFmpegMuxer {
public:
  FFmpegMuxer();
  ~FFmpegMuxer();

  struct Settings {
    juce::File outputFile;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    double sampleRate = 48000.0;
    int numChannels = 2;
    bool useProRes = false; // false = H.264
    bool proResLT = false;  // true = ProRes 422 LT、false = 422 HQ
    bool withAudio = true;  // false = 映像だけのファイル
    bool pcmAudio = false;  // false = AAC 320 kbps、true = PCM 24-bit（.mov のみ）
  };

  bool open(const Settings &settings);
  void close();

  /** writeVideoFrame() に渡す CVPixelBuffer の形式。キャプチャの設定に使う。 */
  static OSType inputPixelFormat(bool useProRes) noexcept;

  /** ファイルの 0 秒にする時刻（mach_absolute_time の秒）を決める。
   *  決まるまでは、届いた映像は最新の 1 枚だけ持ち、音は溜めておく。
   *  1 つの録画で最初の 1 回だけ効く。 */
  void setStartTime(double timestampSeconds);

  /** 映像フレームを追加する。大きさは Settings.width/height と、形式は
   *  inputPixelFormat() と同じにする。画素はコピーせず、参照を持つ。
   *  前のフレームとの間が空いていたら、前のフレームを複製して埋める
   *  （出力は常に fps 固定）。
   */
  void writeVideoFrame(CVPixelBufferRef pixelBuffer, double timestampSeconds);

  /** 画面に変化がなかった時刻を伝える。その時刻まで前のフレームを複製する。 */
  void repeatLastVideoFrame(double timestampSeconds);

  /** 何も届かないまま過ぎた時間を、その時刻まで前のフレームの複製で埋める。
   *  動きのないウィンドウや、録画中に閉じたウィンドウでも 60fps を保つために、
   *  定期的に呼ぶ。まだ届いていないだけのフレームを追い越さないよう、
   *  今より少し前の時刻を渡す。 */
  void fillVideoUpTo(double timestampSeconds);

  /** 最後に書いた映像の枠（1/fps 単位）。まだ書いていなければ -1。 */
  int64_t lastVideoSlot() const noexcept;

  /** 映像を slot まで延ばす。close() の前に、全ファイルの長さを揃えるのに使う。 */
  void padVideoTo(int64_t slot);

  /** 音声サンプルを追加する。 */
  void writeAudioSamples(const juce::AudioBuffer<float> &buffer,
                         double timestampSeconds);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FFmpegMuxer)
};
