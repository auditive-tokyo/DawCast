#include "RecorderApp.h"
#include "../SharedAudio.h"
#include "AudioFileTrack.h"
#include "AudioReceiver.h"
#include "CaptureBudget.h"
#include "CaptureTrack.h"
#include "IPCServer.h"
#include "OutputManager.h"
#include "RecordingBorderWindow.h"
#include "RegionSelectorWindow.h"
#include "ScreenRecorder.h"

#include <algorithm>
#include <cmath>
#include <optional>

// ─── 音声ポンプスレッド ────────────────────────────────────────────
// AudioReceiver をポーリングして、すべての画面のファイルに同じ音を流す専用スレッド。
// 録画の開始時刻を決めるのと、動きのない画面のコマを埋めるのも、ここで行う。

struct RecorderApp::AudioPumpThread : public juce::Thread {
  AudioPumpThread(AudioReceiver &ar, CaptureTracks tracksIn,
                  std::shared_ptr<AudioFileTrack> audioFileIn, double sr)
      : juce::Thread("DawCast Audio Pump"), receiver(ar),
        tracks(std::move(tracksIn)), audioFile(std::move(audioFileIn)),
        firstSampleSecs(ar.firstSampleHostSecs()), sampleRate(sr) {}

  void run() override {
    juce::AudioBuffer<float> buf(DawCastShm::kNumChannels, 1024);
    int64_t samplesRead = 0; // open() 後に読み出した累積サンプル数

    while (!threadShouldExit()) {
      updateVideoTimeline();

      const int got = receiver.read(buf, 1024);
      if (got <= 0) {
        juce::Thread::sleep(5);
        continue;
      }
      // このチャンクの先頭サンプルの時刻 = 最初のサンプルの時刻 + 読んだ数 / sr。
      // 映像のタイムスタンプと同じ時計（mach_absolute_time）なので直接比べられる。
      const double chunkHostTimeSecs =
          firstSampleSecs + static_cast<double>(samplesRead) / sampleRate;
      samplesRead += got;

      const juce::AudioBuffer<float> chunk(buf.getArrayOfWritePointers(),
                                           DawCastShm::kNumChannels, got);
      if (audioFile != nullptr)
        audioFile->write(chunk, chunkHostTimeSecs);
      else
        for (const auto &track : tracks)
          track->writeAudio(chunk, chunkHostTimeSecs);
    }
    if (!started) // すぐに止められた録画。開けるファイルにはしておく
      startTracks(AudioReceiver::hostTimeNowSecs());
  }

private:
  void startTracks(double hostSecs) {
    for (const auto &track : tracks)
      track->setStartTime(hostSecs);
    if (audioFile != nullptr)
      audioFile->setStartTime(hostSecs);
    started = true;
  }

  void updateVideoTimeline() {
    const double now = AudioReceiver::hostTimeNowSecs();
    if (!started) {
      // すべての画面に最初の 1 枚が届いた瞬間を、全ファイルの 0 秒にする。
      // 届かない画面（最小化されたウィンドウなど）は、待ちすぎずに黒から始める。
      constexpr double kMaxWaitSecs = 1.5;
      const bool ready =
          std::all_of(tracks.begin(), tracks.end(), [](const auto &track) {
            return track->hasReceivedFrame();
          });
      if (ready || now - firstSampleSecs > kMaxWaitSecs)
        startTracks(now);
      return;
    }
    // 動きのないウィンドウや閉じたウィンドウからは、何も届かない。前のコマで埋める。
    // 届くのが遅れているだけのコマを追い越さないよう、少し前の時刻まで。
    constexpr double kFillDelaySecs = 0.5;
    constexpr double kFillIntervalSecs = 0.1;
    if (now - lastFillSecs < kFillIntervalSecs)
      return;
    lastFillSecs = now;
    for (const auto &track : tracks)
      track->fillVideoUpTo(now - kFillDelaySecs);
  }

