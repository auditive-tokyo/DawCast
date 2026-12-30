#include "AudioFileTrack.h"
#include <algorithm>
#include <cmath>

bool AudioFileTrack::open(const juce::File &file, double sampleRate,
                          int numChannels) {
  constexpr int kBits = 24;
  outputFile = file;
  rate = sampleRate;
  channels = numChannels;

  auto fileStream = file.createOutputStream();
  if (fileStream == nullptr)
    return false;
  std::unique_ptr<juce::OutputStream> stream = std::move(fileStream);
  writer = juce::WavAudioFormat().createWriterFor(
      stream, juce::AudioFormatWriterOptions()
                  .withSampleRate(sampleRate)
                  .withNumChannels(numChannels)
                  .withBitsPerSample(kBits));
  if (writer == nullptr)
    return false;
  juce::Logger::writeToLog("AudioFileTrack: opened " + file.getFileName());
  return true;
}

void AudioFileTrack::setStartTime(double hostSecs) {
  if (startSecs < 0.0)
    startSecs = hostSecs;
}

void AudioFileTrack::write(const juce::AudioBuffer<float> &chunk,
                           double hostSecs) {
  const int numSamples = chunk.getNumSamples();
  if (startSecs < 0.0) {
    // 開始時刻は最大でも 1.5 秒ほどで決まる
    if (pendingSamples == 0)
      pendingSecs = hostSecs;
    if (pending.getNumSamples() < pendingSamples + numSamples)
      pending.setSize(channels, (pendingSamples + numSamples) * 2, true, true);
    for (int ch = 0; ch < channels; ++ch)
      pending.copyFrom(ch, pendingSamples, chunk, ch, 0, numSamples);
    pendingSamples += numSamples;
    return;
  }

  if (pendingSamples > 0) {
    const juce::AudioBuffer<float> early(pending.getArrayOfWritePointers(),
                                         channels, pendingSamples);
    pendingSamples = 0; // 下の呼び出しで、ここにもう一度入らないように
    write(early, pendingSecs);
    pending.setSize(0, 0);
  }

  int skip = 0;
  if (!aligned) {
    // 一度だけ位置を決める。以降は届いた順に続けて書く（映像と同じ時計）。
    const auto offset =
        static_cast<int64_t>(std::llround((hostSecs - startSecs) * rate));
    if (offset + numSamples <= 0)
      return; // 全部が開始時刻より前
    if (offset > 0)
      appendSilence(offset);
    else
      skip = static_cast<int>(-offset);
    aligned = true;
    juce::Logger::writeToLog("AudioFileTrack: aligned, offset=" +
                             juce::String(offset) + " samples");
  }
  append(chunk, skip, numSamples - skip);
}

void AudioFileTrack::append(const juce::AudioBuffer<float> &source,
                            int startSample, int numSamples) {
  if (writer == nullptr || numSamples <= 0)
    return;
  for (int ch = 0; ch < channels; ++ch) {
    const float *samples = source.getReadPointer(ch, startSample);
    for (int i = 0; i < numSamples; ++i) {
      const float level = std::abs(samples[i]);
      peak = std::max(peak, level);
      if (level > 1.0f)
        ++overs;
    }
  }
  if (!writer->writeFromAudioSampleBuffer(source, startSample, numSamples) &&
      !writeFailed) {
    writeFailed = true;
    juce::Logger::writeToLog("AudioFileTrack: write failed (disk full?)");
  }
  written += numSamples;
}

void AudioFileTrack::appendSilence(int64_t numSamples) {
  constexpr int kBlock = 4096;
  juce::AudioBuffer<float> silence(channels, kBlock);
  silence.clear();
  while (numSamples > 0) {
    const auto count = static_cast<int>(std::min<int64_t>(numSamples, kBlock));
    append(silence, 0, count);
    numSamples -= count;
  }
}

int64_t AudioFileTrack::lastVideoSlot(int fps) const noexcept {
  if (written == 0)
    return -1;
  return static_cast<int64_t>(
             std::ceil(static_cast<double>(written) * fps / rate)) -
         1;
}

void AudioFileTrack::finish(int64_t slot, int fps) {
  if (writer == nullptr)
    return;
  const auto end = static_cast<int64_t>(
      std::llround(static_cast<double>(slot + 1) * rate / fps));
  appendSilence(end - written);
  writer.reset(); // ヘッダーを書いて閉じる

  const double peakDb = juce::Decibels::gainToDecibels(peak, -144.0f);
  juce::Logger::writeToLog(
      "AudioFileTrack: samples=" + juce::String(written) + " inputPeak=" +
      juce::String(peakDb, 2) + " dBFS inputOvers=" + juce::String(overs));
}
