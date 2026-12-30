#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <CoreFoundation/CoreFoundation.h>

DawCastProcessor::DawCastProcessor()
    : AudioProcessor(
          BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
  outputPath = juce::File::getSpecialLocation(juce::File::userMoviesDirectory)
                   .getChildFile("DawCast")
                   .getFullPathName();

  // ステータスコールバックを設定
  ipcClient.setStatusCallback(
      [this](const juce::String &json) { handleStatus(json); });

  // IPC 切断コールバック: Recorder が落ちた（TCC kill, クラッシュ等）→
  // 自動再起動 DAW 終了時は ~DawCastProcessor() が disconnect() を呼ぶため、
  // callBack を nullptr クリアしてから disconnect()
  // を呼ぶ（デストラクタ参照）。 callAsync ラムダで alive を確認し、破棄済み
  // this を参照しないようにする。
  ipcClient.setDisconnectCallback([this, aliveFlag = alive] {
    recorderReady.store(false);
    recordingActive.store(false);
    recordingStartMs.store(0);

    if (!relaunchScheduled.exchange(true)) {
      juce::MessageManager::callAsync([this, aliveFlag] {
        if (aliveFlag->load())
          startTimer(1000);
      });
    }
  });
}

/** 録画アプリからの通知（IPC の受信スレッドから呼ばれる）。 */
void DawCastProcessor::handleStatus(const juce::String &json) {
  juce::Logger::writeToLog("DawCastPlugin: status from recorder: " + json);
  const juce::var parsed = juce::JSON::parse(json);
  const juce::String status = parsed["status"].toString();

  if (status == "ready") {
    // Recorder が接続完了→ REC ボタンを有効化
    recorderReady.store(true);
  } else if (status == "recording") {
    // Recorder が実際に録画を開始した瞬間にタイマーをスタート
    recordingStartMs.store(juce::Time::currentTimeMillis());
    missingWindows.store(static_cast<int>(parsed["missingWindows"]));
  } else if (status == "cancelled" || status == "error" || status == "done") {
    // 録画完了・キャンセル・エラー: 録画フラグとタイマーをリセット
    recordingActive.store(false);
    recordingStartMs.store(0);
  } else if (status == "windows") {
    receiveWindowList(parsed);
  }
}

void DawCastProcessor::receiveWindowList(const juce::var &status) {
  WindowList received;
  received.error = status["error"].toString();
  received.supported = static_cast<bool>(status["supported"]);
  received.mainPixels = static_cast<double>(status["mainPixels"]);
  received.windowPixelBudget = static_cast<double>(status["windowPixelBudget"]);
  received.bytesPerPixel = static_cast<double>(status["bytesPerPixel"]);
  received.freeBytes = static_cast<double>(status["freeBytes"]);
  const juce::var windows = status["windows"];
  for (int i = 0; i < windows.size(); ++i) {
    IPCClient::WindowSource window;
    window.id = static_cast<juce::int64>(windows[i]["id"]);
    window.app = windows[i]["app"].toString();
    window.bundleId = windows[i]["bundleId"].toString();
    window.title = windows[i]["title"].toString();
    window.width = static_cast<int>(windows[i]["width"]);
    window.height = static_cast<int>(windows[i]["height"]);
    received.windows.push_back(window);
  }
  {
    const juce::ScopedLock sl(windowLock);
    windowList = std::move(received);
  }
  windowListRevision.fetch_add(1);
}

bool DawCastProcessor::requestWindowList() {
  if (!ipcClient.isConnected() || recordingActive.load())
    return false;
  IPCClient::StartParams params;
  params.captureMode = captureMode;
  ipcClient.sendListWindows(withCurrentSettings(params));
  return true;
}

DawCastProcessor::WindowList DawCastProcessor::getWindowList() const {
  const juce::ScopedLock sl(windowLock);
  return windowList;
}

std::vector<IPCClient::WindowSource>
DawCastProcessor::getSelectedWindows() const {
  const juce::ScopedLock sl(windowLock);
  return selectedWindows;
}

void DawCastProcessor::setSelectedWindows(
    std::vector<IPCClient::WindowSource> windows) {
  const juce::ScopedLock sl(windowLock);
  selectedWindows = std::move(windows);
}

