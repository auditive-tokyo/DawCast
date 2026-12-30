#include "OutputManager.h"

OutputManager::OutputManager() {
  outputDirectory =
      juce::File::getSpecialLocation(juce::File::userMoviesDirectory)
          .getChildFile("DawCast");
  outputDirectory.createDirectory();
}

void OutputManager::setOutputDirectory(const juce::File &dir) {
  outputDirectory = dir;
  outputDirectory.createDirectory();
}

juce::File OutputManager::getOutputDirectory() const noexcept {
  return outputDirectory;
}

static juce::String timestampedName() {
  const juce::Time now = juce::Time::getCurrentTime();
  return "DawCast_" + juce::String::formatted(
      "%04d-%02d-%02d_%02d%02d%02d", now.getYear(), now.getMonth() + 1,
      now.getDayOfMonth(), now.getHours(), now.getMinutes(), now.getSeconds());
}

juce::File OutputManager::generateOutputFile(bool useMov) const {
  return outputDirectory.getChildFile(timestampedName() +
                                      (useMov ? ".mov" : ".mp4"));
}

juce::Array<juce::File>
OutputManager::generateOutputFiles(const juce::StringArray &sourceNames) const {
  const juce::File folder = outputDirectory.getChildFile(timestampedName());
  if (folder.createDirectory().failed())
    return {};

  constexpr int kMaxNameLength = 60;
  juce::Array<juce::File> files;
  for (int i = 0; i < sourceNames.size(); ++i) {
    const juce::String name =
        juce::File::createLegalFileName(sourceNames[i].replaceCharacter('/', '-'))
            .substring(0, kMaxNameLength)
            .trim();
    files.add(folder.getChildFile(juce::String(i + 1).paddedLeft('0', 2) + "_" +
                                  name + ".mov"));
  }
  return files;
}
