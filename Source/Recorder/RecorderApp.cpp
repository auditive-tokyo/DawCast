#include "RecorderApp.h"
#include "../SharedAudio.h"
#include "AudioReceiver.h"
#include "FFmpegMuxer.h"
#include "IPCServer.h"
#include "OutputManager.h"
#include "RecordingBorderWindow.h"
#include "RegionSelectorWindow.h"
#include "ScreenRecorder.h"

#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <algorithm>
#include <cmath>

// ─── 音声ポンプスレッド ────────────────────────────────────────────
// AudioReceiver をポーリングして FFmpegMuxer に流す専用スレッド。

struct RecorderApp::AudioPumpThread : public juce::Thread {
  AudioPumpThread(AudioReceiver &ar, FFmpegMuxer &fm,
                  juce::CriticalSection &lock, double firstSecs, double sr)
      : juce::Thread("DawCast Audio Pump"), receiver(ar), muxer(fm),
        muxerLock(lock), firstSampleSecs(firstSecs), sampleRate(sr) {}

  void run() override {
    juce::AudioBuffer<float> buf(DawCastShm::kNumChannels, 1024);
    int64_t samplesRead = 0; // open() 後に読み出した累積サンプル数

    while (!threadShouldExit()) {
      const int got = receiver.read(buf, 1024);
      if (got > 0) {
        // このチャンクの先頭サンプルの時刻 = 最初のサンプルの時刻 + 読んだ数 / sr。
        // 映像のタイムスタンプと同じ時計（mach_absolute_time）なので直接比べられる。
        const double chunkHostTimeSecs =
            firstSampleSecs + static_cast<double>(samplesRead) / sampleRate;
        samplesRead += got;

        juce::AudioBuffer<float> chunk(buf.getArrayOfWritePointers(),
                                       DawCastShm::kNumChannels, got);
        juce::ScopedLock sl(muxerLock);
        muxer.writeAudioSamples(chunk, chunkHostTimeSecs);
      } else {
        juce::Thread::sleep(5);
      }
    }
  }

  AudioReceiver &receiver;
  FFmpegMuxer &muxer;
  juce::CriticalSection &muxerLock;
  double firstSampleSecs; // 最初に読むサンプルの時刻（mach_absolute_time の秒）
  double sampleRate;
};

// ─── RecorderApp ──────────────────────────────────────────────────

RecorderApp::RecorderApp() = default;
RecorderApp::~RecorderApp() = default;