DawCastProcessor::~DawCastProcessor() {
  // ① alive フラグを落として遅延ラムダ（callAfterDelay 等）を無効化
  alive->store(false);

  // ② 1000ms 再起動タイマーをキャンセル
  stopTimer();

  if (recordingActive.load())
    ipcClient.sendStop();

  // ③ disconnect() によって connectionLost() → 切断コールバックが発火するが、
  //    コールバックを nullptr にしておくことで Recorder の再起動を防ぐ。
  ipcClient.setDisconnectCallback(nullptr);

  // Recorder プロセスに quit を通知してから切断する。
  // Recorder は onConnectionLost でも systemRequestedQuit() するため二重安全。
  // open --background で起動しているため ChildProcess::kill()
  // では終了できない。
  ipcClient.sendQuit();
  // sendQuit() の TCP 送信が flush されるよう disconnect() 前に少し待つ。
  juce::Thread::sleep(50);
  ipcClient.disconnect();
  launcher.quit(); // running フラグをリセット
}

void DawCastProcessor::prepareToPlay(double sampleRate,
                                     int /*samplesPerBlock*/) {
  currentSampleRate = sampleRate;

  // 共有メモリを初期化（失敗してもローカルバッファにフォールバック）
  ringBuffer.initSharedMemory();

  // 録画アプリを起動（未起動の場合のみ）
  if (!launcher.isRunning()) {
    recorderReady.store(false); // 起動中はグレイアウト
    launcher.launch();
    connectWhenReady(launcher.currentPort(), kConnectAttempts);
  } else if (!ipcClient.isConnected()) {
    ipcClient.connect(launcher.currentPort());
  }
}

void DawCastProcessor::releaseResources() {
  // No resources to release: ring buffer and IPC are managed by the processor lifetime.
}

void DawCastProcessor::processBlock(juce::AudioBuffer<float> &buffer,
                                    juce::MidiBuffer & /*midiMessages*/) {
  // 入力バッファをそのままスルーしつつ、録画中のみリングバッファに書き込む
  if (recordingActive.load())
    ringBuffer.write(buffer, buffer.getNumSamples());
}

juce::AudioProcessorEditor *DawCastProcessor::createEditor() {
  return new DawCastEditor(*this); // NOSONAR - required by JUCE plugin API
}

void DawCastProcessor::getStateInformation(juce::MemoryBlock &destData) {
  auto xml = std::make_unique<juce::XmlElement>("DawCastState");
  xml->setAttribute("outputPath", outputPath);
  xml->setAttribute("captureMode", captureMode);
  xml->setAttribute("useProRes", useProRes ? 1 : 0);
  xml->setAttribute("pcmAudio", pcmAudio ? 1 : 0);
  xml->setAttribute("resolution4K", resolution4K ? 1 : 0);
  for (const auto &window : getSelectedWindows()) {
    auto *child = xml->createNewChildElement("ExtraWindow");
    child->setAttribute("app", window.app);
    child->setAttribute("bundleId", window.bundleId);
    child->setAttribute("title", window.title);
  }
  copyXmlToBinary(*xml, destData);
}

void DawCastProcessor::setStateInformation(const void *data, // NOSONAR - required by JUCE AudioProcessor API
                                           int sizeInBytes) {
  if (auto xml = getXmlFromBinary(data, sizeInBytes)) {
    outputPath = xml->getStringAttribute("outputPath", outputPath);
    captureMode = xml->getStringAttribute("captureMode", captureMode);
    useProRes = xml->getIntAttribute("useProRes", useProRes ? 1 : 0) != 0;
    pcmAudio = xml->getIntAttribute("pcmAudio", pcmAudio ? 1 : 0) != 0;
    resolution4K =
        xml->getIntAttribute("resolution4K", resolution4K ? 1 : 0) != 0;

    // ID は保存しない（DAW を開き直すと変わる）。区別できるように負の番号を振る。
    std::vector<IPCClient::WindowSource> windows;
    for (const auto *child : xml->getChildWithTagNameIterator("ExtraWindow")) {
      IPCClient::WindowSource window;
      window.id = -1 - static_cast<juce::int64>(windows.size());
      window.app = child->getStringAttribute("app");
      window.bundleId = child->getStringAttribute("bundleId");
      window.title = child->getStringAttribute("title");
      windows.push_back(window);
    }
    setSelectedWindows(std::move(windows));
  }
}