  AudioReceiver &receiver;
  CaptureTracks tracks;
  std::shared_ptr<AudioFileTrack> audioFile; // なければ、映像のファイルに音を入れる
  double firstSampleSecs; // 最初に読むサンプルの時刻（mach_absolute_time の秒）
  double sampleRate;
  bool started = false;
  double lastFillSecs = 0.0;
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
  audioReceiver = std::make_unique<AudioReceiver>();
  outputManager = std::make_unique<OutputManager>();
  regionSelector = std::make_unique<RegionSelectorWindow>();
  recordingBorder = std::make_unique<RecordingBorderWindow>();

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

  // つながる前にプラグインが外されると、終了の合図が届かない。
  // プラグインが接続を試す時間（20 秒）を過ぎてもつながっていなければ終了する。
  constexpr int kConnectTimeoutMs = 30000;
  juce::Timer::callAfterDelay(kConnectTimeoutMs, [this] {
    if (ipcServer && !ipcServer->isConnected())
      systemRequestedQuit();
  });

  DBG("DawCastRecorder: IPCServer listening on port " + juce::String(ipcPort));
}

void RecorderApp::shutdown() {
  if (recordingActive.load())
    stopCapture();

  constexpr int kMaxMeasureMs = 5000;
  budgetPool.removeAllJobs(true, kMaxMeasureMs);

  if (ipcServer)
    ipcServer->stop();

  juce::Logger::setCurrentLogger(nullptr);
  fileLogger.reset();
}

void RecorderApp::systemRequestedQuit() { quit(); }

// ─── コマンドハンドラ（メッセージスレッド） ───────────────────────

static void sendError(IPCServer &server, const juce::String &reason) {
  juce::DynamicObject::Ptr obj(new juce::DynamicObject());
  obj->setProperty("status", "error");
  obj->setProperty("reason", reason);
  server.sendStatus(juce::JSON::toString(juce::var(obj.get()), true));
}

void RecorderApp::handleCommand(const juce::String &jsonStr) {
  const juce::var parsed = juce::JSON::parse(jsonStr);
  if (!parsed.isObject())
    return;

  const juce::String cmd = parsed["cmd"].toString();

  if (cmd == "start" && !recordingActive.load() && !startPending) {
    startPending = true;
    cancelPending = false;
    startCapture(parsed);
  } else if (cmd == "stop") {
    if (recordingActive.load())
      stopCapture();
    else if (startPending) // 範囲の選択中など、始まる前に止められた
      cancelPending = true;
  } else if (cmd == "listWindows" && !recordingActive.load()) {
    listWindows(parsed);
  } else if (cmd == "quit") {
    quit(); // プラグイン(DAW)が終了する際にプロセスを正常終了させる
  }
}

void RecorderApp::startCapture(const juce::var &json) {
  if (json["captureMode"].toString() == "region") {
    // 矩形選択 UI を表示し、完了後に録画を始める（非同期）
    regionSelector->show([this, json](int rx, int ry, int rw, int rh) {
      if (rw <= 0 || rh <= 0) {
        // キャンセル: Plugin 側に通知してタイマーをリセットさせる
        startPending = false;
        ipcServer->sendStatus(R"({"status":"cancelled"})");
        return;
      }
      resolveWindows(json, {rx, ry, rw, rh});
    });
    return;
  }
  resolveWindows(json, {});
}

/** プラグインで選んだウィンドウを、今開いているウィンドウの中から探す。
 *  ID はウィンドウを開き直すと変わるので、見つからなければアプリとタイトルで探す。 */