void RecorderApp::initialise(const juce::String &commandLine) {
  // 起動引数 --port <n> をパース。
  // Plugin が空きポートを取得して渡すため、
  // VST3 と AU を同時にロードしてもポートが衝突しない。
  // ログを ~/Library/Logs/DawCast/DawCastRecorder.log に書く。
  // 録画アプリはプラグインから起動されるため、標準エラーはどこにも残らない。
  fileLogger.reset(juce::FileLogger::createDefaultAppLogger(
      "DawCast", "DawCastRecorder.log",
      "DawCastRecorder " + getApplicationVersion(), 512 * 1024));
  juce::Logger::setCurrentLogger(fileLogger.get());

  int ipcPort = 9527; // フォールバック
  {
    auto tokens = juce::StringArray::fromTokens(commandLine, " ", "\"");
    const int idx = tokens.indexOf("--port");
    if (idx >= 0 && idx + 1 < tokens.size())
      ipcPort = tokens[idx + 1].getIntValue();
  }

  ipcServer = std::make_unique<IPCServer>();
  screenRecorder = std::make_unique<ScreenRecorder>();
  audioReceiver = std::make_unique<AudioReceiver>();
  ffmpegMuxer = std::make_unique<FFmpegMuxer>();
  outputManager = std::make_unique<OutputManager>();
  regionSelector = std::make_unique<RegionSelectorWindow>();
  recordingBorder = std::make_unique<RecordingBorderWindow>();

  // ── フレームコールバック: ScreenCaptureKit → FFmpegMuxer ──────
  // ScreenRecorder.mm 側で SCStreamFrameInfoStatus をチェックし、
  // Blank / Suspended / Started 等の無効フレームは既に除外済み。
  screenRecorder->setFrameCallback([this](CMSampleBufferRef sampleBuffer,
                                          double ts) {
    CVPixelBufferRef pixbuf = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!pixbuf) {
      // 画面に変化がない（SCFrameStatusIdle）。前のフレームを複製して 60fps を保つ
      juce::ScopedLock sl(muxerLock);
      ffmpegMuxer->repeatLastVideoFrame(ts);
      return;
    }

    CVPixelBufferLockBaseAddress(pixbuf, kCVPixelBufferLock_ReadOnly);

    const auto *data =
        static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(pixbuf));
    const auto stride = static_cast<int>(CVPixelBufferGetBytesPerRow(pixbuf));
    const auto srcW = static_cast<int>(CVPixelBufferGetWidth(pixbuf));
    const auto srcH = static_cast<int>(CVPixelBufferGetHeight(pixbuf));

    {
      juce::ScopedLock sl(muxerLock);
      ffmpegMuxer->writeVideoFrame(data, stride, srcW, srcH, ts);
    }

    CVPixelBufferUnlockBaseAddress(pixbuf, kCVPixelBufferLock_ReadOnly);
  });

  // ── IPC コマンドコールバック ──────────────────────────────────
  // IPC 受信スレッドからメッセージスレッドへデリゲート
  ipcServer->setCommandCallback([this](const juce::String &json) {
    juce::MessageManager::callAsync([this, json] { handleCommand(json); });
  });

  // Plugin 切断時 = DAW 終了 → Recorder も自己終了する。
  // 「"quit"コマンドを受ける前にソケットが閉じた」際のフォールバック。
  // callAsync でメッセージスレッドから呼ぶ。
  ipcServer->setDisconnectCallback([this] {
    juce::MessageManager::callAsync([this] { systemRequestedQuit(); });
  });

  ipcServer->start(ipcPort);

  DBG("DawCastRecorder: IPCServer listening on port " + juce::String(ipcPort));
}

void RecorderApp::shutdown() {
  if (recordingActive.load())
    stopCapture();

  if (ipcServer)
    ipcServer->stop();

  juce::Logger::setCurrentLogger(nullptr);
  fileLogger.reset();
}

void RecorderApp::systemRequestedQuit() { quit(); }

// ─── コマンドハンドラ（メッセージスレッド） ───────────────────────

void RecorderApp::handleCommand(const juce::String &jsonStr) {
  const juce::var parsed = juce::JSON::parse(jsonStr);
  if (!parsed.isObject())
    return;

  const juce::String cmd = parsed["cmd"].toString();

  if (cmd == "start" && !recordingActive.load())
    startCapture(parsed);
  else if (cmd == "stop" && recordingActive.load())
    stopCapture();
  else if (cmd == "quit")
    quit(); // プラグイン(DAW)が終了する際にプロセスを正常終了させる
}

void RecorderApp::startCapture(const juce::var &json) {
  if (const juce::String modeStr = json["captureMode"].toString(); modeStr == "region") {
    // 矩形選択 UI を表示し、完了後に beginCapture() を呼ぶ（非同期）
    regionSelector->show([this, json](int rx, int ry, int rw, int rh) {
      if (rw <= 0 || rh <= 0) {
        // キャンセル: Plugin 側に通知してタイマーをリセットさせる
        ipcServer->sendStatus(R"({"status":"cancelled"})");
        return;
      }
      beginCapture(json, rx, ry, rw, rh);
    });
    return; // 非同期 → show() 完了コールバックから beginCapture() を呼ぶ
  }

  beginCapture(json, 0, 0, 0, 0);
}

