# 録画（画面、同期、書き出し）

## 画面録画（録画アプリ側）

- **ScreenCaptureKit**（macOS 12.3+）。`Source/Recorder/ScreenRecorder.mm`
- `SCShareableContent` を取得して `SCStream` を起動する。`startRecording()` は非同期で、`isRecording()` が `true` になれば開始完了
- 取り込むのはメインディスプレイ（`CGMainDisplayID()`）
- `DawCastStreamOutput`（`SCStreamOutput`）で `CMSampleBuffer` を受け取り、`FrameCallback` に流す
  - 受け取りは直列キュー（並列キューだと処理の順が入れ替わり、PTS が戻ったフレームが捨てられる）。`queueDepth = 6`
  - `SCFrameStatusIdle`（画面に変化なし）のフレームは画素が付いていないことがある。その場合は `FFmpegMuxer::repeatLastVideoFrame()` で前のフレームを複製する
  - 色空間は sRGB に固定（`colorSpaceName`）。ファイルには BT.709 と書く
  - `minimumFrameInterval` は 1/fps の 9 割。ちょうど 1/fps だと、画面の更新がわずかに早く来たフレームを SCK が捨てる（60Hz の画面で 4〜5% 欠けた）
- `DawCastStreamDelegate`（`SCStreamDelegate`）でストリームエラーを監視する
- `ScreenRecorder.mm`、`RegionSelectorWindow.mm`、`RecordingBorderWindow.mm` は `-fobjc-arc`（CMakeLists.txt でファイルごとに設定）

### キャプチャモード

| モード               | enum            | IPC の値        |
| -------------------- | --------------- | --------------- |
| ディスプレイ全体     | `EntireDisplay` | `"display"`     |
| DAW アプリウィンドウ | `Application`   | `"application"` |
| 範囲指定             | `CustomRegion`  | `"region"`      |

- **DAW Window**: `SCContentFilter(display:includingApplications:exceptingWindows:)` で DAW の全ウィンドウを取り込む。`applicationBundleId`（優先）か pid でアプリを決める。プラグインのウィンドウも DAW のプロセスで描かれるので含まれる。画面全体の大きさで撮り、DAW 以外は黒くなる
  - 主な bundle ID: Ableton Live = `com.ableton.live`、Logic Pro = `com.apple.logic10`
- **範囲指定**: `SCStreamConfiguration.sourceRect`（macOS 14.2+）で切り出す。14.2 未満はディスプレイ全体になる
  - 範囲は `RegionSelectorWindow`（全画面の半透明オーバーレイ）でドラッグして選ぶ。座標は左上原点のポイント（sourceRect と同じ）。ESC か小さすぎる範囲でキャンセルし、プラグインに `{"status":"cancelled"}` を返す
  - 選んだ範囲 × 画面の倍率（`ScreenRecorder::regionScreenScaleFactor()`）を偶数に揃えたサイズで撮って書き出す（Retina の画素を縮めない）。プラグインで選んだ HD/4K は使わない
  - `RecorderApp::startCapture()` は region のとき選択 UI を出してすぐ戻り、選択後に `beginCapture()` を呼ぶ。それ以外は `beginCapture()` を直接呼ぶ
- **録画中の枠**: `RecordingBorderWindow` が録画範囲の外側に赤枠と点滅する「● REC」を出す。範囲の外なので録画には映らない

## 音声と映像の同期

- 映像の PTS: SCK のタイムスタンプ（mach_absolute_time の秒）を、最初のフレームを 0 として 1/60 秒に丸めたもの
- 音声の PTS: 最初に読むサンプルの時刻 = `AudioReceiver::open()` した時刻（`firstSampleHostSecs()`）。FIFO の先頭のサンプルの時刻と映像の最初のフレームの時刻の差から一度だけ起点を決め、以降はサンプル数を足す。映像の最初のフレームより前の音は捨てる
- プラグインが共有メモリに書く `recordingStartMachTime` と、start コマンドの `timestamp` は使わない（`open()` までの音は読み飛ばすので、起点にすると音の時刻が早くなる。範囲指定モードでは数秒ずれる）
- 試験用の合成データで測ったずれは約 1ms で、一定

## 動画出力

`Source/Recorder/FFmpegMuxer.cpp`（`open()` / `writeVideoFrame()` / `writeAudioSamples()` / `repeatLastVideoFrame()` / `close()`）。

### 出力設定

- 映像: H.264（.mp4）または ProRes 422 HQ（.mov）、**60fps 固定**
- 音声: AAC 320 kbps または PCM 24-bit。拡張子は H.264 + AAC なら .mp4、ProRes か PCM を選ぶと .mov
- 解像度: 全画面と DAW Window は、ディスプレイの縦横比を保ったまま HD（1920×1080）か 4K（3840×2160）の枠に収まる大きさ。16:9 でないディスプレイでも押し込まず、余白も足さない（例: 5120×2160 のディスプレイで 4K → 3840×1620）。キャプチャも同じサイズで行い、縮小は ScreenCaptureKit が GPU で行う。範囲指定は選んだ範囲の画素数
- 保存先の既定は `~/Movies/DawCast`。ファイル名は `DawCast_YYYY-MM-DD_HHMMSS`

### 映像

- 入力は BGRA（SCK の `CVPixelBuffer`）。`sws_scale` で yuv420p（H.264）、uyvy422（`prores_videotoolbox`）または yuv422p10le（`prores_ks`）に変換する。係数は BT.709 / limited range。ファイルにも BT.709 / tv range と書く
- 前のフレームとの間が空いたら、前のフレームを複製して埋める。同じ枠に 2 枚来たら後のほうを捨てる。10 秒を超える空き（ディスプレイのスリープなど）は埋めずに飛ばす
- H.264: `h264_videotoolbox`（ハードウェア）。`libx264` へのフォールバックがコードにあるが、GPL なので FFmpeg に含めていない
- ProRes: `prores_videotoolbox`（ハードウェア）→ `prores_ks`（ソフトウェア）

### 音声

- 入力は `juce::AudioBuffer<float>`（float planar）。`swr_convert` でエンコーダの形式（`aac_at` は s16、`pcm_s24le` は s32）に変換する。整数になるので、0 dBFS を超えた分はここで切れる（音量は変えない）
- `AVAudioFifo` で 1024 サンプル単位に揃える
- AAC は `aac_at`（AudioToolbox、320 kbps）→ 内蔵 `aac` の順。内蔵 `aac` は指定より大幅に低いビットレートで出る（320k を指定して 140k 程度）。SNS に上げる前に編集アプリで再圧縮されるため、高めにしている
- PCM を選んだときは `pcm_s24le`（.mov）

### 停止とログ

- `close()`: 映像と音の終わりを揃える（`alignTailLengths()`。映像が短ければ最後のフレームを複製、音が短ければ無音を足す）→ FIFO の残りを空になるまでエンコード → エンコーダをドレイン → `av_write_trailer` → 内訳をログに書く
- ログ: `~/Library/Logs/DawCast/DawCastRecorder.log`。録画ごとに、届いたフレーム数、変化なしの通知、複製で埋めた数、`writeVideoFrame` の処理時間、音のエンコーダ、エンコード前のピークと 0 dBFS を超えたサンプル数を書く
