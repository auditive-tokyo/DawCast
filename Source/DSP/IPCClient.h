#pragma once
#include <functional>
#include <juce_core/juce_core.h>
#include <vector>

/**
 * IPCClient
 *
 * 録画アプリ（DawCastRecorder）への JUCE IPC 通信を担当する。
 * localhost:9527 で待ち受ける IPCServer に TCP で接続し、JSON
 * メッセージを送受信する。
 *
 * スレッド安全性: connect() / disconnect() / sendStart() / sendStop() は
 * 任意のスレッドから呼び出し可能。
 */
class IPCClient {
public:
  /**
   * start コマンドのパラメータ。
   * captureMode は ScreenRecorder::CaptureMode に対応する文字列表現:
   *   "display"     — メインディスプレイ全体
   *   "application" — 指定アプリのウィンドウのみ
   *   "region"      — ユーザー指定の矩形領域（RecorderApp 統合後に対応）
   */
  /** 追加で録画するウィンドウ 1 つ分。 */
  struct WindowSource {
    juce::int64 id = 0; ///< CGWindowID。ウィンドウを開き直すと変わる
    juce::String app;
    juce::String bundleId;
    juce::String title;
    int width = 0; ///< 録画するときの画素数
    int height = 0;

    double pixels() const noexcept {
      return static_cast<double>(width) * height;
    }
    juce::String label() const {
      return title.isNotEmpty() ? title + "  -  " + app : app;
    }
  };

  struct StartParams {
    double sampleRate = 48000.0;
    juce::String shmName; // 音声の共有メモリの名前
    juce::String captureMode =
        "display"; // "display" | "application" | "region"
    juce::String
        applicationBundleId; // Application モード用 (例: "com.ableton.live")
    int regionX = 0;
    int regionY = 0;
    int regionWidth = 0;
    int regionHeight = 0; // Region モード用
    juce::String outputPath; // 出力ディレクトリ（空 = Recorder デフォルト使用）
    bool useProRes = false; // false = H.264, true = ProRes（.mov）
    bool pcmAudio = false;  // false = AAC 320 kbps, true = PCM 24-bit（.mov）
    int outputWidth = 0;    // 0 = Recorder デフォルト (1920)
    int outputHeight = 0;   // 0 = Recorder デフォルト (1080)
    std::vector<WindowSource> windows; // 別ファイルに録画するウィンドウ
  };

  /** 録画アプリからのステータス通知 JSON を受け取るコールバック。
   *  例: {"status":"recording"} / {"status":"done","path":"/Movies/..."} */
  using StatusCallback = std::function<void(const juce::String &jsonStatus)>;

  /** Recorder との IPC 接続が失われた際のコールバック。
   *  IPC スレッドから呼ばれるため MessageManager::callAsync 経由で使うこと。 */
  using DisconnectCallback = std::function<void()>;

  IPCClient();
  ~IPCClient();

  /** localhost:指定ポートへの接続を試みる。2 秒タイムアウト。 */
  bool connect(int port);

  void disconnect();
  bool isConnected() const noexcept;

  /** start コマンドを JSON で送信する。 */
  void sendStart(const StartParams &params);

  /** 開いているウィンドウの一覧を頼む。返事は {"status":"windows",...}。
   *  captureMode、outputPath、outputWidth / Height から、録画できる量も計算される。 */
  void sendListWindows(const StartParams &params);

  /** {"cmd":"stop"} を送信する。 */
  void sendStop();

  /** {"cmd":"quit"} を送信する。Recorder プロセスを正常終了させる。 */
  void sendQuit();

  /** 録画アプリからのステータス通知コールバックを設定する。 */
  void setStatusCallback(StatusCallback callback);

  /** IPC 接続失殌時コールバックを設定する。 */
  void setDisconnectCallback(DisconnectCallback callback);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(IPCClient)
};
