#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

/**
 * AudioReceiver
 *
 * 共有メモリ（リングバッファ）からプラグインが書き込んだ音声データを読み出す。
 */
class AudioReceiver {
public:
  AudioReceiver();
  ~AudioReceiver();

  bool open(const juce::String &shmName);
  void close();

  /** 利用可能なサンプルを dest に読み出す。戻り値は読み出したサンプル数。 */
  int read(juce::AudioBuffer<float> &dest, int numSamples);

  /**
   * 最初に read() で返すサンプルの時刻（mach_absolute_time を秒にしたもの）。
   * open() は共有メモリの今の書き込み位置から読み始めるので、open() した時刻を使う
   * （誤差はプラグインの 1 ブロック分以内）。
   * 映像の CMSampleBuffer タイムスタンプと同じ時計なので、そのまま比べられる。
   *
   * プラグインが共有メモリに書く録画開始時刻（recordingStartMachTime）は使わない。
   * open() までにプラグインが書いた音は読み飛ばすため、その時刻を起点にすると、
   * 音の時刻が読み飛ばした分（範囲指定モードでは範囲を選ぶ数秒）だけ早くなる。
   */
  double firstSampleHostSecs() const noexcept;

  /** 今の時刻（mach_absolute_time の秒）。映像・音声の時刻と同じ時計。 */
  static double hostTimeNowSecs() noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioReceiver)
};
