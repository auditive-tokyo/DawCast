#pragma once
#include <juce_core/juce_core.h>

/**
 * CaptureBudget
 *
 * この Mac で同時に何画面まで録画できるかを見積もる。
 * 負荷は画面の枚数ではなく、画素数の合計で決まる。
 */
namespace CaptureBudget {

/** ProRes 422 LT の 1 画素あたりのビット数（規格の目安: 1080p30 で 102 Mbps）。
 *  動きや細かい模様が少ない画面では、実際のデータ量はこれより小さい。 */
constexpr double kProResLTBitsPerPixel = 102.0e6 / (1920.0 * 1080.0 * 30.0);

/** ProRes の専用回路があるか。M1（無印）にはない。 */
bool hasProResHardware();

/** ProRes 422 LT で 1 秒に圧縮できる画素数を測る（1 秒ほどかかる）。
 *  専用回路がなければ 0。 */
double measureProResPixelsPerSecond();

/** フォルダに 1 秒に書き込めるバイト数を測る（一時ファイルを書いて消す）。
 *  書けなければ 0。 */
double measureWriteBytesPerSecond(const juce::File &directory);

/** 録画に使ってよい、1 秒あたりの画素数。DAW などの負荷と揺らぎの分を残す。 */
double usablePixelsPerSecond(double encodePixelsPerSecond,
                             double writeBytesPerSecond) noexcept;

} // namespace CaptureBudget
