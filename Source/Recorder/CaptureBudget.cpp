#include "CaptureBudget.h"
#include <VideoToolbox/VideoToolbox.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

namespace {

/** 専用回路だけを使う ProRes 422 LT のセッションを作る。使えなければ nullptr。 */
VTCompressionSessionRef
createProResSession(int width, int height,
                    std::atomic<int64_t> *encodedFrames = nullptr) {
  const void *key =
      kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder;
  const void *value = kCFBooleanTrue;
  CFDictionaryRef spec = CFDictionaryCreate(
      kCFAllocatorDefault, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
  VTCompressionSessionRef session = nullptr;
  const OSStatus status = VTCompressionSessionCreate(
      kCFAllocatorDefault, width, height, kCMVideoCodecType_AppleProRes422LT,
      spec, nullptr, nullptr,
      [](void *counter, void *, OSStatus result, VTEncodeInfoFlags,
         CMSampleBufferRef sample) {
        // 圧縮した結果は使わない。捨てられたコマを含めないよう、成功した数だけ数える
        if (counter != nullptr && result == noErr && sample != nullptr)
          static_cast<std::atomic<int64_t> *>(counter)->fetch_add(1);
      },
      encodedFrames, &session);
  CFRelease(spec);
  if (status != noErr)
    return nullptr;
  VTSessionSetProperty(session, kVTCompressionPropertyKey_RealTime,
                       kCFBooleanTrue);
  return session;
}

void destroySession(VTCompressionSessionRef session) {
  VTCompressionSessionInvalidate(session);
  CFRelease(session);
}

/** BGRA の試験用の絵。細かい模様を入れて、軽すぎない負荷にする。 */
CVPixelBufferRef createTestImage(int width, int height, int seed) {
  CVPixelBufferRef image = nullptr;
  if (CVPixelBufferCreate(kCFAllocatorDefault, static_cast<size_t>(width),
                          static_cast<size_t>(height), kCVPixelFormatType_32BGRA,
                          nullptr, &image) != kCVReturnSuccess)
    return nullptr;
  CVPixelBufferLockBaseAddress(image, 0);
  auto *base = static_cast<uint8_t *>(CVPixelBufferGetBaseAddress(image));
  if (base == nullptr) {
    CVPixelBufferUnlockBaseAddress(image, 0);
    CVPixelBufferRelease(image);
    return nullptr;
  }
  const size_t stride = CVPixelBufferGetBytesPerRow(image);
  for (int y = 0; y < height; ++y) {
    auto *row = reinterpret_cast<uint32_t *>( // NOSONAR - 32-bit pixels
        base + static_cast<size_t>(y) * stride);
    for (int x = 0; x < width; ++x)
      row[x] = 0xff000000u |
               (static_cast<uint32_t>((x + seed) * 7919 + y * 104729) & 0x3f3f3fu);
  }
  CVPixelBufferUnlockBaseAddress(image, 0);
  return image;
}

} // namespace

bool CaptureBudget::hasProResHardware() {
  VTCompressionSessionRef session = createProResSession(1280, 720);
  if (session == nullptr)
    return false;
  destroySession(session);
  return true;
}

double CaptureBudget::measureProResPixelsPerSecond() {
  constexpr int kWidth = 1920;
  constexpr int kHeight = 1080;
  constexpr int kSessions = 4; // 録画と同じく、複数を同時に使う
  constexpr int kFrames = 120;

  std::atomic<int64_t> encodedFrames{0};
  std::vector<VTCompressionSessionRef> sessions;
  for (int i = 0; i < kSessions; ++i)
    if (auto *session = createProResSession(kWidth, kHeight, &encodedFrames))
      sessions.push_back(session);
  std::array<CVPixelBufferRef, 4> images{};
  for (size_t i = 0; i < images.size(); ++i)
    images[i] = createTestImage(kWidth, kHeight, static_cast<int>(i) * 17);
  const bool ready =
      !sessions.empty() && std::all_of(images.begin(), images.end(),
                                       [](auto *image) { return image != nullptr; });

  double pixelsPerSecond = 0.0;
  if (ready) {
    const double startMs = juce::Time::getMillisecondCounterHiRes();
    for (int frame = 0; frame < kFrames; ++frame)
      for (auto *session : sessions)
        VTCompressionSessionEncodeFrame(
            session, images[static_cast<size_t>(frame) % images.size()],
            CMTimeMake(frame, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
    for (auto *session : sessions)
      VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
    const double seconds =
        (juce::Time::getMillisecondCounterHiRes() - startMs) / 1000.0;
    pixelsPerSecond = static_cast<double>(kWidth) * kHeight *
                      static_cast<double>(encodedFrames.load()) / seconds;
  }

  for (auto *session : sessions)
    destroySession(session);
  for (auto *image : images)
    CVPixelBufferRelease(image);
  return pixelsPerSecond;
}

double
CaptureBudget::measureWriteBytesPerSecond(const juce::File &directory) {
  constexpr size_t kChunk = 8 * 1024 * 1024;
  constexpr int kMaxChunks = 64; // 最大 512 MB
  constexpr double kMaxSeconds = 1.0;

  const juce::File file =
      directory.getNonexistentChildFile(".dawcast-speed-test", ".tmp", false);
  const int fd = ::open(file.getFullPathName().toRawUTF8(),
                        O_CREAT | O_EXCL | O_WRONLY, 0600);
  if (fd < 0)
    return 0.0;
  fcntl(fd, F_NOCACHE, 1); // メモリのキャッシュではなく、ディスクの速さを測る

  std::vector<char> data(kChunk);
  juce::Random random(1);
  random.fillBitsRandomly(data.data(), data.size());

  const double startMs = juce::Time::getMillisecondCounterHiRes();
  double written = 0.0;
  double seconds = 0.0;
  for (int i = 0; i < kMaxChunks && seconds < kMaxSeconds; ++i) {
    const auto count = ::write(fd, data.data(), data.size());
    if (count <= 0)
      break;
    written += static_cast<double>(count);
    seconds = (juce::Time::getMillisecondCounterHiRes() - startMs) / 1000.0;
  }
  fsync(fd);
  seconds = (juce::Time::getMillisecondCounterHiRes() - startMs) / 1000.0;
  ::close(fd);
  file.deleteFile();
  return seconds > 0.0 ? written / seconds : 0.0;
}

double CaptureBudget::usablePixelsPerSecond(double encodePixelsPerSecond,
                                            double writeBytesPerSecond) noexcept {
  constexpr double kEncodeMargin = 0.75;
  constexpr double kWriteMargin = 0.6;
  return std::min(encodePixelsPerSecond * kEncodeMargin,
                  writeBytesPerSecond * 8.0 * kWriteMargin /
                      kProResLTBitsPerPixel);
}
