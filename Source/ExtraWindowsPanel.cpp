#include "ExtraWindowsPanel.h"
#include <algorithm>

ExtraWindowsPanel::ExtraWindowsPanel(DawCastProcessor &p) : processorRef(p) {
  title.setFont(juce::FontOptions(13.0f));
  refreshButton.onClick = [this] { refresh(); };
  list.setModel(this);
  list.setRowHeight(22);
  list.setColour(juce::ListBox::backgroundColourId,
                 juce::Colours::black.withAlpha(0.25f));
  summary.setFont(juce::FontOptions(11.0f));
  summary.setJustificationType(juce::Justification::topLeft);
  summary.setMinimumHorizontalScale(1.0f);

  addAndMakeVisible(title);
  addAndMakeVisible(refreshButton);
  addAndMakeVisible(list);
  addAndMakeVisible(summary);

  shownRevision = processorRef.getWindowListRevision();
  available = processorRef.getWindowList();
  rebuildRows();
  // 前に選んだウィンドウがあるときだけ、開いているかをすぐに確かめる。
  // 使わない人には、性能の測定を走らせない。
  if (!processorRef.getSelectedWindows().empty())
    refresh();
}

ExtraWindowsPanel::~ExtraWindowsPanel() { list.setModel(nullptr); }

void ExtraWindowsPanel::resized() {
  auto area = getLocalBounds();
  auto top = area.removeFromTop(22);
  refreshButton.setBounds(top.removeFromRight(72));
  title.setBounds(top);
  area.removeFromTop(2);
  summary.setBounds(area.removeFromBottom(30));
  list.setBounds(area);
}

void ExtraWindowsPanel::refresh() {
  if (processorRef.requestWindowList())
    summary.setText("Checking windows and speed...", juce::dontSendNotification);
}

void ExtraWindowsPanel::update(bool canEdit) {
  if (editable != canEdit) {
    editable = canEdit;
    refreshButton.setEnabled(canEdit);
    list.repaint();
  }
  if (const int revision = processorRef.getWindowListRevision();
      revision != shownRevision) {
    shownRevision = revision;
    available = processorRef.getWindowList();
    rebuildRows();
  }
}

void ExtraWindowsPanel::rebuildRows() {
  // 選んであるウィンドウを、今開いているものに対応させる（ID が変わっていれば直す）。
  // 同じタイトルのウィンドウが 2 つあることもあるので、ID が合うものを優先し、
  // 一度対応させたものは候補から外す。
  auto selected = processorRef.getSelectedWindows();
  std::vector<Row> missing;
  auto candidates = available.windows;
  for (auto &window : selected) {
    auto match = std::find_if(
        candidates.begin(), candidates.end(),
        [&](const auto &candidate) { return candidate.id == window.id; });
    if (match == candidates.end())
      match = std::find_if(candidates.begin(), candidates.end(),
                           [&](const auto &candidate) {
                             return candidate.bundleId == window.bundleId &&
                                    candidate.title == window.title;
                           });
    if (match == candidates.end()) {
      missing.push_back({window, false});
      continue;
    }
    window = *match;
    candidates.erase(match);
  }
  processorRef.setSelectedWindows(selected);

  rows.clear();
  for (const auto &window : available.windows)
    rows.push_back({window, true});
  // DAW のウィンドウ（プラグイン）を先に並べる
  const juce::String host = DawCastProcessor::getHostBundleID();
  std::stable_partition(rows.begin(), rows.end(), [&](const Row &row) {
    return row.window.bundleId == host;
  });
  rows.insert(rows.end(), missing.begin(), missing.end());

  list.updateContent();
  list.repaint();
  updateSummary();
}

bool ExtraWindowsPanel::canAdd(const Row &row) const {
  const auto selected = processorRef.getSelectedWindows();
  if (!row.open || !available.supported ||
      static_cast<int>(selected.size()) >= DawCastProcessor::kMaxExtraWindows)
    return false;
  double pixels = row.window.pixels();
  for (const auto &window : selected)
    pixels += window.pixels();
  return pixels <= available.windowPixelBudget;
}

void ExtraWindowsPanel::listBoxItemClicked(int index, const juce::MouseEvent &) {
  if (!editable || !juce::isPositiveAndBelow(index, getNumRows()))
    return;
  const Row &row = rows[static_cast<size_t>(index)];
  auto selected = processorRef.getSelectedWindows();
  const auto it = std::find_if(
      selected.begin(), selected.end(),
      [&](const auto &window) { return window.id == row.window.id; });
  if (it != selected.end())
    selected.erase(it);
  else if (canAdd(row))
    selected.push_back(row.window);
  else
    return;
  processorRef.setSelectedWindows(selected);
  // 開いていないウィンドウの行は、選択を外したら要らないので作り直す
  rebuildRows();
}

void ExtraWindowsPanel::paintListBoxItem(int index, juce::Graphics &g,
                                         int width, int height, bool) {
  if (!juce::isPositiveAndBelow(index, getNumRows()))
    return;
  const Row &row = rows[static_cast<size_t>(index)];
  const auto selected = processorRef.getSelectedWindows();
  const bool ticked = std::any_of(
      selected.begin(), selected.end(),
      [&](const auto &window) { return window.id == row.window.id; });
  const bool enabled = editable && (ticked || canAdd(row));

  getLookAndFeel().drawTickBox(g, *this, 4.0f, 3.0f, 16.0f, 16.0f, ticked,
                               enabled, false, false);
  juce::String text = row.window.label();
  if (!row.open)
    text += "  (not open)";
  g.setColour(juce::Colours::white.withAlpha(enabled ? 0.95f : 0.35f));
  g.setFont(juce::FontOptions(12.0f));
  g.drawText(text, 26, 0, width - 30, height, juce::Justification::centredLeft,
             true);
}

void ExtraWindowsPanel::updateSummary() {
  const auto selected = processorRef.getSelectedWindows();
  juce::String text;
  if (available.error.isNotEmpty())
    text = available.error == "screen_recording_permission_denied"
               ? "Allow screen recording for DawCastRecorder, then Refresh."
               : available.error;
  else if (shownRevision == 0)
    text = "Press Refresh to choose windows to record as separate files.";
  else if (!available.supported)
    text = "This Mac has no ProRes encoder, so only one screen can be recorded.";
  else if (selected.empty())
    text = "Tick windows to record them as separate files, in sync.";
  else {
    // 開いていないウィンドウは録画されないので、数に入れない
    double pixels = available.mainPixels;
    int files = 1;
    for (const auto &row : rows) {
      const bool ticked = std::any_of(
          selected.begin(), selected.end(),
          [&](const auto &window) { return window.id == row.window.id; });
      if (!row.open || !ticked)
        continue;
      pixels += row.window.pixels();
      ++files;
    }
    constexpr double kFps = 60.0;
    const double bytesPerMinute = pixels * kFps * available.bytesPerPixel * 60.0;
    const auto minutes = static_cast<int>(available.freeBytes / bytesPerMinute);
    text = juce::String(files) +
           " silent videos (ProRes 422 LT) + Audio.wav\nDisk space for at least " +
           juce::String(minutes) + " min.";
  }
  summary.setText(text, juce::dontSendNotification);
}
