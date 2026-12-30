# 構成と設計

ファイルを足す・消す・役割を変えるときは、「モジュール構成」も直す。

## プロジェクト概要

DAW のマスターに挿すだけで、DAW の音声＋画面録画を同時に行える VST プラグイン。
BlackHole / Loopback / VB-Cable 等の仮想オーディオデバイスが一切不要。
配信者・DTMer・YouTuber 向けに「DAW に挿すだけで録画できる」革命的な UX を提供する。

**macOS Apple Silicon（M1 以降）専用。**
Windows は WASAPI Loopback / Game Bar で DAW 音声を標準で録画に含められるため、このプラグインの需要は macOS にしかない。
GPU（Metal）を前提とした設計のため Intel Mac は非対応。

## 技術スタック

- **言語**: C++
- **フレームワーク**: JUCE（VST プラグイン + 録画アプリ両方）
- **ビルドシステム**: CMake
- **動画エンコード**: FFmpeg（VideoToolbox H.264 / ProRes、AudioToolbox の AAC、PCM 24-bit）。必要な機能だけを静的ライブラリとして自前でビルドしてリンクする（`cmake/build_ffmpeg.sh`）
- **GPU**: Metal（Apple Silicon 内蔵 GPU）
- **画面キャプチャ**: ScreenCaptureKit（macOS 12.3+）
- **ハードウェアエンコード**: VideoToolbox（Apple Silicon Media Engine）
- **プロセス間通信**: JUCE の `InterprocessConnection`（127.0.0.1 の TCP、指示とステータス）+ 共有メモリ（音声）
- **対応OS**: macOS Apple Silicon 専用（M1 / M2 / M3 / M4 以降）
- **最低OS**: macOS 12.3 Monterey
- **プラグインフォーマット**: VST3 / AU（AAX は将来対応可）
- **アーキテクチャ**: arm64 のみ（Universal Binary 不要）

## システム構成（2プロセス構成）

このプロジェクトは **2つのバイナリ** で構成される：

### 1. VST プラグイン（DAW 内で動作）

- DAW のマスターチャンネルに挿入
- `processBlock()` で DAW の最終出力音声をキャプチャ
- プラグイン UI に REC / STOP ボタン
- 録画アプリへの指示（IPC）

### 2. 録画アプリ（別プロセス、JUCE スタンドアロン）

- 画面録画（GPU ネイティブキャプチャ）
- プラグインから音声バッファを受け取る
- FFmpeg で音声＋映像を mux
- 動画ファイル書き出し

```
[DAW]
  └─ VST Plugin
        ├─ UI（REC / STOP、録画の設定）
        ├─ DAW の音声を共有メモリに書く
        └─ 録画アプリに指示（IPC: JUCE InterprocessConnection）

[録画アプリ（JUCE スタンドアロン）]
  ├─ ScreenCaptureKit で画面録画
  ├─ プラグインから音声バッファ受信（共有メモリ）
  ├─ VideoToolbox でハードウェアエンコード
  ├─ FFmpeg で音声 + 映像を mux
  └─ H.264 / ProRes で書き出し
```

## 重要な設計原則

### なぜ2プロセスか

- VST プラグイン内で画面録画をやると **DAW が落ちる**
- DAW はリアルタイム処理が命。録画のような重い処理をプラグイン内でやるのは厳禁
- 録画アプリが落ちても DAW は無傷
- GPU / FFmpeg / ScreenCaptureKit を安全に使える

### 録画アプリの起動ルール

- プラグインが起動されたら録画アプリを **自動で** バックグラウンド起動する
- ユーザーがプラグインを挿した＝録画の意図がある。準備は自動で行う
- プラグインが閉じられたら録画アプリも終了
- 常駐アプリにはしない（プラグイン不使用時にバックグラウンドプロセスが動くのは不自然）
- ユーザーは録画アプリの存在を意識しない。裏方に徹する

## UX フロー

