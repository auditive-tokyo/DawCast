# DawCast

DAW のマスターに挿すだけで、DAW の音と画面を一緒に録画するプラグイン（AU / VST3、macOS Apple Silicon）。仮想オーディオデバイスは要らない。
プラグインと録画アプリ（DawCastRecorder.app、プラグインのバンドルに同梱）の 2 プロセスで動く。JUCE 8、C++23、CMake + Xcode、FFmpeg（静的リンク）、ScreenCaptureKit。

## 必要なときに読むもの

- コードを変える前：[docs/architecture.md](docs/architecture.md)（2 プロセスの構成、IPC、共有メモリ、起動と終了、モジュール構成）
- 画面の取り込み、音と映像の同期、書き出し（FFmpegMuxer）を触るとき：[docs/recording.md](docs/recording.md)
- ビルド、FFmpeg、最低 macOS、署名、実際の録画で確かめるとき：[docs/development.md](docs/development.md)
- 対応環境（ユーザー向け）：[docs/compatibility.md](docs/compatibility.md)

## 進め方

- 頼まれた作業の範囲内は、確認なしで進めてよい。範囲を広げるとき、push するとき、元に戻せない削除をするときは、先に確認する。
- 意図が分からないときは、推測で書き換えずに質問する。
- 終わったら、どのファイルを、なぜ、どう変えたかを短く報告する。
- JUCE のクラスを使うときは、先に MCP サーバー `juce-docs` で調べる（`search-juce-classes`、`get-juce-class-docs`）。
- `processBlock()`（リアルタイムスレッド）では、メモリ確保、ロック、IO をしない。

## TODO は GitHub issue で管理する

- TODO やあとで直す問題は [issue](https://github.com/auditive-tokyo/DawCast/issues) に書く。このファイルや `docs/` には書かない。
- 作業を始める前に、関係する issue がないか見る：`gh issue list -R auditive-tokyo/DawCast`
- 作業中に範囲外の問題を見つけたら、その場で直さず、issue にするかを確認する。
- issue を片付けるコミットには `Closes #番号` を書く。
- **公開リポジトリなので、issue・コミット・ドキュメントはすべて公開される。** 公開できない内容は書かない。

## 変更後の確認

1. ファイルを足した・消した、または `CMakeLists.txt` を変えたときは、先に `make cmake`
2. `make check && make lint`
3. `make test`
4. 録画に関わる変更は、`make install`（sudo が要るのでユーザーに頼む）のあと実際に録画して確かめる（[docs/development.md](docs/development.md) の「録画を試す」）

コンパイラの警告は 0 を保つ（FFmpeg のヘッダーと `AudioRingBuffer` の既存の警告を除く）。SonarCloud の品質ゲートも通す。

## ブランチとリリース

- `main` に直接コミットする。リモートは `origin`。
- `Source/`、`Resources/`、`CMakeLists.txt` の変更を `main` に push すると、`main` → `release` の PR が自動で作られる（すでに開いていれば更新される）。ドキュメントだけの変更では作られず、リリースも要らない。
- **その PR をマージするとリリースされる。** 指示がない限りマージしない。
- リリースすると、`.pkg` が S3（`auditive-dsp-downloads/dawcast/`）に上がり、`v<バージョン>` のタグが付く。GitHub のリリースページは作らない。変更点は `CHANGELOG.md` に書く。
- バージョンは `CMakeLists.txt` の `project()` で上げる。ベータの間は `DAWCAST_VERSION_SUFFIX` を `-beta` にする。同じバージョンのタグがあると、リリースは止まる。
- 署名、`.pkg` の作成、Apple の公証は `scripts/package_macos.sh` が行う。手元でも同じものを動かせる。証明書と公証用のキーは GitHub の環境 `release` のシークレットにあり、`release` ブランチからだけ読める。証明書の期限は 2028-01-29。
