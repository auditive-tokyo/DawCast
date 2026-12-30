#pragma once
#include <juce_core/juce_core.h>

/**
 * OutputManager
 *
 * 録画ファイルの保存先・命名規則を管理する。
 * デフォルト保存先: ~/Movies/DawCast/
 */
class OutputManager {
public:
  OutputManager();

  /** 録画ファイルの保存先ディレクトリを設定する。 */
  void setOutputDirectory(const juce::File &dir);

  juce::File getOutputDirectory() const noexcept;

  /**
   * 次の録画ファイルパスを生成して返す。
   * 例: ~/Movies/DawCast/DawCast_2026-05-01_143022.mp4
   */
  juce::File generateOutputFile(bool useMov = false) const; // true = .mov、false = .mp4

  /** 複数画面の録画で、音だけを書くファイルの名前。 */
  static constexpr const char *kAudioFileName = "Audio.wav";

  /**
   * 複数画面の録画のファイルパスを作る。録画ごとにフォルダを 1 つ作り、
   * その中に番号と画面の名前を付けて並べる。フォルダを作れなければ空を返す。
   * 例: ~/Movies/DawCast/DawCast_2026-05-01_143022/01_Screen.mov
   */
  juce::Array<juce::File>
  generateOutputFiles(const juce::StringArray &sourceNames) const;

private:
  juce::File outputDirectory;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OutputManager)
};
