#pragma once
#include "ScreenRecorder.h"
#include <atomic>
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <vector>

class IPCServer;
class AudioReceiver;
class CaptureTrack;
class AudioFileTrack;
class OutputManager;
class RegionSelectorWindow;
class RecordingBorderWindow;

/**
 * RecorderApp
 *
 * DawCastRecorder のメインアプリケーションクラス。
 * - バックグラウンドで動作（Dock アイコン不要）
 * - IPCServer を起動してプラグインからの指示を待ち受ける
 * - 画面ごとの CaptureTrack（取り込みと書き出しの組）と AudioReceiver を管理する
 */
class RecorderApp : public juce::JUCEApplication {
public:
  RecorderApp();
  ~RecorderApp() override;

  const juce::String getApplicationName() override { return "DawCastRecorder"; }    // NOSONAR - must match JUCE base class signature
  const juce::String getApplicationVersion() override { return DAWCAST_VERSION_STRING; }           // NOSONAR - must match JUCE base class signature
  // プラグイン 1 つにつき 1 つ起動する（RecorderAppLauncher の open -n）
  bool moreThanOneInstanceAllowed() override { return true; }

  void initialise(const juce::String &commandLine) override;
  void shutdown() override;
  void systemRequestedQuit() override;

private:
  /** IPC コマンドを処理する（メッセージスレッドで呼ばれる）。 */
  void handleCommand(const juce::String &jsonStr);

  /** IPC "start" コマンドのエントリポイント。
   *  captureMode=="region" なら範囲を選ばせ、追加のウィンドウがあれば探してから、
   *  beginCapture() を呼ぶ（どちらも非同期）。 */
  void startCapture(const juce::var &json);

  /** 録画するウィンドウを探してから beginCapture() を呼ぶ。 */
  void resolveWindows(const juce::var &json,
                      ScreenRecorder::RegionTarget region);

  /** 録画を始める。region は範囲指定モードのときだけ大きさを持つ。 */
  void beginCapture(const juce::var &json, ScreenRecorder::RegionTarget region,
                    const std::vector<ScreenRecorder::WindowInfo> &windows);

  void stopCapture();

  /** 画面ごとの組を作り、出力ファイルを開く。 */
  bool openTracks(const juce::var &json,
                  const ScreenRecorder::RegionTarget &region,
                  const std::vector<ScreenRecorder::WindowInfo> &windows);

  /** 全ファイルの長さを揃えて閉じる。deleteFiles は開始に失敗したとき用。 */
  void closeTracks(bool deleteFiles);

  /** IPC "listWindows" コマンド。開いているウィンドウと、録画できる量を返す。 */
  void listWindows(const juce::var &json);
  void sendWindowList(const std::vector<ScreenRecorder::WindowInfo> &windows,
                      juce::Point<int> mainSize, const juce::File &directory);

  // ─── コンポーネント ───────────────────────────────────────────
  std::unique_ptr<IPCServer> ipcServer;
  std::unique_ptr<AudioReceiver> audioReceiver;
  std::unique_ptr<OutputManager> outputManager;
  std::unique_ptr<RegionSelectorWindow> regionSelector;
  std::unique_ptr<RecordingBorderWindow> recordingBorder;
  std::unique_ptr<juce::FileLogger> fileLogger;

  // ─── 画面ごとの組（録画中だけ。先頭が全画面 / DAW / 範囲指定） ──
  using CaptureTracks = std::vector<std::shared_ptr<CaptureTrack>>;
  CaptureTracks tracks;
  std::shared_ptr<AudioFileTrack> audioFile; ///< 複数画面のときだけ。音はここに書く

  // ─── 音声ポンプスレッド ───────────────────────────────────────
  struct AudioPumpThread;
  std::unique_ptr<AudioPumpThread> audioPump;

  // ─── 状態 ─────────────────────────────────────────────────────
  std::atomic<bool> recordingActive{false};
  bool startPending = false;  ///< 範囲の選択中など、録画が始まる前
  bool cancelPending = false; ///< その間に stop を受け取った
  juce::File currentOutput;   ///< 書き出したファイル。複数画面ならフォルダ

  // ─── 録画できる量の測定結果（budgetLock で守る） ──────────────
  juce::CriticalSection budgetLock;
  double encodePixelsPerSecond = -1.0; ///< 負 = まだ測っていない、0 = 専用回路なし
  double writeBytesPerSecond = 0.0;
  juce::File measuredDirectory;
  juce::ThreadPool budgetPool{1}; ///< 測定用。終了時に待てるようにする

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RecorderApp)
};
