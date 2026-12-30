#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>

/**
 * AudioFileTrack
 *
 * 複数画面の録画で、マスターの音だけを 1 つの WAV（24-bit）に書く。
 * 映像のファイルと同じ開始時刻・同じ長さにする（頭を揃えて並べれば合う）。
 *
 * 音声ポンプのスレッドから使う。finish() は、そのスレッドを止めてから呼ぶ。
 */
class AudioFileTrack {
public:
  AudioFileTrack() = default;

  bool open(const juce::File &file, double sampleRate, int numChannels);

  /** ファイルの 0 秒にする時刻（mach_absolute_time の秒）を決める。
   *  それより前の音は書かない。最初の 1 回だけ効く。 */
  void setStartTime(double hostSecs);

  /** 音を追加する。hostSecs は先頭のサンプルの時刻。 */
  void write(const juce::AudioBuffer<float> &chunk, double hostSecs);

  /** 書いた音の終わりまでを覆う、最後の映像の枠（1/fps 単位）。
   *  まだ書いていなければ -1。 */
  int64_t lastVideoSlot(int fps) const noexcept;

  /** 映像の枠 slot の終わりまで無音を足してから、ファイルを閉じる。 */
  void finish(int64_t slot, int fps);

  const juce::File &getOutputFile() const noexcept { return outputFile; }

private:
  void append(const juce::AudioBuffer<float> &source, int startSample,
              int numSamples);
  void appendSilence(int64_t numSamples);

  juce::File outputFile;
  std::unique_ptr<juce::AudioFormatWriter> writer;
  double rate = 48000.0;
  int channels = 2;
  double startSecs = -1.0; ///< 負 = まだ決まっていない
  bool aligned = false;    ///< 最初の音の位置を決めたか
  int64_t written = 0;     ///< 書いたサンプル数（無音を含む）
  bool writeFailed = false;
  float peak = 0.0f;       ///< 書く前のピーク（1.0 = 0 dBFS）
  int64_t overs = 0;       ///< 0 dBFS を超えたサンプル数

  // 開始時刻が決まる前に届いた音。決まったら、必要な分だけ書く。
  juce::AudioBuffer<float> pending;
  int pendingSamples = 0;
  double pendingSecs = 0.0;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioFileTrack)
};