// ─── 録画制御 ─────────────────────────────────────────────────────────────

IPCClient::StartParams
DawCastProcessor::withCurrentSettings(IPCClient::StartParams params) const {
  params.sampleRate = currentSampleRate;
  params.outputPath = outputPath;
  params.useProRes = useProRes;
  params.pcmAudio = pcmAudio;
  params.outputWidth = resolution4K ? 3840 : 1920;
  params.outputHeight = resolution4K ? 2160 : 1080;
  return params;
}

void DawCastProcessor::startRecording(const IPCClient::StartParams &params) {
  if (recordingActive.load())
    return;

  // 未接続なら再接続を試みる
  if (!ipcClient.isConnected() && !ipcClient.connect(launcher.currentPort())) {
    juce::Logger::writeToLog("DawCastPlugin: cannot connect to recorder");
    return;
  }

  IPCClient::StartParams p = withCurrentSettings(params);
  p.windows = getSelectedWindows();
  p.shmName = ringBuffer.getSharedMemoryName();
  missingWindows.store(0);
  ipcClient.sendStart(p);
  // タイマーは Recorder からの "recording" 応答で開始する。
  // Region モードはオーバーレイ選択完了後、それ以外は beginCapture() 完了後。
  recordingActive.store(true);

  // 録画開始時刻を共有メモリに書き込む（mach_absolute_time）。
  // Recorder 側が映像タイムスタンプ（SCK / CMSampleBuffer = 同一クロック）と
  // 同じ原点で音声 PTS を計算するために使う。長時間録画でも A/V
  // ズレが生じない。
  ringBuffer.setRecordingStart();
}

juce::String DawCastProcessor::getHostBundleID() noexcept {
  // プラグインをホストしているアプリ（DAW）の Bundle ID を CFBundle
  // から取得する。
  if (CFBundleRef main = CFBundleGetMainBundle()) {
    if (CFStringRef bid = CFBundleGetIdentifier(main)) {
      std::string buf(256, '\0');
      if (CFStringGetCString(bid, buf.data(), static_cast<CFIndex>(buf.size()),
                             kCFStringEncodingUTF8))
        return juce::String::fromUTF8(buf.c_str());
    }
  }
  return {};
}

void DawCastProcessor::stopRecording() {
  if (!recordingActive.load())
    return;

  ipcClient.sendStop();
  recordingActive.store(false);
  recordingStartMs.store(0);
  ringBuffer.clearRecordingStart();
}

void DawCastProcessor::timerCallback() {
  // "disconnected" 受信から 1 秒後に呼ばれる単発タイマー。
  // Recorder を再起動し、IPC 再接続を試みる。
  stopTimer();
  relaunchScheduled.store(false);

  juce::Logger::writeToLog(
      "DawCastPlugin: relaunching recorder after disconnect");

  launcher.relaunch();

  connectWhenReady(launcher.currentPort(), kConnectAttempts);
}

void DawCastProcessor::connectWhenReady(int port, int attemptsLeft) {
  // open はすぐ戻るが、録画アプリが待ち受けを始めるまでの時間は決まっていない。
  // つながるまで繰り返す。aliveFlag で破棄済み this へのアクセスを防ぐ。
  constexpr int kRetryMs = 500;
  juce::Timer::callAfterDelay(
      kRetryMs, [this, aliveFlag = alive, port, attemptsLeft] {
        if (!aliveFlag->load() || ipcClient.isConnected() ||
            port != launcher.currentPort())
          return;
        if (ipcClient.connect(port))
          return;
        if (attemptsLeft > 1)
          connectWhenReady(port, attemptsLeft - 1);
        else
          juce::Logger::writeToLog("DawCastPlugin: cannot connect to recorder");
      });
}

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
  return new DawCastProcessor(); // NOSONAR - required by JUCE plugin API
}