static std::optional<ScreenRecorder::WindowInfo>
findWindow(const std::vector<ScreenRecorder::WindowInfo> &windows,
           const juce::var &wanted,
           const std::vector<ScreenRecorder::WindowInfo> &alreadyFound) {
  const auto wantedID =
      static_cast<uint32_t>(static_cast<juce::int64>(wanted["id"]));
  const std::string bundleID = wanted["bundleId"].toString().toStdString();
  const std::string title = wanted["title"].toString().toStdString();

  // 同じタイトルのウィンドウが 2 つあっても、同じものを 2 回選ばないようにする
  const auto isFree = [&](const auto &w) {
    return std::none_of(
        alreadyFound.begin(), alreadyFound.end(),
        [&](const auto &found) { return found.windowID == w.windowID; });
  };
  auto it = std::find_if(windows.begin(), windows.end(), [&](const auto &w) {
    return w.windowID == wantedID && w.bundleID == bundleID && isFree(w);
  });
  if (it == windows.end())
    it = std::find_if(windows.begin(), windows.end(), [&](const auto &w) {
      return w.bundleID == bundleID && w.title == title && isFree(w);
    });
  if (it == windows.end())
    return std::nullopt;
  return *it;
}

void RecorderApp::resolveWindows(const juce::var &json,
                                 ScreenRecorder::RegionTarget region) {
  const juce::var wanted = json["windows"];
  if (wanted.size() == 0) {
    beginCapture(json, region, {});
    return;
  }

  ScreenRecorder::listWindows([this, json, region, wanted](auto windows) {
    std::vector<ScreenRecorder::WindowInfo> found;
    for (int i = 0; i < wanted.size(); ++i)
      if (const auto window = findWindow(windows, wanted[i], found))
        found.push_back(*window);
      else
        juce::Logger::writeToLog("RecorderApp: window not open, skipped: " +
                                 wanted[i]["title"].toString());
    juce::MessageManager::callAsync(
        [this, json, region, found] { beginCapture(json, region, found); });
  });
}

// ─── 出力の大きさ ─────────────────────────────────────────────────

/** 偶数に切り下げる（yuv420p は奇数の大きさを受け付けない）。 */
static int toEven(double pixels) {
  return std::max(2, static_cast<int>(std::lround(pixels)) & ~1);
}

/** 縦横比を保ったまま枠に収める。枠より小さいときに拡大するかは allowUpscale。 */
static juce::Point<int> fitInside(int width, int height, int boxW, int boxH,
                                  bool allowUpscale) {
  double fit = std::min(static_cast<double>(boxW) / width,
                        static_cast<double>(boxH) / height);
  if (!allowUpscale)
    fit = std::min(fit, 1.0);
  return {toEven(width * fit), toEven(height * fit)};
}

/** いちばん目の画面（全画面 / DAW / 範囲指定）の出力の大きさ。
 *  - 範囲指定: 選択範囲を画素数に直したサイズ。選択範囲はポイント単位なので、
 *    Retina / HiDPI（倍率 2）では 2 倍する。
 *  - 全画面 / DAW: ディスプレイの縦横比を保ったまま、プラグインで選んだ
 *    解像度（HD / 4K）の枠に収まる大きさ。16:9 でないディスプレイ
 *    （ウルトラワイドなど）でも、押し込んで縦横比を崩したり、余白を足したり
 *    しない（例: 5120×2160 のディスプレイで 4K → 3840×1620）。
 *  キャプチャにも同じサイズを渡す（縮小は ScreenCaptureKit が GPU で行う）。 */
static juce::Point<int>
mainOutputSize(const juce::var &json,
               const ScreenRecorder::RegionTarget &region) {
  if (region.width > 0 && region.height > 0) {
    const double scale = ScreenRecorder::regionScreenScaleFactor();
    return {toEven(region.width * scale), toEven(region.height * scale)};
  }
  const auto requestedW = static_cast<int>(json["outputWidth"]);
  const auto requestedH = static_cast<int>(json["outputHeight"]);
  const int boxW = requestedW > 0 ? requestedW : 1920;
  const int boxH = requestedH > 0 ? requestedH : 1080;
  int displayW = 0;
  int displayH = 0;
  if (!ScreenRecorder::captureDisplayPixelSize(displayW, displayH))
    return {boxW, boxH};
  return fitInside(displayW, displayH, boxW, boxH, true);
}