1. ユーザーが DAW を開く
2. マスターにこの VST プラグインを挿す
3. → 録画アプリがバックグラウンドで自動起動
4. プラグイン UI の **REC** ボタンを押す
5. → DAW の音声キャプチャ＋画面録画が開始
6. **STOP** ボタンを押す
7. → 録画停止、動画ファイル書き出し
8. プラグインを外す → 録画アプリ終了

## プラグイン UI

```
[● REC]   [■ STOP]
キャプチャ: Full Screen / DAW Window / Custom Region
保存先:     Movies / Desktop / Downloads / Custom...  [Browse...]
Video:      H.264 / ProRes 422 HQ (.mov)
Audio:      AAC 320 kbps / PCM 24-bit (.mov)
解像度:     HD (1920×1080) / 4K (3840×2160)
Extra windows: 開いているウィンドウの一覧（最大 5 つ選べる）  [Refresh]
Time: 00:03:12
Audio: 48.0kHz
```

- REC → `processorRef.startRecording(params)`。録画アプリに `start` コマンドを送る
- STOP → `processorRef.stopRecording()`。`stop` コマンドを送る
- `juce::Timer`（200ms）で Time とステータスを更新し、ボタンの有効 / 無効を切り替える
- Time はプラグイン側で計測し、`HH:MM:SS` で表示する（`formatElapsed()`）
- ステータスには DAW のサンプルレートを出す。IPC が切れているときは ` [disconnected]` を付ける
- キャプチャモードは `StartParams.captureMode`（`"display"` / `"application"` / `"region"`）として送る
- 設定はプラグインの状態に保存する
- Extra windows（`ExtraWindowsPanel`）: いっしょに録画するウィンドウを選ぶ。選ぶと画面ごとに別のファイルになる（[recording.md](recording.md) の「複数画面の録画」）。一覧は Refresh で録画アプリから取る。ウィンドウの ID は開き直すと変わるので、保存するのはアプリとタイトル

最小限の UI で十分。凝ったデザインは不要。

## 音声キャプチャ（VST プラグイン側）

- **BlackHole 不要** — DAW 内部の生のオーディオバッファに直接アクセス
- `prepareToPlay()` で `ringBuffer.initSharedMemory()` → `launcher.launch()` → `ipcClient.connect()` の順に実行
- `processBlock()` は `recordingActive` が立っているときだけ `ringBuffer.write()` を呼ぶ（リアルタイムスレッド安全）
- `startRecording(StartParams)` は、IPC が切れていれば再接続してから `ipcClient.sendStart()` を送る
- 録画アプリからの応答（`"recording"`、`"done"` など）で `recordingActive` を同期する
- デストラクタで、録画中なら stop、続けて quit を送り、IPC を切断する

## IPC（プロセス間通信）

### 指示とステータス（JUCE InterprocessConnection）

- `juce::InterprocessConnection` / `juce::InterprocessConnectionServer`（JUCE 標準、外部依存なし）。JUCE 8 に WebSocket クラスはない
- JSON を `juce::MemoryBlock` に入れて送る（JUCE 独自のフレーミング）。**両側とも JUCE IPC を使う**（生 TCP ではフレームが合わない）
- ポート: プラグインが空きポートを選び（`RecorderAppLauncher::pickFreePort()`、失敗時は 9527）、録画アプリに `--port <n>` で渡す。録画アプリは `127.0.0.1:<n>` で待ち受ける
- **IPCClient**（`Source/DSP/IPCClient.h/.cpp`、プラグイン側）: `connect(port)`（タイムアウト 2 秒）、`sendStart()`、`sendListWindows()`、`sendStop()`、`sendQuit()`、`setStatusCallback()`、`setDisconnectCallback()`
- **IPCServer**（`Source/Recorder/IPCServer.h/.cpp`、録画アプリ側）: `start(port)`、`setCommandCallback()`、`sendStatus(json)`

