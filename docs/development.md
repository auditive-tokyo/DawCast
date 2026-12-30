# 開発の手順

## ビルド手順

開発では Xcode のプロジェクトを `build/` に、clangd 用を `build-clangd/` に作る。

```bash
make cmake    # build/（Xcode）と build-clangd/ を作り直す。ファイルを足した・消した、CMakeLists.txt を変えたとき
make build    # プラグイン（VST3 / AU）と録画アプリをビルド（Debug）
make check    # エラーと警告だけを表示
make lint     # コンパイラの警告を表示
make test     # ユニットテスト（DawCastTests）
```

Release ワークフローは `cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DDAWCAST_DISTRIBUTION=ON` で Release ビルドする。

初回の configure で、`cmake/build_ffmpeg.sh` が FFmpeg のソースをダウンロードし、静的ライブラリとして `third_party/ffmpeg` にビルドする（数分かかる。git には入れない）。2 回目以降は、スクリプトが変わらない限り何もしない。Homebrew の ffmpeg は使わない。

- 有効にしているのは `FFmpegMuxer.cpp` で使う機能だけ（エンコーダ: `h264_videotoolbox` / `prores_videotoolbox` / `aac_at` / `aac` / `pcm_s24le`、muxer: mp4 / mov）。新しいエンコーダやフォーマットを使うときは、スクリプトの `--enable-encoder` などに追加する。
- GPL の部品（libx264 など）は入れない。FFmpeg のライセンスは LGPL 2.1 以降のまま。
- 録画アプリは macOS のシステムライブラリ以外に依存しない。Release ワークフローが `otool -L` で確認する。

最低 macOS バージョンは `CMakeLists.txt` の `DAWCAST_MACOS_MIN_VERSION`（12.3）だけで決める。

- `project()` より前で `CMAKE_OSX_DEPLOYMENT_TARGET` に入れる。後に書くと効かず、ビルドした Mac の macOS が最低バージョンになる（以前はそうなっていて、手元のビルドが 15.2 向けになっていた）。
- FFmpeg も同じ値でビルドする（CMake が `build_ffmpeg.sh` に渡す）。
- Release ワークフローが、プラグインと録画アプリの実行ファイルの `minos`（`vtool -show-build`）がこの値と一致するかを検査する。

ビルド成果物:

- VST3 プラグイン（`.vst3`）
- AU プラグイン（`.component`）
- 録画アプリ（`.app`）

すべて arm64（Apple Silicon）ビルド。

バージョンは `CMakeLists.txt` の `project(DawCast VERSION x.y.z)` だけで決める。プラグイン、録画アプリ、テストはここから取る。ベータの間は、配布物の名前とタグにだけ `DAWCAST_VERSION_SUFFIX`（`-beta`）が付く。Release ワークフローもここからタグ（`v0.2.0-beta` など）を作るので、release にマージする前に上げる（同じタグがあると、リリースは止まる）。

## macOS / Apple Silicon 固有の注意点

- Screen Recording Permission が必要
- Info.plist に `NSScreenCaptureUsageDescription` を設定
- ScreenCaptureKit は macOS 12.3（Monterey）以降
- VideoToolbox で Apple Silicon Media Engine を使ったハードウェアエンコード
- arm64 ビルドのみ（`CMAKE_OSX_ARCHITECTURES=arm64`）
- Hardened Runtime + Notarization が配布時に必要。`scripts/package_macos.sh` が、録画アプリ → プラグインの順に Developer ID で署名し、1 つの `.pkg` にまとめて公証を受ける
  - `--deep` は使わない（録画アプリの entitlement が外れる）。`.pkg` は、別の場所にある同じ ID のアプリを追いかけない設定にする
- App Sandbox は録画アプリ側で無効（ScreenCaptureKit の制約）
- Hardened Runtime は配布ビルド（`-DDAWCAST_DISTRIBUTION=ON`）だけで有効にする。開発ビルドでは OFF
  - プラグインと録画アプリの両方に `HARDENED_RUNTIME_ENABLED`。録画アプリには `com.apple.security.device.screen-capture` の entitlement を付ける
  - 録画アプリは POST_BUILD で `codesign --options runtime --entitlements ... --deep` で ad-hoc 署名し直す。配布するときは、上のスクリプトがこれを Developer ID の署名で置き換える
- 画面収録の許可は署名と結び付いている。Developer ID 同士の更新では許可が残る（番号と中身の違う 2 つの `.pkg` を続けて入れて確認済み）。「DawCast Dev」や ad-hoc の版と Developer ID の版を入れ替えると、設定画面ではオンのまま録画を断られるので、`tccutil reset ScreenCapture com.auditive.dawcast.recorder` で取り直す
- 開発ビルドは ad-hoc 署名。`make install` のときに録画アプリを自己署名証明書「DawCast Dev」で署名し直す（ad-hoc だとビルドごとに画面収録の許可を求められる）。VST3 / AU のバンドル自体には `--deep` を付けない（付けると録画アプリの許可が外れる）
- `Info.plist` に `NSScreenCaptureUsageDescription` と `LSUIElement=true`（Dock に出さない）を CMake の `PLIST_TO_MERGE` で入れる
- FFmpeg は静的リンクなので、dylib の同梱や `install_name_tool` での書き換えは要らない

## コーディング規約

- クラス名: PascalCase
- メソッド名: camelCase
- メンバ変数: camelCase
- macOS 専用のため OS 分岐は不要
- Objective-C++ (`.mm`) で Apple API を直接呼び出し可能
- エラーハンドリングは `juce::Result` を使用

## 録画を試す

画面の取り込みは、インストールしたプラグインから録画アプリを起動しないと試せない。

1. `make install`（sudo が要るので、ユーザーに実行してもらう）。VST3 / AU を `/Library/Audio/Plug-Ins/` に入れ、録画アプリを「DawCast Dev」で署名する
2. DAW を一度終了して開き直す（古い録画アプリが動いたままだと、それが使われる）
3. DawCast をマスターに挿し、再生しながら 10 秒以上録画する（DawCast に音が届いていないと、ログの `inputPeak` が −144 dBFS になる）
4. `~/Library/Logs/DawCast/DawCastRecorder.log` を見る。`gapRepeats`（届かず前のフレームで埋めた数）、`writeMs`（1 フレームの処理時間）、`audio aligned`（音の起点）など
5. `ffprobe` で、解像度、`avg_frame_rate=60/1`、コマの間隔、音と映像の長さ、色の情報（bt709）を確かめる

FFmpegMuxer だけを試すなら、合成した映像と音を流す小さなプログラムを `FFmpegMuxer.cpp` と FFmpeg の静的ライブラリでビルドすると早い（画面収録の許可が要らない）。