/** ウィンドウの出力の大きさ。画素数のまま。4K を超えるときだけ縮める。 */
static juce::Point<int>
windowOutputSize(const ScreenRecorder::WindowInfo &window) {
  return fitInside(window.pixelWidth, window.pixelHeight, 3840, 2160, false);
}

static juce::String windowLabel(const ScreenRecorder::WindowInfo &window) {
  const juce::String title = juce::String::fromUTF8(window.title.c_str());
  return title.isNotEmpty() ? title
                            : juce::String::fromUTF8(window.appName.c_str());
}

// ─── 録画の開始と停止 ─────────────────────────────────────────────

static constexpr int kOutputFps = 60;

bool RecorderApp::openTracks(
    const juce::var &json, const ScreenRecorder::RegionTarget &region,
    const std::vector<ScreenRecorder::WindowInfo> &windows) {
  const auto sampleRate = static_cast<double>(json["sampleRate"]);
  // 複数画面のときは ProRes 422 LT だけ。H.264 の回路は 4K 1 本でほぼ上限で、
  // 同時に何本も圧縮できない（M4 Pro で測った結果。docs/recording.md を参照）。
  const bool multi = json["windows"].size() > 0;

  FFmpegMuxer::Settings settings;
  settings.sampleRate = sampleRate > 0.0 ? sampleRate : 48000.0;
  settings.numChannels = DawCastShm::kNumChannels;
  settings.fps = kOutputFps;
  settings.useProRes = multi || static_cast<bool>(json["useProRes"]);
  settings.proResLT = multi;
  settings.pcmAudio = static_cast<bool>(json["pcmAudio"]);
  // 複数画面のときは、同じ音を全部の映像に入れず、WAV 1 つに書く。
  // 編集アプリで並べたときに、音が重ならない。
  settings.withAudio = !multi;

  // ── 出力ファイル ───────────────────────────────────────────────
  const juce::String mode = json["captureMode"].toString();
  juce::Array<juce::File> files;
  if (multi) {
    juce::StringArray names;
    names.add(mode == "application" ? "DAW"
                                    : (mode == "region" ? "Region" : "Screen"));
    for (const auto &window : windows)
      names.add(windowLabel(window));
    files = outputManager->generateOutputFiles(names);
  } else {
    // PCM は mp4 に入れられないので .mov にする
    files.add(outputManager->generateOutputFile(settings.useProRes ||
                                                settings.pcmAudio));
  }
  if (files.isEmpty())
    return false;
  currentOutput = multi ? files[0].getParentDirectory() : files[0];

  if (multi) {
    audioFile = std::make_shared<AudioFileTrack>();
    if (!audioFile->open(
            currentOutput.getChildFile(OutputManager::kAudioFileName),
            settings.sampleRate, settings.numChannels))
      return false;
  }

  // ── 画面ごとの組 ───────────────────────────────────────────────
  const auto addTrack = [&](juce::Point<int> size, const juce::File &file) {
    auto track = std::make_shared<CaptureTrack>();
    settings.width = size.x;
    settings.height = size.y;
    settings.outputFile = file;
    if (!track->open(settings))
      return false;
    tracks.push_back(std::move(track));
    return true;
  };

  if (!addTrack(mainOutputSize(json, region), files[0]))
    return false;
  for (size_t i = 0; i < windows.size(); ++i)
    if (!addTrack(windowOutputSize(windows[i]), files[static_cast<int>(i) + 1]))
      return false;
  return true;
}