```
Plugin → Recorder:
  {"cmd":"start","timestamp":ms,"sampleRate":48000,"captureMode":"display",
   "outputPath":"...","useProRes":false,"pcmAudio":false,"outputWidth":3840,"outputHeight":2160}
  （DAW Window は "applicationBundleId"、範囲指定は "regionX/Y/Width/Height" が付く。
   複数画面は "windows":[{"id":123,"bundleId":"...","title":"..."}] が付く）
  {"cmd":"listWindows","captureMode":"display","outputPath":"...","outputWidth":3840,"outputHeight":2160}
  {"cmd":"stop"}
  {"cmd":"quit"}

Recorder → Plugin:
  {"status":"recording","missingWindows":0}      （開いていなくて録画しないウィンドウの数）
  {"status":"windows","windows":[{"id","app","bundleId","title","width","height"}],"supported":true,
   "mainPixels":n,"windowPixelBudget":n,"bytesPerPixel":n,"freeBytes":n}
  {"status":"done","path":"/Users/.../Movies/DawCast/DawCast_2026-05-01_143022.mp4"}
  {"status":"cancelled"}
  {"status":"error","reason":"..."}
```

### 共有メモリ（音声データ）

- レイアウト: `Source/SharedAudio.h` の `DawCastShm::Layout`。名前は `dawcast_` + プラグインごとの文字列で、`start` コマンドの `shmName` で録画アプリに渡す（同じ名前にすると、プラグインを挿し直したときに古い方が新しい方の共有メモリを消す）。大きさは約 512KB
  - `writePos`（`std::atomic<int>`）を 1 本のキャッシュライン（64B）に分ける
  - `samples[2][65536]`（48kHz で約 1.4 秒）
  - 共有するのは writePos だけ。readPos は各プロセスが持つ（録画アプリは `PROT_READ` で足りる）
- **AudioRingBuffer**（`Source/DSP/AudioRingBuffer.h/.cpp`、プラグイン側）
  - `initSharedMemory()`: `shm_open(O_CREAT|O_RDWR)` + `ftruncate` + `mmap` + placement-new
  - デストラクタで `munmap` + `shm_unlink`（作った側が消す）
  - `write()`: リアルタイムスレッドから呼べる。共有メモリがなければローカルのバッファ（テスト用）に書く
- **AudioReceiver**（`Source/Recorder/AudioReceiver.cpp`、録画アプリ側）
  - `open()`: `shm_open(O_RDONLY)` + `mmap(PROT_READ)`。その時点の writePos から読み始める（録画前の音は読まない）
  - `read()`: ローカルの readPos を進めながら読む
  - `firstSampleHostSecs()`: 音声 PTS の起点（[recording.md](recording.md) の「音声と映像の同期」を参照）
  - `close()`: `munmap` + `close`（unlink はしない）

## 録画アプリの起動と終了

- `DawCastRecorder.app` は VST3 / AU バンドルの `Contents/Resources/` に同梱する（CMake の POST_BUILD でコピー）
- `RecorderAppLauncher::findRecorderApp()`: `CFBundleGetBundleWithIdentifier("com.auditive.dawcast")` でプラグインのバンドルを探し、`Contents/Resources/DawCastRecorder.app` を返す。見つからなければ実行ファイルからの相対パス
- `launch()`: `open -n --background <app> --args --port <n>`。`-n` で、プラグイン 1 つにつき録画アプリを 1 つ起動する（付けないと、挿し直したときに終了間際の古い録画アプリが使い回されてつながらない）。`open` で起動すると、macOS の画面収録の許可が DAW ではなく DawCastRecorder に付く
- 終了は IPC の `quit` コマンドで行う（`open` はすぐ戻るので、子プロセスとしては終了させられない）
- 録画アプリが落ちて IPC が切れたら、プラグインは 1 秒後に録画アプリを起動し直す
- 起動したあとは、つながるまで 0.5 秒ごとに接続を試す（最大 20 秒）。録画アプリは、30 秒たってもつながらなければ自分で終了する

## モジュール構成

### VST プラグイン

1. **PluginProcessor** - `processBlock()` で音声を共有メモリに書く。録画の開始・停止、録画アプリの監視
2. **PluginEditor** - REC / STOP と録画の設定、状態表示
3. **AudioRingBuffer** - 音声データの共有メモリ書き込み
4. **IPCClient** - 録画アプリとの通信（JUCE IPC）
5. **RecorderAppLauncher** - 録画アプリの起動・終了

