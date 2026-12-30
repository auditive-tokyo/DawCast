#include "CaptureTrack.h"

bool CaptureTrack::open(const FFmpegMuxer::Settings &settings) {
  muxSettings = settings;
  const juce::ScopedLock sl(muxerLock);
  return muxer.open(settings);
}

void CaptureTrack::startCapture(ScreenRecorder::Config config) {
  config.fps = muxSettings.fps;
  config.width = muxSettings.width;
  config.height = muxSettings.height;
  config.pixelFormat = FFmpegMuxer::inputPixelFormat(muxSettings.useProRes);

  accepting.store(true);
  recorder.setFrameCallback(
      [weak = weak_from_this()](CMSampleBufferRef sampleBuffer, double ts) {
        if (const auto self = weak.lock())
          self->handleFrame(sampleBuffer, ts);
      });
  recorder.startRecording(config);
}

void CaptureTrack::handleFrame(CMSampleBufferRef sampleBuffer,
                               double hostSecs) {
  CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sampleBuffer);
  const juce::ScopedLock sl(muxerLock);
  if (!accepting.load())
    return;
  if (pixels == nullptr) {
    // 画面に変化がない（SCFrameStatusIdle）。前のフレームを複製して fps を保つ
    muxer.repeatLastVideoFrame(hostSecs);
    return;
  }
  muxer.writeVideoFrame(pixels, hostSecs);
  receivedFrame.store(true);
}

void CaptureTrack::stopCapture() {
  recorder.stopRecording();
  const juce::ScopedLock sl(muxerLock);
  accepting.store(false);
}

void CaptureTrack::setStartTime(double hostSecs) {
  const juce::ScopedLock sl(muxerLock);
  muxer.setStartTime(hostSecs);
}

void CaptureTrack::writeAudio(const juce::AudioBuffer<float> &chunk,
                              double hostSecs) {
  const juce::ScopedLock sl(muxerLock);
  muxer.writeAudioSamples(chunk, hostSecs);
}

void CaptureTrack::fillVideoUpTo(double hostSecs) {
  const juce::ScopedLock sl(muxerLock);
  muxer.fillVideoUpTo(hostSecs);
}

int64_t CaptureTrack::lastVideoSlot() const {
  const juce::ScopedLock sl(muxerLock);
  return muxer.lastVideoSlot();
}

void CaptureTrack::finish(int64_t slot) {
  const juce::ScopedLock sl(muxerLock);
  muxer.padVideoTo(slot);
  muxer.close();
}
