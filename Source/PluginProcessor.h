#pragma once
#include "DSP/AudioRingBuffer.h"
#include "DSP/IPCClient.h"
#include "DSP/RecorderAppLauncher.h"
#include <atomic>
#include <juce_audio_processors/juce_audio_processors.h>
#include <vector>

class DawCastProcessor : public juce::AudioProcessor, private juce::Timer {
public:
  DawCastProcessor();
  ~DawCastProcessor() override;

  void prepareToPlay(double sampleRate, int samplesPerBlock) override;
  void releaseResources() override;

  using juce::AudioProcessor::processBlock;
  void processBlock(juce::AudioBuffer<float> &, juce::MidiBuffer &) override;

  juce::AudioProcessorEditor *createEditor() override;
  bool hasEditor() const override { return true; }

  const juce::String getName() const override { return JucePlugin_Name; } // NOSONAR - base class signature requires const return type

  bool acceptsMidi() const override { return false; }
  bool producesMidi() const override { return false; }
  bool isMidiEffect() const override { return false; }
  double getTailLengthSeconds() const override { return 0.0; }

  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override { /* single preset – no-op */ }
  const juce::String getProgramName(int) override { return {}; } // NOSONAR - base class signature requires const return type
  void changeProgramName(int, const juce::String &) override { /* single preset – no-op */ }

  void getStateInformation(juce::MemoryBlock &destData) override;
  void setStateInformation(const void *data, int sizeInBytes) override;

  // ─── Editor から呼ばれる録画制御 ─────────────────────────────
  void startRecording(const IPCClient::StartParams &params);
  void stopRecording();

  bool isRecording() const noexcept { return recordingActive.load(); }
  bool isRecorderReady() const noexcept { return recorderReady.load(); }

  /** 録画開始時刻（juce::Time::currentTimeMillis()）。0 = 未録画。 */
  juce::int64 getRecordingStartTime() const noexcept {
    return recordingStartMs.load();
  }

  double getCurrentSampleRate() const noexcept { return currentSampleRate; }

  IPCClient &getIPCClient() noexcept { return ipcClient; }

  juce::String getOutputPath() const { return outputPath; }
  void setOutputPath(const juce::String &path) { outputPath = path; }

  /** キャプチャモード ("display" / "application" / "region") */
  juce::String getCaptureMode() const { return captureMode; }
  void setCaptureMode(const juce::String &mode) { captureMode = mode; }

  bool getUseProRes() const noexcept { return useProRes; }
  void setUseProRes(bool v) noexcept { useProRes = v; }

  /** 音を PCM 24-bit（無圧縮、.mov）で書く。false = AAC 320 kbps */
  bool getPcmAudio() const noexcept { return pcmAudio; }
  void setPcmAudio(bool v) noexcept { pcmAudio = v; }

  /** 4K (3840x2160) 出力。false = HD (1920x1080) */
  bool getResolution4K() const noexcept { return resolution4K; }
  void setResolution4K(bool v) noexcept { resolution4K = v; }

  // ─── 追加で録画するウィンドウ ─────────────────────────────────
  static constexpr int kMaxExtraWindows = 5;

  /** 録画アプリから受け取った、開いているウィンドウと録画できる量。 */
  struct WindowList {
    std::vector<IPCClient::WindowSource> windows;
    juce::String error;       ///< 一覧を取れなかった理由
    bool supported = false;   ///< ProRes の専用回路があるか
    double mainPixels = 0.0;  ///< 全画面 / DAW の画素数
    double windowPixelBudget = 0.0; ///< 追加のウィンドウに使える画素数の合計
    double bytesPerPixel = 0.0;
    double freeBytes = 0.0;
  };

  /** 録画アプリに一覧を頼む。接続していない・録画中なら false。 */
  bool requestWindowList();
  WindowList getWindowList() const;
  /** 一覧が届くたびに増える。0 = まだ届いていない。 */
  int getWindowListRevision() const noexcept { return windowListRevision.load(); }

  std::vector<IPCClient::WindowSource> getSelectedWindows() const;
  void setSelectedWindows(std::vector<IPCClient::WindowSource> windows);

  /** 録画を始めたとき、開いていなかったウィンドウの数。 */
  int getMissingWindowCount() const noexcept { return missingWindows.load(); }

  /** ホストアプリ（DAW）の Bundle ID を返す。取得できない場合は空文字列。 */
  static juce::String getHostBundleID() noexcept;

private:
  AudioRingBuffer ringBuffer;
  IPCClient ipcClient;
  RecorderAppLauncher launcher;

  double currentSampleRate = 44100.0;
  std::atomic<bool> recordingActive{false};
  std::atomic<bool> recorderReady{false};
  std::atomic<juce::int64> recordingStartMs{0};
  juce::String outputPath;
  juce::String captureMode{"display"};
  bool useProRes{false};
  bool pcmAudio{false};
  bool resolution4K{false};

  void handleStatus(const juce::String &json);
  void receiveWindowList(const juce::var &status);
  /** 画面・保存先・解像度の設定を入れた StartParams を作る。 */
  IPCClient::StartParams withCurrentSettings(IPCClient::StartParams params) const;

  juce::CriticalSection windowLock; ///< windowList と selectedWindows を守る
  WindowList windowList;
  std::vector<IPCClient::WindowSource> selectedWindows;
  std::atomic<int> windowListRevision{0};
  std::atomic<int> missingWindows{0};

  // ── Recorder 自動再起動用 Timer ───────────────────────────
  // "disconnected" ステータス受信時にシングルショットで起動し、
  // Recorder を再起動して IPC を再接続する。
  void timerCallback() override;

  /** 録画アプリの待ち受けが始まるまで、0.5 秒ごとに接続を試す。 */
  void connectWhenReady(int port, int attemptsLeft);
  static constexpr int kConnectAttempts = 40; ///< 20 秒
  std::atomic<bool> relaunchScheduled{false};

  // ── ダングリング防止 ─────────────────────────────────────
  // デストラクタで false にセットし、callAfterDelay 等の遅延ラムダが
  // 破棄済みの this を参照しないようにする。
  std::shared_ptr<std::atomic<bool>> alive{
      std::make_shared<std::atomic<bool>>(true)};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DawCastProcessor)
};