void RecorderApp::beginCapture(const juce::var &json, int regionX, int regionY,
                               int regionW, int regionH) {
  // ── Screen Recording 権限の事前チェック ────────────────────────
  // CGPreflightScreenCaptureAccess() は同期・高速。権限なしのまま SCK
  // を起動すると 音声だけの MP4
  // が作成されてしまうため、ここで早期リターンする。
  if (!ScreenRecorder::hasScreenRecordingPermission()) {
    ipcServer->sendStatus(
        R"({"status":"error","reason":"screen_recording_permission_denied"})");
    return;
  }

  // ── JSON からパラメータ取得 ────────────────────────────────────
  const auto sampleRate = static_cast<double>(json["sampleRate"]);
  const juce::String modeStr = json["captureMode"].toString(); // NOSONAR - used across multiple branches
  const auto useProRes = static_cast<bool>(json["useProRes"]);
  const auto pcmAudio = static_cast<bool>(json["pcmAudio"]);

  ScreenRecorder::CaptureMode mode = ScreenRecorder::CaptureMode::EntireDisplay;
  ScreenRecorder::ApplicationTarget appTarget;
  ScreenRecorder::RegionTarget region;

  if (modeStr == "application") {
    mode = ScreenRecorder::CaptureMode::Application;
    appTarget.bundleID = json["applicationBundleId"].toString().toStdString();
  } else if (modeStr == "region") {
    mode = ScreenRecorder::CaptureMode::CustomRegion;
    // startCapture() から渡された選択座標を使う（JSON の regionX/Y/W/H は無視）
    region.x = regionX;
    region.y = regionY;
    region.width = regionW;
    region.height = regionH;
  }

  // 出力解像度を決める。
  // - region モード: 選択範囲を画素数に直したサイズ。選択範囲はポイント単位なので、
  //   Retina / HiDPI（倍率 2）では 2 倍する。
  // - 全画面 / アプリ: ディスプレイの縦横比を保ったまま、プラグインで選んだ
  //   解像度（HD / 4K）の枠に収まる大きさ。16:9 でないディスプレイ
  //   （ウルトラワイドなど）でも、押し込んで縦横比を崩したり、余白を足したり
  //   しない（例: 5120×2160 のディスプレイで 4K → 3840×1620）。
  // どちらも、キャプチャにも同じサイズを渡す（縮小は ScreenCaptureKit が GPU で行い、
  // swscale は色の変換だけになる）。
  const bool useRegion = modeStr == "region" && regionW > 0 && regionH > 0;
  const auto toEven = [](double pixels) {
    // H.264 (yuv420p) は奇数サイズを受け付けないため偶数に切り下げる
    return std::max(2, static_cast<int>(std::lround(pixels)) & ~1);
  };
  const auto requestedW = static_cast<int>(json["outputWidth"]);
  const auto requestedH = static_cast<int>(json["outputHeight"]);
  const int boxW = requestedW > 0 ? requestedW : 1920;
  const int boxH = requestedH > 0 ? requestedH : 1080;
  int kOutputWidth = boxW;
  int kOutputHeight = boxH;
  if (useRegion) {
    const double regionScale = ScreenRecorder::regionScreenScaleFactor();
    kOutputWidth = toEven(regionW * regionScale);
    kOutputHeight = toEven(regionH * regionScale);
  } else if (int dispW = 0, dispH = 0;
             ScreenRecorder::captureDisplayPixelSize(dispW, dispH)) {
    const double fit = std::min(static_cast<double>(boxW) / dispW,
                                static_cast<double>(boxH) / dispH);
    kOutputWidth = toEven(dispW * fit);
    kOutputHeight = toEven(dispH * fit);
  }
  constexpr int kOutputFps = 60;

  // ── 保存先ディレクトリ（プラグインから指定された場合は上書き） ────────
  if (const juce::String outputPath = json["outputPath"].toString(); outputPath.isNotEmpty())
    outputManager->setOutputDirectory(juce::File(outputPath));

  // ── 出力ファイルパスを確定 ─────────────────────────────────────
  // PCM は mp4 に入れられないので .mov にする
  currentOutputFile = outputManager->generateOutputFile(useProRes || pcmAudio);

  // ── FFmpegMuxer を開く ─────────────────────────────────────────
  {
    FFmpegMuxer::Settings muxSettings;
    muxSettings.outputFile = currentOutputFile;
    muxSettings.sampleRate = sampleRate > 0.0 ? sampleRate : 48000.0;
    muxSettings.numChannels = DawCastShm::kNumChannels;
    muxSettings.width = kOutputWidth;
    muxSettings.height = kOutputHeight;
    muxSettings.fps = kOutputFps;
    muxSettings.useProRes = useProRes;
    muxSettings.pcmAudio = pcmAudio;

    juce::ScopedLock sl(muxerLock);
    if (!ffmpegMuxer->open(muxSettings)) {
      ipcServer->sendStatus(
          R"({"status":"error","reason":"muxer open failed"})");
      return;
    }
  }

  // ── AudioReceiver を開く ───────────────────────────────────────
  if (!audioReceiver->open(juce::String(DawCastShm::kName))) {
    juce::ScopedLock sl(muxerLock);
    ffmpegMuxer->close();
    ipcServer->sendStatus(
        R"({"status":"error","reason":"shared memory open failed"})");
    return;
  }

  // ── 音声ポンプスレッド起動 ─────────────────────────────────────
  // 最初に読むサンプルの時刻（open() した時刻）を渡す。
  const double firstSampleSecs = audioReceiver->firstSampleHostSecs();
  audioPump = std::make_unique<AudioPumpThread>(
      *audioReceiver, *ffmpegMuxer, muxerLock, firstSampleSecs, sampleRate);
  audioPump->startThread();

  // ── ScreenRecorder 起動 ────────────────────────────────────────
  // 出力と同じサイズで取り込む（上の「出力解像度を決める」を参照）。
  if (!screenRecorder->startRecording(mode, kOutputFps, kOutputWidth,
                                      kOutputHeight, appTarget, region)) {
    audioPump->stopThread(1000);
    audioPump.reset();
    audioReceiver->close();
    {
      juce::ScopedLock sl(muxerLock);
      ffmpegMuxer->close();
    }
    ipcServer->sendStatus(
        R"({"status":"error","reason":"screen recording failed"})");
    return;
  }

  recordingActive = true;
  // region モード時のみ録画中の枠インジケータを表示する
  if (modeStr == "region" && regionW > 0 && regionH > 0 && recordingBorder)
    recordingBorder->show(regionX, regionY, regionW, regionH);
  ipcServer->sendStatus(R"({"status":"recording"})");
  DBG("DawCastRecorder: recording started → " +
      currentOutputFile.getFullPathName());
}

void RecorderApp::stopCapture() {
  recordingActive = false;

  // 録画枠インジケータを先に隠す
  if (recordingBorder)
    recordingBorder->hide();

  // フレーム callback が以後呼ばれないよう先に停止
  if (screenRecorder)
    screenRecorder->stopRecording();

  // 音声ポンプ停止（最後のサンプルを書き終えるまで待つ）
  if (audioPump) {
    audioPump->stopThread(2000);
    audioPump.reset();
  }

  // AudioReceiver を閉じる
  if (audioReceiver)
    audioReceiver->close();

  // Muxer をフラッシュして trailer を書き出す
  {
    juce::ScopedLock sl(muxerLock);
    if (ffmpegMuxer)
      ffmpegMuxer->close();
  }

  // 完了通知: {"status":"done","path":"..."} をプラグインへ返す
  if (ipcServer) {
    juce::DynamicObject::Ptr obj(new juce::DynamicObject());
    obj->setProperty("status", juce::var(juce::String("done")));
    obj->setProperty("path", juce::var(currentOutputFile.getFullPathName()));
    ipcServer->sendStatus(juce::JSON::toString(juce::var(obj.get())));
  }

  DBG("DawCastRecorder: recording stopped → " +
      currentOutputFile.getFullPathName());
}