### 録画アプリ

1. **RecorderApp** - 全体の統合。各部品を `std::unique_ptr` で持つ
2. **CaptureTrack** - 画面 1 つ分の ScreenRecorder + FFmpegMuxer。複数画面の録画では画面の数だけ作る
3. **AudioFileTrack** - 複数画面の録画で、音だけを WAV に書く
4. **ScreenRecorder** - ScreenCaptureKit による画面録画、ウィンドウの一覧
5. **FFmpegMuxer** - 音声 + 映像の mux、エンコード
6. **AudioReceiver** - 共有メモリから音声データ受信
7. **CaptureBudget** - 同時に録画できる量の見積もり（圧縮と書き込みの速さを測る）
8. **IPCServer** - プラグインからの指示受信
9. **OutputManager** - 出力ファイルのパスと名前
10. **RegionSelectorWindow** - 範囲指定の選択 UI
11. **RecordingBorderWindow** - 録画中の赤枠と「● REC」

### データの流れ

```
IPC "start" → startCapture()（範囲の選択）→ resolveWindows()（追加のウィンドウを探す）→ beginCapture()
  ├─ openTracks()              (画面ごとに CaptureTrack を作り、出力ファイルを開く)
  ├─ AudioReceiver::open()     (共有メモリ接続)
  ├─ CaptureTrack::startCapture()  × 画面の数
  │    └─ frameCallback → FFmpegMuxer::writeVideoFrame(CVPixelBuffer)
  └─ AudioPumpThread::startThread()
       ├─ 全画面に最初の 1 枚が届いたら、共通の開始時刻を決める
       ├─ AudioReceiver → 映像のファイル（複数画面なら Audio.wav）に音を書く
       └─ 何も届かない画面を、前のコマで埋める

IPC "stop" → stopCapture()
  ├─ CaptureTrack::stopCapture()       (以後のフレームを捨てる)
  ├─ AudioPumpThread::stopThread(2s)
  ├─ AudioReceiver::close()
  ├─ closeTracks()                     (いちばん長い映像に揃えてから、全ファイルを閉じる)
  └─ IPCServer::sendStatus({"status":"done","path":"..."})   複数画面ならフォルダのパス
```

### スレッド

- IPC 受信スレッド → `MessageManager::callAsync` でメッセージスレッドへ
- `AudioPumpThread`（専用 `juce::Thread`）— `AudioReceiver::read()` → 各 `CaptureTrack::writeAudio()`
- ScreenCaptureKit の受け取りキュー（画面ごとに 1 本）→ `frameCallback` → `FFmpegMuxer::writeVideoFrame()`
- `CaptureTrack::muxerLock`（画面ごと）で、音声ポンプとフレーム callback の競合を防ぐ。画面どうしは待ち合わせない
- 性能の測定（`CaptureBudget`）は `budgetPool` で行う

## QuickTime との比較（本プロジェクトの優位性）

| 機能           | QuickTime          | 本プロジェクト         |
| -------------- | ------------------ | ---------------------- |
| 画面録画       | ◎ GPU キャプチャ   | ◎ 同じ方式             |
| DAW の音声     | ❌ 直接録れない    | ◎ VST で直接キャプチャ |
| 音ズレ         | △ 起きることがある | ◎ 約 1ms（測定値）     |
| BlackHole 必須 | 必須               | 不要                   |
| DAW 内で完結   | ❌                 | ◎                      |

## なぜ macOS 専用か

- **Windows は問題が存在しない**: WASAPI Loopback / Game Bar で DAW 音声を標準で録画に含められる
- **macOS だけが BlackHole 等の仮想デバイスを必要とする**: CoreAudio にループバックキャプチャ機構がない
- **Apple Silicon の GPU / Media Engine をフル活用**: VideoToolbox + ScreenCaptureKit + Metal で CPU 負荷を最小化
- **Intel Mac 非対応の理由**: Metal Performance Shaders / Media Engine の効率が Apple Silicon と段違い。ターゲットを絞ることで最適化に集中できる