void RecorderApp::closeTracks(bool deleteFiles) {
  // いちばん長い映像に揃えてから閉じる。どのファイルも同じ長さになる。
  int64_t lastSlot = -1;
  for (const auto &track : tracks)
    lastSlot = std::max(lastSlot, track->lastVideoSlot());
  if (audioFile != nullptr) {
    lastSlot = std::max(lastSlot, audioFile->lastVideoSlot(kOutputFps));
    audioFile->finish(lastSlot, kOutputFps);
    if (deleteFiles)
      audioFile->getOutputFile().deleteFile();
    audioFile.reset();
  }
  for (const auto &track : tracks) {
    track->finish(lastSlot);
    if (deleteFiles)
      track->getOutputFile().deleteFile();
  }
  tracks.clear();
}

void RecorderApp::beginCapture(
    const juce::var &json, ScreenRecorder::RegionTarget region,
    const std::vector<ScreenRecorder::WindowInfo> &windows) {
  startPending = false;
  if (cancelPending) {
    cancelPending = false;
    ipcServer->sendStatus(R"({"status":"cancelled"})");
    return;
  }

  // ── Screen Recording 権限の事前チェック ────────────────────────
  // 権限なしのまま SCK を起動すると、画面のない動画ができてしまう。
  if (!ScreenRecorder::hasScreenRecordingPermission()) {
    sendError(*ipcServer, "screen_recording_permission_denied");
    return;
  }

  // ── 保存先ディレクトリ（プラグインから指定された場合は上書き） ────────
  if (const juce::String outputPath = json["outputPath"].toString();
      outputPath.isNotEmpty())
    outputManager->setOutputDirectory(juce::File(outputPath));

  if (!openTracks(json, region, windows)) {
    closeTracks(true);
    sendError(*ipcServer, "muxer open failed");
    return;
  }

  // ── AudioReceiver を開く ───────────────────────────────────────
  if (!audioReceiver->open(json["shmName"].toString())) {
    closeTracks(true);
    sendError(*ipcServer, "shared memory open failed");
    return;
  }

  // ── 取り込みと音声ポンプを始める ───────────────────────────────
  ScreenRecorder::Config mainConfig;
  if (const juce::String mode = json["captureMode"].toString();
      mode == "application") {
    mainConfig.mode = ScreenRecorder::CaptureMode::Application;
    mainConfig.appTarget.bundleID =
        json["applicationBundleId"].toString().toStdString();
  } else if (mode == "region") {
    mainConfig.mode = ScreenRecorder::CaptureMode::CustomRegion;
    mainConfig.region = region;
  }
  tracks[0]->startCapture(mainConfig);

  for (size_t i = 0; i < windows.size(); ++i) {
    ScreenRecorder::Config config;
    config.mode = ScreenRecorder::CaptureMode::Window;
    config.windowID = windows[i].windowID;
    tracks[i + 1]->startCapture(config);
  }

  const auto sampleRate = static_cast<double>(json["sampleRate"]);
  audioPump = std::make_unique<AudioPumpThread>(
      *audioReceiver, tracks, audioFile, sampleRate > 0.0 ? sampleRate : 48000.0);
  audioPump->startThread();

  recordingActive = true;
  // region モード時のみ録画中の枠インジケータを表示する
  if (region.width > 0 && region.height > 0 && recordingBorder)
    recordingBorder->show(region.x, region.y, region.width, region.height);

  juce::DynamicObject::Ptr obj(new juce::DynamicObject());
  obj->setProperty("status", "recording");
  obj->setProperty("missingWindows",
                   json["windows"].size() - static_cast<int>(windows.size()));
  ipcServer->sendStatus(juce::JSON::toString(juce::var(obj.get()), true));
}

void RecorderApp::stopCapture() {
  recordingActive = false;

  // 録画枠インジケータを先に隠す
  if (recordingBorder)
    recordingBorder->hide();

  // 以後のフレームを捨ててから、ファイルを閉じる
  for (const auto &track : tracks)
    track->stopCapture();

  // 音声ポンプ停止（最後のサンプルを書き終えるまで待つ）
  if (audioPump) {
    audioPump->stopThread(2000);
    audioPump.reset();
  }
  if (audioReceiver)
    audioReceiver->close();

  closeTracks(false);

  // 完了通知: {"status":"done","path":"..."} をプラグインへ返す
  if (ipcServer) {
    juce::DynamicObject::Ptr obj(new juce::DynamicObject());
    obj->setProperty("status", "done");
    obj->setProperty("path", currentOutput.getFullPathName());
    ipcServer->sendStatus(juce::JSON::toString(juce::var(obj.get()), true));
  }
}

