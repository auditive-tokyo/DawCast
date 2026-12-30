#pragma once
#include "PluginProcessor.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

/**
 * ExtraWindowsPanel
 *
 * いっしょに録画するウィンドウ（プラグイン、メーターなど）を選ぶ欄。
 * 一覧は録画アプリから受け取る。この Mac で録画しきれない大きさになる
 * ウィンドウは選べない。
 */
class ExtraWindowsPanel : public juce::Component, private juce::ListBoxModel {
public:
  explicit ExtraWindowsPanel(DawCastProcessor &);
  ~ExtraWindowsPanel() override;

  void resized() override;

  /** 録画アプリに一覧を頼む。初回は性能の測定に 2 秒ほどかかる。 */
  void refresh();

  /** 録画アプリから一覧が届いていたら表示に反映する。タイマーから呼ぶ。 */
  void update(bool canEdit);

private:
  struct Row {
    IPCClient::WindowSource window;
    bool open = false; ///< false = 選んであるが、今は開いていない
  };

  int getNumRows() override { return static_cast<int>(rows.size()); }
  void paintListBoxItem(int row, juce::Graphics &g, int width, int height,
                        bool selected) override;
  void listBoxItemClicked(int row, const juce::MouseEvent &) override;

  void rebuildRows();
  void updateSummary();
  bool canAdd(const Row &row) const;

  DawCastProcessor &processorRef;
  juce::Label title{{}, "Extra windows"};
  juce::TextButton refreshButton{"Refresh"};
  juce::ListBox list;
  juce::Label summary;

  std::vector<Row> rows;
  DawCastProcessor::WindowList available;
  int shownRevision = 0;
  bool editable = true;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ExtraWindowsPanel)
};
