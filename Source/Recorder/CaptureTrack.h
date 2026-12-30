#pragma once
#include "FFmpegMuxer.h"
#include "ScreenRecorder.h"
#include <atomic>
#include <memory>

/**
 * CaptureTrack
 *
 * 画面 1 つ分の「取り込み（ScreenRecorder）+ 書き出し（FFmpegMuxer）」の組。
 * 複数画面の録画では、画面の数だけ作る。1 画面の録画は組が 1 つの場合。
 *
 * 時刻はすべて mach_absolute_time の秒で、どの組も同じ時計を使う。
 */
class CaptureTrack : public std::enable_shared_from_this<CaptureTrack> {
public:
  /** 出力ファイルを開く。 */
  bool open(const FFmpegMuxer::Settings &settings);

  /** 取り込みを始める（非同期）。shared_ptr で持っている状態で呼ぶ。
   *  大きさ・fps・画素の形式は open() の設定から決める。 */
  void startCapture(ScreenRecorder::Config config);

  /** 取り込みを止める。以後に届いたフレームは捨てる。 */
  void stopCapture();

  /** 画素の付いたフレームが 1 枚でも届いたか。 */
  bool hasReceivedFrame() const noexcept { return receivedFrame.load(); }

  void setStartTime(double hostSecs);
  void writeAudio(const juce::AudioBuffer<float> &chunk, double hostSecs);
  void fillVideoUpTo(double hostSecs);

  int64_t lastVideoSlot() const;

  /** 映像を slot まで延ばしてから、ファイルを閉じる。 */
  void finish(int64_t slot);

  const juce::File &getOutputFile() const noexcept {
    return muxSettings.outputFile;
  }

private:
  void handleFrame(CMSampleBufferRef sampleBuffer, double hostSecs);

  FFmpegMuxer::Settings muxSettings;
  ScreenRecorder recorder;
  FFmpegMuxer muxer;
  juce::CriticalSection muxerLock; ///< 取り込みのキューと音声ポンプの排他
  std::atomic<bool> receivedFrame{false};
  std::atomic<bool> accepting{false};
};