// ─── ウィンドウの一覧と、録画できる量の見積もり ───────────────────

void RecorderApp::listWindows(const juce::var &json) {
  if (!ScreenRecorder::hasScreenRecordingPermission()) {
    ipcServer->sendStatus(
        R"({"status":"windows","error":"screen_recording_permission_denied"})");
    return;
  }
  const juce::Point<int> mainSize = mainOutputSize(json, {});
  const juce::File directory(json["outputPath"].toString());

  ScreenRecorder::listWindows([this, mainSize, directory](auto windows) {
    juce::MessageManager::callAsync([this, mainSize, directory, windows] {
      // 測定に 2 秒ほどかかるので、メッセージスレッドの外で行う
      budgetPool.addJob([this, mainSize, directory, windows] {
        sendWindowList(windows, mainSize, directory);
      });
    });
  });
}

void RecorderApp::sendWindowList(
    const std::vector<ScreenRecorder::WindowInfo> &windows,
    juce::Point<int> mainSize, const juce::File &directory) {
  constexpr double kFps = 60.0;
  double usable = 0.0;
  {
    // 測るのは、最初の 1 回と、保存先が変わったときだけ
    const juce::ScopedLock sl(budgetLock);
    if (encodePixelsPerSecond < 0.0)
      encodePixelsPerSecond = CaptureBudget::measureProResPixelsPerSecond();
    if (encodePixelsPerSecond > 0.0 && directory != measuredDirectory) {
      directory.createDirectory();
      writeBytesPerSecond = CaptureBudget::measureWriteBytesPerSecond(directory);
      measuredDirectory = directory;
      juce::Logger::writeToLog(
          "CaptureBudget: ProRes LT " +
          juce::String(encodePixelsPerSecond / 1.0e6, 0) + " Mpx/s, disk " +
          juce::String(writeBytesPerSecond / 1.0e6, 0) + " MB/s");
    }
    usable = CaptureBudget::usablePixelsPerSecond(encodePixelsPerSecond,
                                                  writeBytesPerSecond);
  }

  juce::Array<juce::var> list;
  for (const auto &window : windows) {
    const juce::Point<int> size = windowOutputSize(window);
    auto *item = new juce::DynamicObject(); // NOSONAR - juce::var takes ownership
    item->setProperty("id", static_cast<juce::int64>(window.windowID));
    item->setProperty("app", juce::String::fromUTF8(window.appName.c_str()));
    item->setProperty("bundleId", juce::String::fromUTF8(window.bundleID.c_str()));
    item->setProperty("title", juce::String::fromUTF8(window.title.c_str()));
    item->setProperty("width", size.x);
    item->setProperty("height", size.y);
    list.add(juce::var(item));
  }

  juce::DynamicObject::Ptr obj(new juce::DynamicObject());
  obj->setProperty("status", "windows");
  obj->setProperty("windows", list);
  obj->setProperty("supported", encodePixelsPerSecond > 0.0);
  // 1 コマあたりの画素数に直して返す（全画面の分は引いてある）
  obj->setProperty("mainPixels", mainSize.x * mainSize.y);
  obj->setProperty("windowPixelBudget",
                   std::max(0.0, usable / kFps - mainSize.x * mainSize.y));
  obj->setProperty("bytesPerPixel", CaptureBudget::kProResLTBitsPerPixel / 8.0);
  obj->setProperty("freeBytes",
                   static_cast<double>(directory.getBytesFreeOnVolume()));
  ipcServer->sendStatus(juce::JSON::toString(juce::var(obj.get()), true));
}
