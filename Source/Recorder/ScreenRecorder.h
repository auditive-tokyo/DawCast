#pragma once
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <cstdint>
#include <functional>
#include <juce_core/juce_core.h>
#include <string>
#include <vector>

/**
 * Application モード用のアプリ指定。
 * bundleID が非空なら bundleID 優先。空なら pid を使う。
 */
struct ScreenRecorderApplicationTarget {
  std::string bundleID; ///< 例: "com.ableton.live", "com.apple.logic10"
  int pid = 0;          ///< bundleID が空の場合に使用
};

/**
 * CustomRegion モード用の矩形（ディスプレイ座標、pt 単位）。
 */
struct ScreenRecorderRegionTarget {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

/** 画面に出ているウィンドウ 1 つ分の情報（listWindows() の結果）。 */
struct ScreenRecorderWindowInfo {
  uint32_t windowID = 0; ///< CGWindowID。ウィンドウを開き直すと変わる
  std::string appName;
  std::string bundleID;
  std::string title;
  int pixelWidth = 0; ///< 画素数（Retina なら見た目の大きさ × 2）
  int pixelHeight = 0;
};

/**
 * ScreenRecorder
 *
 * ScreenCaptureKit を使って画面を録画する。
 * macOS 12.3+ / arm64 専用。実装は ScreenRecorder.mm（Objective-C++ / ARC）。
 *
 * キャプチャしたフレームは FrameCallback で通知する。
 * RecorderApp が callback を FFmpegMuxer::writeVideoFrame() に接続する。
 *
 * 注意: startRecording() は非同期。SCShareableContent の権限取得が完了するまで
 *       isRecording() は false を返す。
 */
class ScreenRecorder {
public:
  using ApplicationTarget = ScreenRecorderApplicationTarget;
  using RegionTarget = ScreenRecorderRegionTarget;
  using WindowInfo = ScreenRecorderWindowInfo;

  /**
   * キャプチャ対象の種類。
   * IPC の start コマンドの "captureMode" フィールドに対応する。
   */
  enum class CaptureMode {
    /**
     * メインディスプレイ全体。デフォルト。
     * IPC: "display"
     */
    EntireDisplay,

    /**
     * 指定アプリケーション（+ そのプロセス内プラグインウィンドウ）のみ。
     * DAW を PID またはバンドル ID で指定する。
     * IPC: "application"
     */
    Application,

    /**
     * ユーザー指定の矩形領域。
     * SCStreamConfiguration.sourceRect に CGRect
     * を渡してトリミング（macOS 14.2+）。 IPC: "region" （未実装 — RecorderApp
     * の UI 選択フロー完成後に対応予定）
     */
    CustomRegion,

    /**
     * ウィンドウ 1 つだけ。ほかのウィンドウが上に重なっていても、
     * そのウィンドウの中身だけが撮れる。複数画面の録画で使う。
     */
    Window,
  };

  /** startRecording() の設定。width / height は出力の画素数。 */
  struct Config {
    CaptureMode mode = CaptureMode::EntireDisplay;
    int fps = 60;
    int width = 0;  ///< 0 = キャプチャ解像度をそのまま使用
    int height = 0; ///< 0 = キャプチャ解像度をそのまま使用
    OSType pixelFormat = kCVPixelFormatType_32BGRA;
    ApplicationTarget appTarget; ///< Application モード用
    RegionTarget region;         ///< CustomRegion モード用
    uint32_t windowID = 0;       ///< Window モード用
  };

  /**
   * フレームコールバック。
   * ScreenCaptureKit のキャプチャスレッド（非リアルタイム）から呼ばれる。
   * sampleBuffer の lifetime はコールバック内のみ保証。保持する場合は CFRetain
   * する。
   */
  using FrameCallback = std::function<void(CMSampleBufferRef sampleBuffer,
                                           double timestampSeconds)>;

  ScreenRecorder();
  ~ScreenRecorder();

  /**
   * フレーム受信コールバックを設定する。startRecording() より前に呼ぶこと。
   */
  void setFrameCallback(FrameCallback callback);

  /** 録画を開始する。非同期で、失敗したときはログに書く。 */
  void startRecording(const Config &config);

  void stopRecording();

  bool isRecording() const noexcept;

  /**
   * Screen Recording の TCC 権限があるかチェックする。
   * 権限がない場合は macOS の許可ダイアログ（または System Settings
   * へ誘導）を出す。 YES = 既に権限あり。NO = ダイアログを出した（=今回の REC
   * はキャンセル、再試行が必要）。
   */
  static bool hasScreenRecordingPermission() noexcept;

  /**
   * 範囲選択 UI（RegionSelectorWindow）を出す画面の backingScaleFactor。
   * Retina / HiDPI なら 2.0、等倍なら 1.0。
   * 範囲はポイント単位で選ばれるので、これを掛けると画素数になる。
   */
  static double regionScreenScaleFactor() noexcept;

  /**
   * 全画面 / アプリのキャプチャで使うディスプレイ（メインディスプレイ）の画素数。
   * HiDPI なら見た目の解像度 × 倍率（例: 2560×1080 の HiDPI なら 5120×2160）。
   * 取れなかったときは false。
   */
  static bool captureDisplayPixelSize(int &width, int &height) noexcept;

  /**
   * 画面に出ているウィンドウの一覧を取る（ほかのアプリのものも含む）。
   * 非同期。callback は任意のスレッドから呼ばれる。取れなかったときは空。
   */
  static void
  listWindows(std::function<void(std::vector<WindowInfo>)> callback);

private:
  // ScreenCaptureKit の非同期の処理が、このオブジェクトの破棄後に終わることが
  // あるので、処理の側も Impl を共有して持つ。
  struct Impl;
  std::shared_ptr<Impl> impl;

  static void beginStream(const std::shared_ptr<Impl> &state,
                          void *shareableContent, const Config &config);
  static void stopStream(const std::shared_ptr<Impl> &state);

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ScreenRecorder)
};
