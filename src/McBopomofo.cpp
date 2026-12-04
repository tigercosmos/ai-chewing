// Copyright (c) 2022 and onwards The McBopomofo Authors.
//
// Permission is hereby granted, free of charge, to any person
// obtaining a copy of this software and associated documentation
// files (the "Software"), to deal in the Software without
// restriction, including without limitation the rights to use,
// copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following
// conditions:
//
// The above copyright notice and this permission notice shall be
// included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
// EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
// OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
// NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
// HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
// WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
// OTHER DEALINGS IN THE SOFTWARE.

#include "McBopomofo.h"

#include <fcitx-utils/i18n.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/surroundingtext.h>
#include <fcitx/userinterfacemanager.h>
#include <fmt/format.h>
#include <notifications_public.h>  // from fcitx-module/notifications

#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Format.h"
#include "Key.h"
#include "LlmCorrection.h"
#include "Log.h"
#include "UTF8Helper.h"

namespace McBopomofo {

constexpr char kConfigPath[] = "conf/aichewing.conf";

// These two are used to determine whether Shift-[1-9] is pressed.
constexpr int kFcitxRawKeycode_1 = 10;
constexpr int kFcitxRawKeycode_9 = 18;

// For determining whether Shift-Enter is pressed in the candidate panel.
constexpr int kFcitxRawKeycode_Enter = 36;

// Fctix5 notification timeout, in milliseconds.
constexpr int32_t kFcitx5NotificationTimeoutInMs = 1000;

// If a horizontal panel contains a candidate that's longer than this number,
// the panel will be changed to a vertical panel.
constexpr size_t kForceVerticalCandidateThreshold = 8;

// How much of the text before the cursor is remembered for proofreading.
constexpr size_t kMaxRecentTextCodePoints = 300;
// How much of the remembered text is proofread at a time.
constexpr size_t kProofreadingTargetCodePoints = 200;
// How much of the text that was typed here is given to the LLM as context,
// when the application doesn't report its text or the user doesn't want it
// sent.
constexpr size_t kTypedContextCodePoints = 60;
// A correction that needs more deletion than this is not applied.
constexpr size_t kMaxProofreadingDeletedCodePoints = 200;
constexpr uint64_t kProofreadingDelayUsec = 600ULL * 1000;
constexpr uint64_t kSuggestionNoticeUsec = 12ULL * 1000 * 1000;
constexpr uint64_t kShortNoticeUsec = 2500ULL * 1000;
constexpr uint64_t kWaitingNoticeUsec = 30ULL * 1000 * 1000;
constexpr uint64_t kUsecPerMsec = 1000;
// After this many failures in a row, the LLM is left alone for a while.
constexpr int kMaxLlmConsecutiveFailures = 3;
constexpr uint64_t kLlmRetryDelayUsec = 60ULL * 1000 * 1000;
constexpr int32_t kLlmFailureNotificationTimeoutInMs = 8000;

static Key MapFcitxKey(const fcitx::Key& key, const fcitx::Key& origKey) {
  bool shiftPressed = key.states() & fcitx::KeyState::Shift;
  bool ctrlPressed = key.states() & fcitx::KeyState::Ctrl;

  // CapsLock state only exists in the original key, so we have to use the
  // origKey variable to check for the state.
  if (origKey.states() & fcitx::KeyState::CapsLock) {
    // When we enter the branch, it means the user want to input Chinese using
    // Bopomofo even when Caps Lock is on, so we swap the uppercase and
    // lowercase letters here.
    fcitx::KeySym sym = key.sym();
    if (sym >= 'A' && sym <= 'Z') {
      return Key::asciiKey(sym + 'a' - 'A',
                           key.states() & fcitx::KeyState::Shift,
                           key.states() & fcitx::KeyState::Ctrl);
    }
    if (sym >= 'a' && sym <= 'z') {
      return Key::asciiKey(sym + 'A' - 'a',
                           key.states() & fcitx::KeyState::Shift,
                           key.states() & fcitx::KeyState::Ctrl);
    }
  }

  if (key.isSimple()) {
    return Key::asciiKey(key.sym(), false);
  }

  if (ctrlPressed && !shiftPressed) {
    switch (key.sym()) {
      case FcitxKey_comma:
        return Key::asciiKey(',', shiftPressed, ctrlPressed);
      case FcitxKey_period:
        return Key::asciiKey('.', shiftPressed, ctrlPressed);
      case FcitxKey_1:
        return Key::asciiKey('!', shiftPressed, ctrlPressed);
      case FcitxKey_slash:
        return Key::asciiKey('/', shiftPressed, ctrlPressed);
      case FcitxKey_semicolon:
        return Key::asciiKey(';', shiftPressed, ctrlPressed);
      case FcitxKey_apostrophe:
        return Key::asciiKey('\'', shiftPressed, ctrlPressed);
      case FcitxKey_backslash:
        return Key::asciiKey('\\', shiftPressed, ctrlPressed);
      default:
        break;
    }
  }

  switch (key.sym()) {
    case FcitxKey_BackSpace:
      return Key::asciiKey(Key::BACKSPACE, shiftPressed, ctrlPressed);
    case FcitxKey_Return:
      return Key::asciiKey(Key::RETURN, shiftPressed, ctrlPressed);
    case FcitxKey_KP_Enter:
      return Key::asciiKey(Key::RETURN, shiftPressed, ctrlPressed, true);
    case FcitxKey_Escape:
      return Key::asciiKey(Key::ESC, shiftPressed, ctrlPressed);
    case FcitxKey_space:
      // This path is taken when Shift is pressed--no longer a "simple" key.
      return Key::asciiKey(Key::SPACE, shiftPressed, ctrlPressed);
    case FcitxKey_Delete:
      return Key::asciiKey(Key::DELETE, shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Delete:
      return Key::asciiKey(Key::DELETE, shiftPressed, ctrlPressed);
    case FcitxKey_Tab:
      return Key::asciiKey(Key::TAB, shiftPressed, ctrlPressed);
    case FcitxKey_Left:
      return Key::namedKey(Key::KeyName::LEFT, shiftPressed, ctrlPressed);
    case FcitxKey_KP_Left:
      return Key::namedKey(Key::KeyName::LEFT, shiftPressed, ctrlPressed, true);
    case FcitxKey_Right:
      return Key::namedKey(Key::KeyName::RIGHT, shiftPressed, ctrlPressed);
    case FcitxKey_KP_Right:
      return Key::namedKey(Key::KeyName::RIGHT, shiftPressed, ctrlPressed,
                           true);
    case FcitxKey_Home:
      return Key::namedKey(Key::KeyName::HOME, shiftPressed, ctrlPressed);
    case FcitxKey_KP_Home:
      return Key::namedKey(Key::KeyName::HOME, shiftPressed, ctrlPressed, true);
    case FcitxKey_End:
      return Key::namedKey(Key::KeyName::END, shiftPressed, ctrlPressed);
    case FcitxKey_KP_End:
      return Key::namedKey(Key::KeyName::END, shiftPressed, ctrlPressed, true);
    case FcitxKey_Up:
      return Key::namedKey(Key::KeyName::UP, shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Up:
      return Key::namedKey(Key::KeyName::UP, shiftPressed, ctrlPressed);
    case FcitxKey_Down:
      return Key::namedKey(Key::KeyName::DOWN, shiftPressed, ctrlPressed);
    case FcitxKey_KP_Down:
      return Key::namedKey(Key::KeyName::DOWN, shiftPressed, ctrlPressed, true);
    default:
      break;
  }

  switch (key.sym()) {
    case FcitxKey_KP_0:
      return Key::asciiKey('0', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_1:
      return Key::asciiKey('1', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_2:
      return Key::asciiKey('2', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_3:
      return Key::asciiKey('3', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_4:
      return Key::asciiKey('4', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_5:
      return Key::asciiKey('5', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_6:
      return Key::asciiKey('6', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_7:
      return Key::asciiKey('7', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_8:
      return Key::asciiKey('8', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_9:
      return Key::asciiKey('9', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Decimal:
      return Key::asciiKey('.', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Add:
      return Key::asciiKey('+', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Subtract:
      return Key::asciiKey('-', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Multiply:
      return Key::asciiKey('*', shiftPressed, ctrlPressed, true);
    case FcitxKey_KP_Divide:
      return Key::asciiKey('/', shiftPressed, ctrlPressed, true);

    default:
      break;
  }

  return Key{};
}

// The candidate word for the standard candidates.
class McBopomofoCandidateWord : public fcitx::CandidateWord {
 public:
  McBopomofoCandidateWord(fcitx::Text displayText,
                          InputStates::ChoosingCandidate::Candidate candidate,
                          size_t originalCursor,
                          std::shared_ptr<KeyHandler> keyHandler,
                          KeyHandler::StateCallback callback)
      : fcitx::CandidateWord(std::move(displayText)),
        candidate_(std::move(candidate)),
        originalCursor_(originalCursor),
        keyHandler_(std::move(keyHandler)),
        stateCallback_(std::move(callback)) {}

  void select(fcitx::InputContext* /*unused*/) const override {
    keyHandler_->candidateSelected(candidate_, originalCursor_, stateCallback_);
  }

 private:
  InputStates::ChoosingCandidate::Candidate candidate_;
  size_t originalCursor_;
  std::shared_ptr<KeyHandler> keyHandler_;
  KeyHandler::StateCallback stateCallback_;
};

// The candidate word for the associated phrases for McBopomofo mode.
class McBopomofoAssociatedPhraseCandidateWord : public fcitx::CandidateWord {
 public:
  McBopomofoAssociatedPhraseCandidateWord(
      fcitx::Text displayText,
      InputStates::ChoosingCandidate::Candidate associatedPhraseCandidate,
      std::string overrideReading, std::string overrideValue,
      size_t cursorIndex, std::shared_ptr<KeyHandler> keyHandler,
      KeyHandler::StateCallback callback)
      : fcitx::CandidateWord(std::move(displayText)),
        associatedPhraseCandidate_(std::move(associatedPhraseCandidate)),
        keyHandler_(std::move(keyHandler)),
        stateCallback_(std::move(callback)),
        overrideReading_(std::move(overrideReading)),
        overrideValue_(std::move(overrideValue)),
        cursorIndex_(cursorIndex) {}

  void select(fcitx::InputContext* /*unused*/) const override {
    keyHandler_->candidateAssociatedPhraseSelected(
        cursorIndex_, associatedPhraseCandidate_, overrideReading_,
        overrideValue_, stateCallback_);
  }

 private:
  InputStates::ChoosingCandidate::Candidate associatedPhraseCandidate_;
  std::shared_ptr<KeyHandler> keyHandler_;
  KeyHandler::StateCallback stateCallback_;
  std::string overrideReading_;
  std::string overrideValue_;
  size_t cursorIndex_;
};

class McBopomofoDictionaryServiceWord : public fcitx::CandidateWord {
 public:
  McBopomofoDictionaryServiceWord(
      fcitx::Text displayText, size_t index,
      InputStates::SelectingDictionary* currentState,
      std::shared_ptr<KeyHandler> keyHandler,
      KeyHandler::StateCallback callback)
      : fcitx::CandidateWord(std::move(displayText)),
        index_(index),
        currentState_(currentState),
        keyHandler_(std::move(keyHandler)),
        stateCallback_(std::move(callback)) {}

  void select(fcitx::InputContext* /*unused*/) const override {
    keyHandler_->dictionaryServiceSelected(
        currentState_->selectedPhrase, index_, currentState_, stateCallback_);
  }

 private:
  size_t index_;
  InputStates::SelectingDictionary* currentState_;
  std::shared_ptr<KeyHandler> keyHandler_;
  KeyHandler::StateCallback stateCallback_;
};

class McBopomofoFeatureWord : public fcitx::CandidateWord {
 public:
  McBopomofoFeatureWord(fcitx::Text displayText, size_t index,
                        InputStates::SelectingFeature* currentState,
                        std::shared_ptr<KeyHandler> keyHandler,
                        KeyHandler::StateCallback callback)
      : fcitx::CandidateWord(std::move(displayText)),
        index_(index),
        currentState_(currentState),
        keyHandler_(std::move(keyHandler)),
        stateCallback_(std::move(callback)) {}

  void select(fcitx::InputContext* /*unused*/) const override {
    auto nextState = currentState_->nextState(index_);
    stateCallback_(std::move(nextState));
  }

 private:
  size_t index_;
  InputStates::SelectingFeature* currentState_;
  std::shared_ptr<KeyHandler> keyHandler_;
  KeyHandler::StateCallback stateCallback_;
};

class McBopomofoCustomMenuWord : public fcitx::CandidateWord {
 public:
  explicit McBopomofoCustomMenuWord(fcitx::Text displayText, size_t index,
                                    InputStates::CustomMenu* currentState)
      : fcitx::CandidateWord(std::move(displayText)),
        index_(index),
        currentState_(currentState) {}

  void select(fcitx::InputContext* /*unused*/) const override {
    // callback(std::make_unique<InputStates::Committing>(text));
    auto entry = currentState_->entries[index_];
    if (entry.callback) {
      entry.callback();
    }
  }

 private:
  size_t index_;
  InputStates::CustomMenu* currentState_;
};

class McBopomofoDirectInsertWord : public fcitx::CandidateWord {
 public:
  explicit McBopomofoDirectInsertWord(fcitx::Text displayText, std::string text,
                                      KeyHandler::StateCallback callback)
      : fcitx::CandidateWord(std::move(displayText)),
        text(std::move(text)),
        callback(std::move(callback)) {}
  void select(fcitx::InputContext* /*unused*/) const override {
    callback(std::make_unique<InputStates::Committing>(text));
  }

  std::string text;
  KeyHandler::StateCallback callback;
};

class McBopomofoTextOnlyCandidateWord : public fcitx::CandidateWord {
 public:
  explicit McBopomofoTextOnlyCandidateWord(fcitx::Text displayText)
      : fcitx::CandidateWord(std::move(displayText)) {}
  void select(fcitx::InputContext* /*unused*/) const override {}
};

class KeyHandlerLocalizedString : public KeyHandler::LocalizedStrings {
 public:
  std::string cursorIsBetweenSyllables(
      const std::string& prevReading, const std::string& nextReading) override {
    return fmt::format(FmtRuntime(_("Cursor is between syllables {0} and {1}")),
                       prevReading, nextReading);
  }

  std::string syllablesRequired(size_t syllables) override {
    return fmt::format(FmtRuntime(_("{0} syllables required")),
                       std::to_string(syllables));
  }

  std::string syllablesMaximum(size_t syllables) override {
    return fmt::format(FmtRuntime(_("{0} syllables maximum")),
                       std::to_string(syllables));
  }

  std::string phraseAlreadyExists() override {
    return _("phrase already exists");
  }

  std::string pressEnterToAddThePhrase() override {
    return _("press Enter to add the phrase");
  }

  std::string markedWithSyllablesAndStatus(const std::string& marked,
                                           const std::string& readingUiText,
                                           const std::string& status) override {
    return fmt::format(FmtRuntime(_("Marked: {0}, syllables: {1}, {2}")),
                       marked, readingUiText, status);
  }

  std::string bopomofoFontAnnotationModeTooltip(bool hasUnicodeVariantSelectors,
                                                bool hasPUABlocks) override {
    if (hasUnicodeVariantSelectors && hasPUABlocks) {
      return _("Bopomofo annotation: variant selectors and PUA blocks in text");
    } else if (hasUnicodeVariantSelectors) {
      return _("Bopomofo annotation: variant selectors in text");
    } else if (hasPUABlocks) {
      return _("Bopomofo annotation: PUA blocks in text");
    } else {
      return _("Bopomofo annotation support on");
    }
  }

  std::string markingNotAvailableInFontAnnotationMode() override {
    return _("cannot add new phrases when Bopomofo annotation is on");
  }
};

class LanguageModelLoaderLocalizedStrings
    : public LanguageModelLoader::LocalizedStrings {
 public:
  std::string userPhraseFileHeader() override {
    std::stringstream sst;
    // clang-format off
    sst
      << _("# Custom Phrases or Characters.") << "\n"
      << "#\n"
      << _("# See https://github.com/openvanilla/McBopomofo/wiki/使用手冊#手動加詞 for usage.") << "\n"
      << "#\n"
      << _("# Add your phrases and their respective Bopomofo reading below. Use hyphen (\"-\")") << "\n"
      << _("# to connect the Bopomofo syllables.") << "\n"
      << "#\n"
      << "#   小麥注音 ㄒㄧㄠˇ-ㄇㄞˋ-ㄓㄨˋ-ㄧㄣ" << "\n"
      << "#\n"
      << _("# Any line that starts with \"#\" is treated as comment.") << "\n"
      << "\n";
    // clang-format on
    return sst.str();
  }
  std::string excludedPhraseFileHeader() override {
    std::stringstream sst;
    // clang-format off
    sst
      << _("# Custom Excluded Phrases or Characters.") << "\n"
      << "#\n"
      << _("# See https://github.com/openvanilla/McBopomofo/wiki/使用手冊#手動刪詞 for usage.") << "\n"
      << "#\n"
      << _("# For example, the line below will prevent the phrase \"家祠\" from showing up anywhere:") << "\n"
      << "#\n"
      << "#   家祠 ㄐㄧㄚ-ㄘˊ" << "\n"
      << "#\n"
      << _("# Note that you need to use a hyphen (\"-\") between Bopomofo syllables.") << "\n"
      << "#\n"
      << _("# Any line that starts with \"#\" is treated as comment.") << "\n"
      << "\n";
    // clang-format on
    return sst.str();
  }
};

static std::string GetOpenFileWith(const McBopomofoConfig& config) {
  return !config.openUserPhraseFilesWith.value().empty()
             ? config.openUserPhraseFilesWith.value()
             : kDefaultOpenFileWith;
}

McBopomofoEngine::McBopomofoEngine(fcitx::Instance* instance)
    : instance_(instance) {
  languageModelLoader_ = std::make_shared<LanguageModelLoader>(
      std::make_unique<LanguageModelLoaderLocalizedStrings>());
  userFileIssues_ = languageModelLoader_->getUserFileIssues();
  keyHandler_ = std::make_shared<KeyHandler>(
      languageModelLoader_->getLM(),
      languageModelLoader_->getVariantAnnotator(), languageModelLoader_,
      std::make_unique<KeyHandlerLocalizedString>());
  keyHandler_->setOnAddNewPhrase([this](std::string newPhrase) {
    auto addScriptHookEnabled = config_.addScriptHookEnabled.value();
    if (!addScriptHookEnabled) {
      return;
    }
    auto scriptPath = config_.addScriptHookPath.value();
    if (scriptPath.empty()) {
      scriptPath = kDefaultAddPhraseHookPath;
    }

    auto userDataPath = languageModelLoader_->userDataPath();
    fcitx::startProcess({"/bin/sh", scriptPath, std::move(newPhrase)},
                        userDataPath);
  });

  state_ = std::make_unique<InputStates::Empty>();

  halfWidthPunctuationAction_ = std::make_unique<fcitx::SimpleAction>();
  halfWidthPunctuationAction_->connect<fcitx::SimpleAction::Activated>(
      [this](fcitx::InputContext* context) {
        bool enabled = config_.halfWidthPunctuationEnable.value();
        enabled = !enabled;
        config_.halfWidthPunctuationEnable.setValue(enabled);
        keyHandler_->setHalfWidthPunctuationEnabled(enabled);
        fcitx::safeSaveAsIni(config_, kConfigPath);
        halfWidthPunctuationAction_->setShortText(
            config_.halfWidthPunctuationEnable.value()
                ? _("Half Width Punctuation")
                : _("Full Width Punctuation"));
        halfWidthPunctuationAction_->update(context);

        if (notifications()) {
          notifications()->call<fcitx::INotifications::showTip>(
              "aichewing-half-width-punctuation-toggle", _("AIChewing"),
              "fcitx_aichewing",
              enabled ? _("Half Width Punctuation")
                      : _("Full Width Punctuation"),
              enabled ? _("Now using half width punctuation")
                      : _("Now using full width punctuation"),
              kFcitx5NotificationTimeoutInMs);
        }
      });
  instance_->userInterfaceManager().registerAction(
      "aichewing-half-width-punctuation", halfWidthPunctuationAction_.get());

  associatedPhrasesAction_ = std::make_unique<fcitx::SimpleAction>();
  associatedPhrasesAction_->connect<fcitx::SimpleAction::Activated>(
      [this](fcitx::InputContext* context) {
        bool enabled = config_.associatedPhrasesEnabled.value();
        enabled = !enabled;
        config_.associatedPhrasesEnabled.setValue(enabled);
        keyHandler_->setAssociatedPhrasesEnabled(enabled);
        fcitx::safeSaveAsIni(config_, kConfigPath);
        associatedPhrasesAction_->setShortText(
            config_.associatedPhrasesEnabled.value()
                ? _("Associated Phrases - On")
                : _("Associated Phrases - Off"));
        associatedPhrasesAction_->update(context);

        if (notifications()) {
          auto mode = keyHandler_->inputMode();
          notifications()->call<fcitx::INotifications::showTip>(
              "aichewing-associated-phrases-toggle", _("AIChewing"),
              "fcitx_aichewing",
              enabled ? _("Associated Phrases On")
                      : _("Associated Phrases Off"),
              enabled ? mode == InputMode::McBopomofo
                            ? _("Now you can use Shift + Enter to insert "
                                "associated phrases")
                            : _("Associated Phrases is now enabled.")
                      : _("Associated Phrases is now disabled."),
              kFcitx5NotificationTimeoutInMs);
        }
      });
  instance_->userInterfaceManager().registerAction(
      "aichewing-associated-phrases", associatedPhrasesAction_.get());

  bopomofoFontAnnotationSupportAction_ =
      std::make_unique<fcitx::SimpleAction>();
  bopomofoFontAnnotationSupportAction_->connect<fcitx::SimpleAction::Activated>(
      [this](fcitx::InputContext* context) {
        bool enabled = config_.bopomofoFontAnnotationSupportEnabled.value();
        enabled = !enabled;
        config_.bopomofoFontAnnotationSupportEnabled.setValue(enabled);
        keyHandler_->setBopomofoFontAnnotationSupportEnabled(enabled);
        fcitx::safeSaveAsIni(config_, kConfigPath);
        bopomofoFontAnnotationSupportAction_->setShortText(
            enabled ? _("Bopomofo Font Annotation Support - On")
                    : _("Bopomofo Font Annotation Support - Off"));
        bopomofoFontAnnotationSupportAction_->update(context);

        if (notifications()) {
          notifications()->call<fcitx::INotifications::showTip>(
              "aichewing-bopomofo-font-annotation-support-toggle",
              _("AIChewing"), "fcitx_aichewing",
              _("Bopomofo Font Annotation Support"),
              enabled ? _("Additional Unicode characters are used to "
                          "support Bopomofo annotations")
                      : _("Bopomofo font annotation support now disabled"),
              kFcitx5NotificationTimeoutInMs);
        }
      });
  instance_->userInterfaceManager().registerAction(
      "aichewing-bopomofo-font-annotation-support-toggle",
      bopomofoFontAnnotationSupportAction_.get());

  editUserPhrasesAction_ = std::make_unique<fcitx::SimpleAction>();
  editUserPhrasesAction_->setShortText(_("Edit User Phrases"));
  editUserPhrasesAction_->connect<fcitx::SimpleAction::Activated>(
      [this](fcitx::InputContext*) {
        fcitx::startProcess({GetOpenFileWith(config_),
                             languageModelLoader_->userPhrasesPath()});
      });
  instance_->userInterfaceManager().registerAction(
      "aichewing-user-phrases-edit", editUserPhrasesAction_.get());

  excludedPhrasesAction_ = std::make_unique<fcitx::SimpleAction>();
  excludedPhrasesAction_->setShortText(_("Edit Excluded Phrases"));
  excludedPhrasesAction_->connect<fcitx::SimpleAction::Activated>(
      [this](fcitx::InputContext*) {
        fcitx::startProcess({GetOpenFileWith(config_),
                             languageModelLoader_->excludedPhrasesPath()});
      });
  instance_->userInterfaceManager().registerAction(
      "aichewing-user-excluded-phrases-edit", excludedPhrasesAction_.get());

  auto makeTimer = [this](std::function<void()> callback) {
    auto timer = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC), 0,
        [callback = std::move(callback)](fcitx::EventSourceTime*, uint64_t) {
          callback();
          return true;
        });
    timer->setEnabled(false);
    return timer;
  };
  conversionTimer_ = makeTimer([this]() { requestLlmConversion(); });
  proofreadingTimer_ = makeTimer([this]() {
    if (auto* context = proofreadingContext_.get()) {
      startProofreading(context);
    }
  });
  noticeTimer_ = makeTimer([this]() {
    clearNotice();
    // A suggestion that is no longer shown must not be applied by a later
    // press of the key: the user can't see what it would do.
    proofreadingSuggestion_.reset();
  });

  // Required by convention of fcitx5 modules to load config on its own.
  // NOLINTNEXTLINE(clang-analyzer-optin.cplusplus.VirtualCall)
  reloadConfig();
}

const fcitx::Configuration* McBopomofoEngine::getConfig() const {
  return &config_;
}

void McBopomofoEngine::setConfig(const fcitx::RawConfig& config) {
  config_.load(config, true);
  fcitx::safeSaveAsIni(config_, kConfigPath);
  updateLlmConfig();
}

void McBopomofoEngine::reloadConfig() {
  fcitx::readAsIni(config_, kConfigPath);
  updateLlmConfig();
}

void McBopomofoEngine::activate(const fcitx::InputMethodEntry& entry,
                                fcitx::InputContextEvent& event) {
  McBopomofo::InputMode mode = entry.uniqueName() == "aichewing-plain"
                                   ? McBopomofo::InputMode::PlainBopomofo
                                   : McBopomofo::InputMode::McBopomofo;

  if (mode != keyHandler_->inputMode()) {
    languageModelLoader_->loadModelForMode(mode);
  }

  chttrans();

  auto* inputContext = event.inputContext();
  if (auto* action =
          instance_->userInterfaceManager().lookupAction("chttrans")) {
    inputContext->statusArea().addAction(fcitx::StatusGroup::InputMethod,
                                         action);
  }

  halfWidthPunctuationAction_->setShortText(
      config_.halfWidthPunctuationEnable.value() ? _("Half width Punctuation")
                                                 : _("Full Width Punctuation"));
  halfWidthPunctuationAction_->update(inputContext);
  inputContext->statusArea().addAction(fcitx::StatusGroup::InputMethod,
                                       halfWidthPunctuationAction_.get());

  associatedPhrasesAction_->setShortText(
      config_.associatedPhrasesEnabled.value() ? _("Associated Phrases - On")
                                               : _("Associated Phrases - Off"));
  associatedPhrasesAction_->update(inputContext);
  inputContext->statusArea().addAction(fcitx::StatusGroup::InputMethod,
                                       associatedPhrasesAction_.get());

  // Even if the toggle is disabled by
  // showBopomofoFontAnnotationSupportInMenu, we'll still want to show the
  // item if bopomofoFontAnnotationSupportEnabled is on, so that the user has
  // a chance to disable it. We never show this menu item in Plain Bopomofo,
  // since we don't support annotation there.
  if (mode == McBopomofo::InputMode::McBopomofo &&
      (config_.showBopomofoFontAnnotationSupportInMenu.value() ||
       config_.bopomofoFontAnnotationSupportEnabled.value())) {
    bopomofoFontAnnotationSupportAction_->setShortText(
        config_.bopomofoFontAnnotationSupportEnabled.value()
            ? _("Bopomofo Font Annotation Support - On")
            : _("Bopomofo Font Annotation Support - Off"));
    bopomofoFontAnnotationSupportAction_->update(inputContext);
    inputContext->statusArea().addAction(
        fcitx::StatusGroup::InputMethod,
        bopomofoFontAnnotationSupportAction_.get());
  }

  if (mode == McBopomofo::InputMode::McBopomofo) {
    inputContext->statusArea().addAction(fcitx::StatusGroup::InputMethod,
                                         editUserPhrasesAction_.get());
    inputContext->statusArea().addAction(fcitx::StatusGroup::InputMethod,
                                         excludedPhrasesAction_.get());
  }

  keyHandler_->setInputMode(mode);

  // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores)
  const auto* layout =
      Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout();
  switch (config_.bopomofoKeyboardLayout.value()) {
    case BopomofoKeyboardLayout::Standard:
      layout = Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout();
      break;
    case BopomofoKeyboardLayout::Eten:
      layout = Formosa::Mandarin::BopomofoKeyboardLayout::ETenLayout();
      break;
    case BopomofoKeyboardLayout::Hsu:
      layout = Formosa::Mandarin::BopomofoKeyboardLayout::HsuLayout();
      break;
    case BopomofoKeyboardLayout::Et26:
      layout = Formosa::Mandarin::BopomofoKeyboardLayout::ETen26Layout();
      break;
    case BopomofoKeyboardLayout::HanyuPinyin:
      layout = Formosa::Mandarin::BopomofoKeyboardLayout::HanyuPinyinLayout();
      break;
    case BopomofoKeyboardLayout::IBM:
      layout = Formosa::Mandarin::BopomofoKeyboardLayout::IBMLayout();
      break;
  }
  keyHandler_->setKeyboardLayout(layout);

  keyHandler_->setSelectPhraseAfterCursorAsCandidate(
      config_.selectPhrase.value() == SelectPhrase::AfterCursor);
  keyHandler_->setMoveCursorAfterSelection(
      config_.moveCursorAfterSelection.value());
  keyHandler_->setEscKeyClearsEntireComposingBuffer(
      config_.escKeyClearsEntireComposingBuffer.value());
  keyHandler_->setKeepInvalidSyllableForFurtherInput(
      config_.keepInvalidSyllableForFurtherInput.value());
  keyHandler_->setPutLowercaseLettersToComposingBuffer(
      config_.shiftLetterKeys.value() == ShiftLetterKeys::PutLowercaseToBuffer);
  keyHandler_->setShiftEnterEnabled(config_.shiftEnterEnabled.value());
  keyHandler_->setCtrlEnterKeyBehavior(config_.ctrlEnterKeys.value());
  keyHandler_->setAssociatedPhrasesEnabled(
      config_.associatedPhrasesEnabled.value());
  keyHandler_->setHalfWidthPunctuationEnabled(
      config_.halfWidthPunctuationEnable.value());
  keyHandler_->setRepeatedPunctuationToSelectCandidateEnabled(
      config_.repeatedPunctuationToSelectCandidateEnabled.value());
  keyHandler_->setChooseCandidateUsingSpace(
      config_.chooseCandidateUsingSpace.value());

  if (mode == McBopomofo::InputMode::McBopomofo) {
    // Font annotation is only supported in McBopomofo, not Plain McBopomofo.
    keyHandler_->setBopomofoFontAnnotationSupportEnabled(
        config_.bopomofoFontAnnotationSupportEnabled.value());
  } else {
    keyHandler_->setBopomofoFontAnnotationSupportEnabled(false);
  }

  bool didReload = languageModelLoader_->reloadUserModelsIfNeeded();
  if (didReload) {
    userFileIssues_ = languageModelLoader_->getUserFileIssues();
  }

  if (!userFileIssues_.empty()) {
    showAndClearUserFileIssues();
  }
}

void McBopomofoEngine::reset(const fcitx::InputMethodEntry& /*unused*/,
                             fcitx::InputContextEvent& event) {
  fcitx::InputContext* context = event.inputContext();
  if (context == nullptr) {
    state_ = std::make_unique<InputStates::Empty>();
    invalidateProofreading();
    return;
  }

  // Reset the UI.
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);

  // Explicitly reset the preedit when it's focus-out or reset. Force-commit
  // any residue upon all other reset events. McBopomofo users expect residue
  // to be committed upon IME switch. It would be ideal if focus-out or reset
  // also force-commits, but unfortunately different apps handle those two
  // events differently. Gnome Terminal force-commits any residue by itself but
  // Chrome clears everything. Some apps (e.g. Firefox) even rely on an explicit
  // preedit for those events to be handled correctly. Given how this is beyond
  // our control, the approach here is likely the most sensible.
  if (event.type() == fcitx::EventType::InputContextFocusOut ||
      event.type() == fcitx::EventType::InputContextReset) {
    keyHandler_->reset();

    bool useClientPreedit =
        context->capabilityFlags().test(fcitx::CapabilityFlag::Preedit);
    if (useClientPreedit) {
      context->inputPanel().setClientPreedit(fcitx::Text{});
    } else {
      context->inputPanel().setPreedit(fcitx::Text{});
    }
    context->inputPanel().setAuxDown(fcitx::Text{});
    context->updatePreedit();
  } else {
    keyHandler_->handleForceCommitAndReset(
        [this, context](std::unique_ptr<InputState> next) {
          enterNewState(context, std::move(next));
        });
  }
  state_ = std::make_unique<InputStates::Empty>();

  cancelLlmConversion();
  // Focus or the cursor may have moved: what we have committed is not
  // necessarily before the cursor anymore.
  invalidateProofreading();
}

void McBopomofoEngine::keyEvent(const fcitx::InputMethodEntry& /*unused*/,
                                fcitx::KeyEvent& keyEvent) {
  if (!keyEvent.isInputContextEvent()) {
    return;
  }

  if (keyEvent.isRelease()) {
    return;
  }

  fcitx::InputContext* context = keyEvent.inputContext();
  fcitx::Key key = keyEvent.key();
  fcitx::Key origKey = keyEvent.rawKey();

  if (key.checkKeyList(config_.llmProofreadingKey.value()) &&
      handleProofreadingKey(context)) {
    keyEvent.filterAndAccept();
    return;
  }

  if (key.states() & fcitx::KeyState::Alt ||
      key.states() & fcitx::KeyState::Super) {
    notePassedThroughKey(context, key);
    return;
  }

  // CapsLock is a special case. The state only exists in the raw key, not in
  // the key.
  if (origKey.states() & fcitx::KeyState::CapsLock) {
    if (!config_.capsLockAllowChineseInput.value()) {
      keyHandler_->reset();
      enterNewState(context, std::make_unique<InputStates::Empty>());
      notePassedThroughKey(context, key);
      return;
    }
  }

  InputStates::NumberInput* maybeNumberInput =
      dynamic_cast<InputStates::NumberInput*>(state_.get());
  if (maybeNumberInput != nullptr) {
    bool handled = keyHandler_->handleNumberInput(
        MapFcitxKey(key, origKey), maybeNumberInput,
        [this, context](std::unique_ptr<InputState> next) {
          enterNewState(context, std::move(next));
        },
        []() {
          // TODO(unassigned): beep?
        });
    if (handled) {
      keyEvent.filterAndAccept();
      return;
    }
  }

  InputStates::IcuTransformInput* maybeIcuTransformInput =
      dynamic_cast<InputStates::IcuTransformInput*>(state_.get());
  if (maybeIcuTransformInput != nullptr) {
    bool handled = keyHandler_->handleIcuTransformInput(
        MapFcitxKey(key, origKey), maybeIcuTransformInput,
        [this, context](std::unique_ptr<InputState> next) {
          enterNewState(context, std::move(next));
        },
        []() {
          // TODO(unassigned): beep?
        });
    if (handled) {
      keyEvent.filterAndAccept();
      return;
    }
  }

  if (dynamic_cast<InputStates::ChoosingCandidate*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::SelectingDictionary*>(state_.get()) !=
          nullptr ||
      dynamic_cast<InputStates::ShowingCharInfo*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::AssociatedPhrases*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::AssociatedPhrasesPlain*>(state_.get()) !=
          nullptr ||
      dynamic_cast<InputStates::SelectingFeature*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::SelectingDateMacro*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::CustomMenu*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::NumberInput*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::IcuTransformInput*>(state_.get()) != nullptr) {
    // Absorb all keys when the candidate panel is on.
    keyEvent.filterAndAccept();

    auto* maybeCandidateList = dynamic_cast<fcitx::CommonCandidateList*>(
        context->inputPanel().candidateList().get());
    if (maybeCandidateList == nullptr) {
      // TODO(unassigned): Just assert this.
      FCITX_MCBOPOMOFO_WARN() << "inconsistent state";
      enterNewState(context, std::make_unique<InputStates::Empty>());
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      context->updatePreedit();
      return;
    }

    bool handled = handleCandidateKeyEvent(
        context, key, origKey, maybeCandidateList,
        [this, context](std::unique_ptr<InputState> next) {
          handleStateOrSequence(context, std::move(next));
        },
        []() {
          // TODO(unassigned): beep?
        });

    if (dynamic_cast<InputStates::ChoosingCandidate*>(state_.get()) !=
            nullptr ||
        dynamic_cast<InputStates::SelectingDictionary*>(state_.get()) !=
            nullptr ||
        dynamic_cast<InputStates::ShowingCharInfo*>(state_.get()) != nullptr ||
        dynamic_cast<InputStates::AssociatedPhrases*>(state_.get()) !=
            nullptr ||
        dynamic_cast<InputStates::AssociatedPhrasesPlain*>(state_.get()) !=
            nullptr ||
        dynamic_cast<InputStates::SelectingFeature*>(state_.get()) != nullptr ||
        dynamic_cast<InputStates::SelectingDateMacro*>(state_.get()) !=
            nullptr ||
        dynamic_cast<InputStates::CustomMenu*>(state_.get()) != nullptr) {
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      context->updatePreedit();
    }
    if (handled) {
      return;
    }
  }

  bool accepted = keyHandler_->handle(
      MapFcitxKey(key, origKey), state_.get(),
      [this, context](std::unique_ptr<InputState> next) {
        handleStateOrSequence(context, std::move(next));
      },
      []() {
        // TODO(unassigned): beep?
      });

  if (accepted) {
    keyEvent.filterAndAccept();
    return;
  }
  notePassedThroughKey(context, key);
}

bool McBopomofoEngine::handleCandidateKeyEvent(
    fcitx::InputContext* context, fcitx::Key key, fcitx::Key origKey,
    fcitx::CommonCandidateList* candidateList,
    const McBopomofo::KeyHandler::StateCallback& stateCallback,
    const McBopomofo::KeyHandler::ErrorCallback& errorCallback) {
  InputStates::AssociatedPhrases* associatedPhrases =
      dynamic_cast<InputStates::AssociatedPhrases*>(state_.get());
  InputStates::AssociatedPhrasesPlain* associatedPhrasesPlain =
      dynamic_cast<InputStates::AssociatedPhrasesPlain*>(state_.get());
  InputStates::NumberInput* numberInput =
      dynamic_cast<InputStates::NumberInput*>(state_.get());
  InputStates::IcuTransformInput* icuTransformInput =
      dynamic_cast<InputStates::IcuTransformInput*>(state_.get());
  InputStates::ChoosingPunctuationList* choosingPunctuationList =
      dynamic_cast<InputStates::ChoosingPunctuationList*>(state_.get());

  if (associatedPhrases != nullptr && associatedPhrases->autoTriggered) {
    if (key.check(FcitxKey_Tab)) {
      auto expanded = std::make_unique<InputStates::AssociatedPhrases>(
          std::move(associatedPhrases->previousState),
          associatedPhrases->prefixCursorIndex,
          associatedPhrases->prefixReading, associatedPhrases->prefixValue,
          associatedPhrases->selectedCandidateIndex,
          associatedPhrases->candidates, false);
      stateCallback(std::move(expanded));
      return true;
    }
    if (key.check(FcitxKey_Return, fcitx::KeyStates(fcitx::KeyState::Shift)) ||
        key.check(FcitxKey_KP_Enter,
                  fcitx::KeyStates(fcitx::KeyState::Shift))) {
      int idx = candidateList->cursorIndex();
      if (idx < candidateList->size()) {
        candidateList->candidate(idx).select(context);
      }
      return true;
    }
    stateCallback(keyHandler_->buildInputtingState());
    return false;
  }

  bool shouldUseShiftKey = associatedPhrasesPlain != nullptr;

  // Plain Bopomofo, Associated Phrases, and Number Input.
  if (shouldUseShiftKey || numberInput != nullptr || icuTransformInput != nullptr) {
    int code = origKey.code();
    // Shift-[1-9] keys can only be checked via raw key codes. The Key objects
    // in the selectionKeys_ do not carry such information.
    if ((origKey.states() & fcitx::KeyState::Shift) &&
        code >= kFcitxRawKeycode_1 && code <= kFcitxRawKeycode_9) {
      int idx = code - kFcitxRawKeycode_1;
      if (idx < candidateList->size()) {
        candidateList->candidate(idx).select(context);
      }
      return true;
    }
  } else {
    // handle num pad.

    int idx = key.keyListIndex(selectionKeys_);
    if (idx == -1) {
      idx = key.keyListIndex(numpadSelectionKeys_);
    }

    if (idx != -1 && idx < candidateList->size()) {
      candidateList->candidate(idx).select(context);
      return true;
    }
  }

  MovingCursorOption movingCursorOption =
      config_.allowMovingCursorWhenChoosingCandidates.value();

  bool isCursorMovingLeft = false;
  bool isCursorMovingRight = false;

  if (choosingPunctuationList != nullptr) {
    if (key.check(FcitxKey_grave)) {
      keyHandler_->reset();
      auto seq = std::make_unique<InputStates::StateSequence>();
      seq->push_back(std::make_unique<InputStates::EmptyIgnoringPrevious>());
      seq->push_back(std::make_unique<InputStates::SelectingFeature>(
          [this](std::string input) {
            auto lm = languageModelLoader_->getLM();
            return lm->convertMacro(input);
          }));
      stateCallback(std::move(seq));
      return true;
    }
  } else {
    // Note:
    // - We do not allow moving cursor in punctuation list.
    // - Shift + Left/Right is the default keybinding for moving cursor in
    //   candidate list. When movingCursorOption is enabled, we also allow using
    //   H/J/K/L or Left/Right without modifiers
    isCursorMovingLeft =
        key.check(FcitxKey_Left, fcitx::KeyStates(fcitx::KeyState::Shift));
    isCursorMovingRight =
        key.check(FcitxKey_Right, fcitx::KeyStates(fcitx::KeyState::Shift));
    if (!isCursorMovingLeft && !isCursorMovingRight) {
      if (movingCursorOption == MovingCursorOption::UseJK) {
        isCursorMovingLeft = key.check(FcitxKey_j);
        isCursorMovingRight = key.check(FcitxKey_k);
      } else if (movingCursorOption == MovingCursorOption::UseHL) {
        isCursorMovingLeft = key.check(FcitxKey_h);
        isCursorMovingRight = key.check(FcitxKey_l);
      }
    }

    if (keyHandler_->inputMode() == McBopomofo::InputMode::McBopomofo &&
        dynamic_cast<InputStates::ChoosingCandidate*>(state_.get()) !=
            nullptr &&
        (isCursorMovingLeft || isCursorMovingRight)) {
      size_t cursor = keyHandler_->candidateCursorIndex();

      if (isCursorMovingLeft) {
        if (cursor > 0) {
          cursor--;
        }
      } else if (isCursorMovingRight) {
        cursor++;
      }
      keyHandler_->setCandidateCursorIndex(cursor);
      auto inputting = keyHandler_->buildInputtingState();
      auto choosing = keyHandler_->buildChoosingCandidateState(
          inputting.get(), keyHandler_->candidateCursorIndex());
      stateCallback(std::move(choosing));
      return true;
    }
  }

  bool keyIsCancel = false;

  std::vector<std::string> invalidPrefixes = {
      "_half_punctuation_", "_ctrl_punctuation_", "_letter_",
      "_number_",           "_punctuation_",
  };

  // When pressing "?" in the candidate list, tries to look up the candidate
  // in dictionaries.
  if (keyHandler_->inputMode() == McBopomofo::InputMode::McBopomofo &&
      key.check(FcitxKey_question)) {
    auto* choosingCandidate =
        dynamic_cast<InputStates::ChoosingCandidate*>(state_.get());
    auto* selectingDictionary =
        dynamic_cast<InputStates::SelectingDictionary*>(state_.get());
    auto* showingCharInfo =
        dynamic_cast<InputStates::ShowingCharInfo*>(state_.get());

    if (choosingCandidate != nullptr && choosingPunctuationList == nullptr) {
      // Enter selecting dictionary service state.
      if (keyHandler_->hasDictionaryServices()) {
        int page = candidateList->currentPage();
        int pageSize = candidateList->size();
        int selectedCandidateIndex =
            (page * pageSize) + candidateList->cursorIndex();
        std::string reading =
            choosingCandidate->candidates[selectedCandidateIndex].reading;

        // If the reading has an invalid prefix, skip dictionary lookup
        if (std::any_of(invalidPrefixes.begin(), invalidPrefixes.end(),
                        [&reading](const std::string& prefix) {
                          return reading.compare(0, prefix.length(), prefix) ==
                                 0;
                        })) {
          return true;
        }

        std::string phrase =
            choosingCandidate->candidates[selectedCandidateIndex].value;
        std::unique_ptr<InputStates::ChoosingCandidate> copy =
            std::make_unique<InputStates::ChoosingCandidate>(
                *choosingCandidate);
        auto newState = keyHandler_->buildSelectingDictionaryState(
            std::move(copy), phrase, selectedCandidateIndex);
        stateCallback(std::move(newState));
        return true;
      }
    } else if (selectingDictionary != nullptr || showingCharInfo != nullptr) {
      // Leave selecting dictionary service state.
      keyIsCancel = true;
    }
  }

  if (keyHandler_->inputMode() == McBopomofo::InputMode::McBopomofo) {
    auto* choosingCandidate =
        dynamic_cast<InputStates::ChoosingCandidate*>(state_.get());
    bool isPlusKey = key.check(FcitxKey_plus) || key.check(FcitxKey_equal);
    bool isMinusKey =
        key.check(FcitxKey_minus) || key.check(FcitxKey_underscore);
    if (choosingCandidate != nullptr && choosingPunctuationList == nullptr &&
        (isPlusKey || isMinusKey)) {
      int page = candidateList->currentPage();
      int pageSize = candidateList->size();
      int index = candidateList->cursorIndex();
      int selectedCandidateIndex = (page * pageSize) + index;
      auto candidate = choosingCandidate->candidates[selectedCandidateIndex];
      std::string reading = candidate.reading;
      // If the reading has an invalid prefix, skip dictionary lookup
      if (std::any_of(invalidPrefixes.begin(), invalidPrefixes.end(),
                      [&reading](const std::string& prefix) {
                        return reading.compare(0, prefix.length(), prefix) == 0;
                      })) {
        return true;
      }

      // If the reading doesn't contain a hyphen, return true
      if (reading.find('-') == std::string::npos) {
        return true;
      }
      std::string phrase = candidate.value;
      std::string rawValue = candidate.rawValue;
      if (phrase != rawValue) {
        return true;
      }

      std::vector<InputStates::CustomMenu::MenuEntry> entries;
      std::string title;
      if (isPlusKey) {
        InputStates::CustomMenu::MenuEntry confirmEntry(
            _("Boost"), [this, phrase, reading, stateCallback]() {
              keyHandler_->boostPhrase(reading, phrase);
              auto inputting = keyHandler_->buildInputtingState();
              stateCallback(std::move(inputting));
            });
        entries.emplace_back(std::move(confirmEntry));
        title = fmt::format(
            FmtRuntime(
                _("Do you want to boost the score of the phrase \"{}\"?")),
            phrase);
      } else if (isMinusKey) {
        InputStates::CustomMenu::MenuEntry confirmEntry(
            _("Exclude"), [this, phrase, reading, stateCallback]() {
              keyHandler_->excludePhrase(reading, phrase);
              auto inputting = keyHandler_->buildInputtingState();
              stateCallback(std::move(inputting));
            });
        entries.emplace_back(std::move(confirmEntry));
        title = fmt::format(
            FmtRuntime(_("Do you want to exclude the phrase \"{}\"?")), phrase);
      }

      InputStates::CustomMenu::MenuEntry cancelEntry(
          _("Cancel"), [this, stateCallback]() {
            auto inputting = keyHandler_->buildInputtingState();
            auto choosing = keyHandler_->buildChoosingCandidateState(
                inputting.get(), keyHandler_->candidateCursorIndex());
            stateCallback(std::move(inputting));
            stateCallback(std::move(choosing));
          });
      entries.push_back(std::move(cancelEntry));
      auto copy =
          std::make_unique<InputStates::ChoosingCandidate>(*choosingCandidate);
      auto confirm = std::make_unique<InputStates::CustomMenu>(
          std::move(copy), std::move(title), std::move(entries));
      stateCallback(std::move(confirm));
      return true;
    }
  }

  if (keyHandler_->inputMode() == McBopomofo::InputMode::McBopomofo &&
      !shouldUseShiftKey && origKey.code() == kFcitxRawKeycode_Enter &&
      (origKey.states() & fcitx::KeyState::Shift)) {
    int idx = candidateList->cursorIndex();
    if (idx < candidateList->size()) {
      auto* choosingCandidate =
          dynamic_cast<InputStates::ChoosingCandidate*>(state_.get());
      if (choosingCandidate != nullptr) {
        size_t globalIndex = candidateList->globalCursorIndex();
        auto prevState = std::make_unique<InputStates::ChoosingCandidate>(
            *choosingCandidate);
        std::string prefixReading =
            choosingCandidate->candidates[globalIndex].reading;
        std::string prefixValue =
            choosingCandidate->candidates[globalIndex].value;

        std::unique_ptr<InputStates::AssociatedPhrases> newState =
            keyHandler_->buildAssociatedPhrasesStateFromCandidateChoosingState(
                std::move(prevState), choosingCandidate->originalCursor,
                prefixReading, prefixValue, globalIndex);
        if (newState != nullptr) {
          stateCallback(std::move(newState));
        }
        return true;
      }
    }
  }

  bool returnPressed = false;
  if (shouldUseShiftKey) {
    // If it is the associated phrases mode, we need to check if the shift key
    // is pressed.
    returnPressed =
        key.check(FcitxKey_Return, fcitx::KeyStates(fcitx::KeyState::Shift));
  } else {
    // Otherwise, we just check if the return key is pressed.
    returnPressed = key.check(FcitxKey_Return);
  }

  if (returnPressed) {
    int idx = candidateList->cursorIndex();
    if (idx < candidateList->size()) {
      candidateList->candidate(idx).select(context);
    }
    return true;
  }

  if (keyIsCancel || key.check(FcitxKey_Escape) ||
      key.check(FcitxKey_BackSpace)) {
    auto* showingCharInfo =
        dynamic_cast<InputStates::ShowingCharInfo*>(state_.get());
    if (showingCharInfo != nullptr) {
      auto* previous = showingCharInfo->previousState.get();
      auto copy = std::make_unique<InputStates::SelectingDictionary>(*previous);
      stateCallback(std::move(copy));
      return true;
    }

    auto* customMenu = dynamic_cast<InputStates::CustomMenu*>(state_.get());
    if (customMenu != nullptr) {
      auto* choosingCandidate = dynamic_cast<InputStates::ChoosingCandidate*>(
          customMenu->previousState.get());
      if (choosingCandidate != nullptr) {
        auto copy = std::make_unique<InputStates::ChoosingCandidate>(
            *choosingCandidate);
        stateCallback(std::move(copy));
      }
      return true;
    }

    auto* selecting =
        dynamic_cast<InputStates::SelectingDictionary*>(state_.get());
    if (selecting != nullptr) {
      auto* previous = selecting->previousState.get();
      auto* choosing = dynamic_cast<InputStates::ChoosingCandidate*>(previous);
      if (choosing != nullptr) {
        auto copy = std::make_unique<InputStates::ChoosingCandidate>(*choosing);
        stateCallback(std::move(copy));

        auto* maybeCandidateList = dynamic_cast<fcitx::CommonCandidateList*>(
            context->inputPanel().candidateList().get());
        size_t index = selecting->selectedCandidateIndex;
        // Make sure fcitx5 shows the candidate page; needed when page > 0.
        maybeCandidateList->setPage(static_cast<int>(index) /
                                    maybeCandidateList->pageSize());
        maybeCandidateList->setGlobalCursorIndex(static_cast<int>(index));
        return true;
      }
      auto* marking = dynamic_cast<InputStates::Marking*>(previous);
      if (marking != nullptr) {
        auto copy = std::make_unique<InputStates::Marking>(*marking);
        stateCallback(std::move(copy));
      }
      return true;
    }

    if (associatedPhrases != nullptr) {
      auto* previous = associatedPhrases->previousState.get();
      auto* choosing = dynamic_cast<InputStates::ChoosingCandidate*>(previous);
      auto* inputting = dynamic_cast<InputStates::Inputting*>(previous);
      if (choosing != nullptr) {
        auto copy = std::make_unique<InputStates::ChoosingCandidate>(*choosing);
        stateCallback(std::move(copy));

        auto* maybeCandidateList = dynamic_cast<fcitx::CommonCandidateList*>(
            context->inputPanel().candidateList().get());
        size_t index = associatedPhrases->selectedCandidateIndex;

        // Make sure fcitx5 shows the candidate page; needed when page > 0.
        maybeCandidateList->setPage(static_cast<int>(index) /
                                    maybeCandidateList->pageSize());
        maybeCandidateList->setGlobalCursorIndex(static_cast<int>(index));
      } else if (inputting != nullptr) {
        auto copy = std::make_unique<InputStates::Inputting>(*inputting);
        stateCallback(std::move(copy));
      } else {
        auto inputting = keyHandler_->buildInputtingState();
        stateCallback(std::move(inputting));
      }
      return true;
    }

    size_t originalCursor = 0;
    if (choosingPunctuationList != nullptr) {
      originalCursor = choosingPunctuationList->originalCursor;
      keyHandler_->candidatePanelPunctuationListCancelled(
          originalCursor, [stateCallback](std::unique_ptr<InputState> next) {
            stateCallback(std::move(next));
          });
      return true;
    }

    auto* choosing =
        dynamic_cast<InputStates::ChoosingCandidate*>(state_.get());
    if (choosing != nullptr) {
      originalCursor = choosing->originalCursor;
    }

    keyHandler_->candidatePanelCancelled(
        originalCursor, [stateCallback](std::unique_ptr<InputState> next) {
          stateCallback(std::move(next));
        });
    return true;
  }

  if (choosingPunctuationList != nullptr) {
    bool result = keyHandler_->candidatePanelPunctuationMaybeEntered(
        MapFcitxKey(key, origKey), choosingPunctuationList->originalCursor,
        [stateCallback](std::unique_ptr<InputState> newState) {
          stateCallback(std::move(newState));
        });
    if (result) {
      return true;
    }
  }

  fcitx::CandidateLayoutHint layoutHint = getCandidateLayoutHint();
  candidateList->setLayoutHint(layoutHint);

  // Space goes to next page or wraps to the first if at the end.
  if (key.check(FcitxKey_space)) {
    if (candidateList->hasNext()) {
      candidateList->next();
      candidateList->toCursorMovable()->nextCandidate();
    } else if (candidateList->currentPage() > 0) {
      candidateList->setPage(0);
      candidateList->toCursorMovable()->nextCandidate();
    }
    context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    return true;
  }

  bool isAdditionalPageUp = false;
  bool isAdditionalPageDown = false;

  if (movingCursorOption == MovingCursorOption::UseJK) {
    isAdditionalPageUp = key.check(FcitxKey_h);
    isAdditionalPageDown = key.check(FcitxKey_l);
  } else if (movingCursorOption == MovingCursorOption::UseHL) {
    isAdditionalPageUp = key.check(FcitxKey_j);
    isAdditionalPageDown = key.check(FcitxKey_k);
  }

  if (isAdditionalPageDown) {
    if (candidateList->hasNext()) {
      candidateList->next();
      candidateList->toCursorMovable()->nextCandidate();
    } else if (candidateList->currentPage() > 0) {
      candidateList->setPage(0);
      candidateList->toCursorMovable()->nextCandidate();
    }
    context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    return true;
  }

  if (isAdditionalPageUp) {
    if (candidateList->hasPrev()) {
      candidateList->prev();
      candidateList->toCursorMovable()->nextCandidate();
    } else {
      int totalPages = candidateList->totalPages();
      if (totalPages > 0) {
        candidateList->setPage(totalPages - 1);
      }
      candidateList->toCursorMovable()->nextCandidate();
    }
    context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
    return true;
  }

  bool isVertical = (layoutHint == fcitx::CandidateLayoutHint::Vertical);

  if (isVertical) {
    if (key.check(fcitx::Key(FcitxKey_Down))) {
      candidateList->toCursorMovable()->nextCandidate();
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    if (key.check(fcitx::Key(FcitxKey_Up))) {
      candidateList->toCursorMovable()->prevCandidate();
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    if (key.check(fcitx::Key(FcitxKey_Right)) ||
        key.check(fcitx::Key(FcitxKey_Page_Down)) ||
        key.check(fcitx::Key(FcitxKey_KP_Right)) ||
        key.check(fcitx::Key(FcitxKey_KP_Page_Down)) ||
        key.checkKeyList(instance_->globalConfig().defaultNextPage())) {
      if (candidateList->hasNext()) {
        candidateList->next();
        candidateList->toCursorMovable()->nextCandidate();
      } else if (candidateList->currentPage() > 0) {
        candidateList->setPage(0);
        candidateList->toCursorMovable()->nextCandidate();
      }
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    if (key.check(fcitx::Key(FcitxKey_Left)) ||
        key.check(fcitx::Key(FcitxKey_Page_Up)) ||
        key.check(fcitx::Key(FcitxKey_KP_Left)) ||
        key.check(fcitx::Key(FcitxKey_KP_Page_Up)) ||
        key.checkKeyList(instance_->globalConfig().defaultPrevPage())) {
      if (candidateList->hasPrev()) {
        candidateList->prev();
        candidateList->toCursorMovable()->nextCandidate();
      } else {
        int totalPages = candidateList->totalPages();
        if (totalPages > 0) {
          candidateList->setPage(totalPages - 1);
        }
        candidateList->toCursorMovable()->nextCandidate();
      }
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
  } else {
    if (key.check(fcitx::Key(FcitxKey_Right)) ||
        key.check(fcitx::Key(FcitxKey_KP_Right))) {
      candidateList->toCursorMovable()->nextCandidate();
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    if (key.check(fcitx::Key(FcitxKey_Left)) ||
        key.check(fcitx::Key(FcitxKey_KP_Left))) {
      candidateList->toCursorMovable()->prevCandidate();
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    if (key.check(fcitx::Key(FcitxKey_Down)) ||
        key.check(fcitx::Key(FcitxKey_KP_Down)) ||
        key.check(fcitx::Key(FcitxKey_Page_Down)) ||
        key.check(fcitx::Key(FcitxKey_KP_Page_Down)) ||
        key.checkKeyList(instance_->globalConfig().defaultNextPage())) {
      if (candidateList->hasNext()) {
        candidateList->next();
        candidateList->toCursorMovable()->nextCandidate();
      } else if (candidateList->currentPage() > 0) {
        candidateList->setPage(0);
        candidateList->toCursorMovable()->nextCandidate();
      }
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    if (key.check(fcitx::Key(FcitxKey_Up)) ||
        key.check(fcitx::Key(FcitxKey_KP_Up)) ||
        key.check(fcitx::Key(FcitxKey_Page_Up)) ||
        key.check(fcitx::Key(FcitxKey_KP_Page_Up)) ||
        key.checkKeyList(instance_->globalConfig().defaultPrevPage())) {
      if (candidateList->hasPrev()) {
        candidateList->prev();
        candidateList->toCursorMovable()->nextCandidate();
      } else {
        int totalPages = candidateList->totalPages();
        if (totalPages > 0) {
          candidateList->setPage(totalPages - 1);
        }
        candidateList->toCursorMovable()->nextCandidate();
      }
      context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
  }

  if (associatedPhrases != nullptr) {
    if (!origKey.isModifier()) {
      return false;
    }
  }

  if (associatedPhrasesPlain != nullptr) {
    if (!origKey.isModifier()) {
      std::unique_ptr<InputStates::Empty> empty =
          std::make_unique<InputStates::Empty>();
      stateCallback(std::move(empty));
      return false;
    }
  }

  if (dynamic_cast<InputStates::ChoosingCandidate*>(state_.get()) != nullptr) {
    bool result =
        keyHandler_->handleCandidateKeyForTraditionalBopomofoIfRequired(
            MapFcitxKey(key, origKey),
            [candidateList, context] {
              auto idx = candidateList->cursorIndex();
              if (idx < candidateList->size()) {
                candidateList->candidate(idx).select(context);
              }
            },
            stateCallback, errorCallback);

    if (result) {
      return true;
    }
  }

  // TODO(unassigned): All else... beep?
  errorCallback();
  return true;
}

void McBopomofoEngine::enterNewState(fcitx::InputContext* context,
                                     std::unique_ptr<InputState> newState) {
  // Hold the previous state, and transfer the ownership of newState.
  std::unique_ptr<InputState> prevState = std::move(state_);
  state_ = std::move(newState);

  InputState* prevPtr = prevState.get();
  InputState* currentPtr = state_.get();

  if (auto* empty = dynamic_cast<InputStates::Empty*>(currentPtr)) {
    handleEmptyState(context, prevPtr, empty);

  } else if (auto* emptyIgnoringPrevious =
                 dynamic_cast<InputStates::EmptyIgnoringPrevious*>(
                     currentPtr)) {
    handleEmptyIgnoringPreviousState(context, prevPtr, emptyIgnoringPrevious);

    // Transition to Empty state as required by the spec: see
    // EmptyIgnoringPrevious's own definition for why.
    state_ = std::make_unique<InputStates::Empty>();
  } else if (auto* committing =
                 dynamic_cast<InputStates::Committing*>(currentPtr)) {
    handleCommittingState(context, prevPtr, committing);
  } else if (auto* inputting =
                 dynamic_cast<InputStates::Inputting*>(currentPtr)) {
    handleInputtingState(context, prevPtr, inputting);
  } else if (auto* candidates =
                 dynamic_cast<InputStates::ChoosingCandidate*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, candidates);
  } else if (auto* selecting =
                 dynamic_cast<InputStates::SelectingDictionary*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, selecting);
  } else if (auto* showingCharInfo =
                 dynamic_cast<InputStates::ShowingCharInfo*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, showingCharInfo);
  } else if (auto* marking = dynamic_cast<InputStates::Marking*>(currentPtr)) {
    handleMarkingState(context, prevPtr, marking);
  } else if (auto* associatePhrases =
                 dynamic_cast<InputStates::AssociatedPhrases*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, associatePhrases);
  } else if (auto* associatePhrasePlain =
                 dynamic_cast<InputStates::AssociatedPhrasesPlain*>(
                     currentPtr)) {
    handleCandidatesState(context, prevPtr, associatePhrasePlain);
  } else if (auto* numberInput =
                 dynamic_cast<InputStates::NumberInput*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, numberInput);
  } else if (auto* icuTransformInput =
                 dynamic_cast<InputStates::IcuTransformInput*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, icuTransformInput);
  } else if (auto* selectingFeature =
               dynamic_cast<InputStates::SelectingFeature*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, selectingFeature);
  } else if (auto* selectingDateMacro =
                 dynamic_cast<InputStates::SelectingDateMacro*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, selectingDateMacro);
  } else if (auto* big5 = dynamic_cast<InputStates::Big5*>(currentPtr)) {
    handleStateWithCustomInput(context, big5->composingBuffer());  
  } else if (auto* customMenu =
                 dynamic_cast<InputStates::CustomMenu*>(currentPtr)) {
    handleCandidatesState(context, prevPtr, customMenu);
  }

  // The handlers above reset the input panel.
  updateNoticeInPanel(context);
  if (dynamic_cast<InputStates::Empty*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::Committing*>(state_.get()) != nullptr) {
    // The composing buffer is gone. An answer on its way must not end up in
    // the next buffer, even if that one begins with the same readings.
    cancelLlmConversion();
  }
  scheduleLlmConversion(context);
}

void McBopomofoEngine::handleStateOrSequence(
    fcitx::InputContext* context, std::unique_ptr<InputState> newState) {
  if (auto* stateSeq =
          dynamic_cast<InputStates::StateSequence*>(newState.get())) {
    for (auto& s : stateSeq->states) {
      enterNewState(context, std::move(s));
    }
  } else {
    enterNewState(context, std::move(newState));
  }
}

void McBopomofoEngine::handleEmptyState(fcitx::InputContext* context,
                                        InputState* prev,
                                        InputStates::Empty* /*unused*/) {
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  if (auto* notEmpty = dynamic_cast<InputStates::NotEmpty*>(prev)) {
    context->commitString(notEmpty->composingBuffer);
    noteCommittedText(context, notEmpty->composingBuffer);
  }
  context->updatePreedit();
}

void McBopomofoEngine::handleEmptyIgnoringPreviousState(
    fcitx::InputContext* context, InputState* /*unused*/,
    InputStates::EmptyIgnoringPrevious* /*unused*/) {
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  context->updatePreedit();
}

void McBopomofoEngine::handleCommittingState(fcitx::InputContext* context,
                                             InputState* /*prev*/,
                                             InputStates::Committing* current) {
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  if (!current->text.empty()) {
    context->commitString(current->text);
    noteCommittedText(context, current->text);
  }
  context->updatePreedit();
}

void McBopomofoEngine::handleInputtingState(fcitx::InputContext* context,
                                            InputState* /*unused*/,
                                            InputStates::Inputting* current) {
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  updatePreedit(context, current);
}

void McBopomofoEngine::handleCandidatesState(fcitx::InputContext* context,
                                             InputState* /*unused*/,
                                             InputState* current) {
  std::unique_ptr<fcitx::CommonCandidateList> candidateList =
      std::make_unique<fcitx::CommonCandidateList>();

  auto keysConfig = config_.selectionKeys.value();
  selectionKeys_.clear();

  InputStates::AssociatedPhrases* associatedPhrases =
      dynamic_cast<InputStates::AssociatedPhrases*>(state_.get());
  InputStates::AssociatedPhrasesPlain* associatedPhrasesPlain =
      dynamic_cast<InputStates::AssociatedPhrasesPlain*>(state_.get());
  InputStates::NumberInput* numberInput =
      dynamic_cast<InputStates::NumberInput*>(state_.get());
  InputStates::IcuTransformInput* icuTransformInput =
      dynamic_cast<InputStates::IcuTransformInput*>(state_.get());

  bool useShiftKey = numberInput != nullptr || icuTransformInput != nullptr ||
                     associatedPhrasesPlain != nullptr;

  if ((associatedPhrases != nullptr && associatedPhrases->autoTriggered)) {
    selectionKeys_ = fcitx::Key::keyListFromString("Shift+Return");
    std::vector<std::string> labels = {"⇧⏎ "};
    candidateList->setLabels(labels);
    candidateList->setPageSize(1);
  } else if (useShiftKey) {
    // This is for label appearance only. Shift+[1-9] keys can only be checked
    // via a raw key's key code, but Keys constructed with "Shift-" names does
    // not carry proper key codes.
    selectionKeys_ = fcitx::Key::keyListFromString(
        "Shift+1 Shift+2 Shift+3 Shift+4 Shift+5 Shift+6 Shift+7 Shift+8 "
        "Shift+9");
    std::vector<std::string> labels = {
        "⇧1. ", "⇧2. ", "⇧3. ", "⇧4. ", "⇧5. ", "⇧6. ", "⇧7. ", "⇧8. ", "⇧9. ",
    };
    candidateList->setLabels(labels);
    candidateList->setPageSize(static_cast<int>(selectionKeys_.size()));
  } else {
    if (keysConfig == SelectionKeys::Key_asdfghjkl) {
      selectionKeys_ = fcitx::Key::keyListFromString("a s d f g h j k l");
      numpadSelectionKeys_ = fcitx::KeyList();
    } else if (keysConfig == SelectionKeys::Key_asdfzxcvb) {
      selectionKeys_ = fcitx::Key::keyListFromString("a s d f z x c v b");
      numpadSelectionKeys_ = fcitx::KeyList();
    } else {
      selectionKeys_ = fcitx::Key::keyListFromString("1 2 3 4 5 6 7 8 9");
      numpadSelectionKeys_ = fcitx::KeyList();
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_1);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_2);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_3);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_4);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_5);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_6);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_7);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_8);
      numpadSelectionKeys_.emplace_back(FcitxKey_KP_9);
    }
    candidateList->setSelectionKey(selectionKeys_);
    candidateList->setPageSize(static_cast<int>(selectionKeys_.size()));
  }

  fcitx::CandidateLayoutHint layoutHint = getCandidateLayoutHint();
  candidateList->setLayoutHint(layoutHint);

  KeyHandler::StateCallback callback =
      [this, context](std::unique_ptr<InputState> next) {
        handleStateOrSequence(context, std::move(next));
      };

  auto* choosing = dynamic_cast<InputStates::ChoosingCandidate*>(current);
  auto* selectingDictionary =
      dynamic_cast<InputStates::SelectingDictionary*>(current);
  auto* showingCharInfo = dynamic_cast<InputStates::ShowingCharInfo*>(current);
  auto* selectingFeature =
      dynamic_cast<InputStates::SelectingFeature*>(current);
  auto* selectingDateMacro =
      dynamic_cast<InputStates::SelectingDateMacro*>(current);
  auto* customMenu = dynamic_cast<InputStates::CustomMenu*>(current);

  if (choosing != nullptr) {
    // Construct the candidate list with special care for candidates that have
    // the same values. The display text of such a candidate will be in the
    // form of "value (reading)" to help user disambiguate those candidates.

    std::unordered_map<std::string, size_t> valueCountMap;

    for (const auto& c : choosing->candidates) {
      ++valueCountMap[c.value];
    }

    for (const auto& c : choosing->candidates) {
      std::string displayText = c.value;

      if (valueCountMap[displayText] > 1) {
        displayText += " (";
        std::string reading = c.reading;
        std::replace(reading.begin(), reading.end(),
                     KeyHandler::kJoinSeparator[0], ' ');
        displayText += reading;
        displayText += ")";
      }

      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoCandidateWord>(fcitx::Text(displayText), c,
                                                    choosing->originalCursor,
                                                    keyHandler_, callback);
      candidateList->append(std::move(candidate));
    }
  } else if (selectingDictionary != nullptr) {
    size_t index = 0;
    for (const auto& menuItem : selectingDictionary->menu) {
      std::string displayText = menuItem;

      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoDictionaryServiceWord>(
              fcitx::Text(displayText), index, selectingDictionary, keyHandler_,
              callback);
      candidateList->append(std::move(candidate));
      index++;
    }
  } else if (showingCharInfo != nullptr) {
    std::vector<std::string> menu;
    menu.emplace_back(fmt::format(FmtRuntime(_("UTF8 String Length: {0}")),
                                  showingCharInfo->selectedPhrase.length()));
    size_t count = CodePointCount(showingCharInfo->selectedPhrase);
    menu.emplace_back(
        fmt::format(FmtRuntime(_("Code Point Count: {0}")), count));

    for (const auto& menuItem : menu) {
      std::string displayText = menuItem;

      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoTextOnlyCandidateWord>(
              fcitx::Text(displayText));
      candidateList->append(std::move(candidate));
    }
  } else if (associatedPhrases != nullptr) {
    std::vector<InputStates::ChoosingCandidate::Candidate> candidates =
        associatedPhrases->candidates;

    if (associatedPhrases->autoTriggered) {
      // If autoTriggered, show only the first candidate, and select it
      // immediately when user press Enter/Return.
      if (!candidates.empty()) {
        const auto& c = candidates.front();
        std::unique_ptr<fcitx::CandidateWord> candidate =
            std::make_unique<McBopomofoAssociatedPhraseCandidateWord>(
                fcitx::Text(c.value), c, associatedPhrases->prefixReading,
                associatedPhrases->prefixValue,
                associatedPhrases->prefixCursorIndex, keyHandler_, callback);
        candidateList->append(std::move(candidate));
      }
    } else {
      for (const auto& c : candidates) {
        std::unique_ptr<fcitx::CandidateWord> candidate =
            std::make_unique<McBopomofoAssociatedPhraseCandidateWord>(
                fcitx::Text(c.value), c, associatedPhrases->prefixReading,
                associatedPhrases->prefixValue,
                associatedPhrases->prefixCursorIndex, keyHandler_, callback);
        candidateList->append(std::move(candidate));
      }
    }
  } else if (associatedPhrasesPlain != nullptr) {
    std::vector<InputStates::ChoosingCandidate::Candidate> candidates =
        associatedPhrasesPlain->candidates;
    for (const auto& c : candidates) {
      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoCandidateWord>(fcitx::Text(c.value), c, 0,
                                                    keyHandler_, callback);
      candidateList->append(std::move(candidate));
    }
  } else if (selectingFeature != nullptr) {
    size_t index = 0;
    for (const auto& menuItem : selectingFeature->features) {
      std::string displayText = menuItem.name;

      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoFeatureWord>(fcitx::Text(displayText),
                                                  index, selectingFeature,
                                                  keyHandler_, callback);
      candidateList->append(std::move(candidate));
      index++;
    }
  } else if (selectingDateMacro != nullptr) {
    for (const auto& displayText : selectingDateMacro->menu) {
      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoDirectInsertWord>(fcitx::Text(displayText),
                                                       displayText, callback);
      candidateList->append(std::move(candidate));
    }
  } else if (numberInput != nullptr) {
    for (const auto& displayText : numberInput->candidates) {
      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoDirectInsertWord>(fcitx::Text(displayText),
                                                       displayText, callback);
      candidateList->append(std::move(candidate));
    }
  } else if (icuTransformInput != nullptr) {
    for (const auto& displayText : icuTransformInput->candidates) {
      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoDirectInsertWord>(fcitx::Text(displayText),
                                                       displayText, callback);
      candidateList->append(std::move(candidate));
    }
  } else if (customMenu != nullptr) {
    size_t index = 0;
    for (const auto& entry : customMenu->entries) {
      std::string displayText = entry.name;
      std::unique_ptr<fcitx::CandidateWord> candidate =
          std::make_unique<McBopomofoCustomMenuWord>(fcitx::Text(displayText),
                                                     index, customMenu);
      candidateList->append(std::move(candidate));
      index++;
    }
  }

  candidateList->toCursorMovable()->nextCandidate();
  context->inputPanel().reset();
  context->inputPanel().setCandidateList(std::move(candidateList));
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);

  auto* notEmpty = dynamic_cast<InputStates::NotEmpty*>(current);
  if (notEmpty != nullptr) {
    updatePreedit(context, notEmpty);
  }
}

void McBopomofoEngine::handleMarkingState(fcitx::InputContext* context,
                                          InputState* /*unused*/,
                                          InputStates::Marking* current) {
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  updatePreedit(context, current);
}

void McBopomofoEngine::handleStateWithCustomInput(fcitx::InputContext* context,
                                                  std::string composingBuffer) {
  context->inputPanel().reset();
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);

  bool useClientPreedit =
      context->capabilityFlags().test(fcitx::CapabilityFlag::Preedit);
  fcitx::TextFormatFlags normalFormat{useClientPreedit
                                          ? fcitx::TextFormatFlag::Underline
                                          : fcitx::TextFormatFlag::NoFlag};
  fcitx::Text preedit;
  preedit.append(composingBuffer, normalFormat);
  preedit.setCursor(static_cast<int>(composingBuffer.length()));

  if (useClientPreedit) {
    context->inputPanel().setClientPreedit(preedit);
  } else {
    context->inputPanel().setPreedit(preedit);
  }
  context->updatePreedit();
}

fcitx::CandidateLayoutHint McBopomofoEngine::getCandidateLayoutHint() const {
  fcitx::CandidateLayoutHint layoutHint = fcitx::CandidateLayoutHint::NotSet;

  if (dynamic_cast<InputStates::NumberInput*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::IcuTransformInput*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::SelectingDictionary*>(state_.get()) !=
          nullptr ||
      dynamic_cast<InputStates::ShowingCharInfo*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::SelectingFeature*>(state_.get()) != nullptr ||
      dynamic_cast<InputStates::SelectingDateMacro*>(state_.get()) != nullptr) {
    return fcitx::CandidateLayoutHint::Vertical;
  }

  auto* choosingCandidate =
      dynamic_cast<InputStates::ChoosingCandidate*>(state_.get());
  if (choosingCandidate != nullptr) {
    auto candidates = choosingCandidate->candidates;
    for (const InputStates::ChoosingCandidate::Candidate& candidate :
         candidates) {
      std::string value = candidate.value;
      if (McBopomofo::CodePointCount(value) >
          kForceVerticalCandidateThreshold) {
        return fcitx::CandidateLayoutHint::Vertical;
      }
    }
  }

  switch (config_.candidateLayout.value()) {
    case McBopomofo::CandidateLayoutHint::Vertical:
      layoutHint = fcitx::CandidateLayoutHint::Vertical;
      break;
    case McBopomofo::CandidateLayoutHint::Horizontal:
      layoutHint = fcitx::CandidateLayoutHint::Horizontal;
      break;
    case McBopomofo::CandidateLayoutHint::NotSet:
      layoutHint = fcitx::CandidateLayoutHint::NotSet;
      break;
  }

  return layoutHint;
}

void McBopomofoEngine::updatePreedit(fcitx::InputContext* context,
                                     InputStates::NotEmpty* state) {
  bool useClientPreedit =
      context->capabilityFlags().test(fcitx::CapabilityFlag::Preedit);
  fcitx::TextFormatFlags normalFormat{useClientPreedit
                                          ? fcitx::TextFormatFlag::Underline
                                          : fcitx::TextFormatFlag::NoFlag};
  fcitx::Text preedit;
  if (auto* marking = dynamic_cast<InputStates::Marking*>(state)) {
    preedit.append(marking->head, normalFormat);
    preedit.append(marking->markedText, fcitx::TextFormatFlag::HighLight);
    preedit.append(marking->tail, normalFormat);
  } else {
    // Note: dynamic_cast<InputStates::Marking*> in enterNewState() ensures
    // state is not nullptr
    // NOLINTNEXTLINE(clang-analyzer-core.NonNullParamChecker)
    preedit.append(state->composingBuffer, normalFormat);
  }
  preedit.setCursor(static_cast<int>(state->cursorIndex));

  if (useClientPreedit) {
    context->inputPanel().setClientPreedit(preedit);
  } else {
    context->inputPanel().setPreedit(preedit);
  }

  context->inputPanel().setAuxDown(fcitx::Text(state->tooltip));
  context->updatePreedit();
}

void McBopomofoEngine::showAndClearUserFileIssues() {
  size_t numIssues = 0;
  const size_t MAX_ISSUES = 3;

  std::stringstream sst;
  for (const auto& issue : userFileIssues_) {
    switch (issue.fileType) {
      case McBopomofoLM::UserFileType::USER_PHRASES:
        sst << _("User Phrases");
        break;
      case McBopomofoLM::UserFileType::EXCLUDED_PHRASES:
        sst << _("Excluded Phrases");
        break;
      case McBopomofoLM::UserFileType::PHRASE_REPLACEMENT_MAP:
        sst << _("Phrase Replacement File");
        break;
      default:
        // should not happen
        break;
    }

    sst << " (";
    sst << issue.path.string();
    sst << ") ";
    sst << fmt::format(FmtRuntime(_("line {0}")), issue.lineNumber);
    sst << ": ";

    switch (issue.issueType) {
      case McBopomofoLM::IssueType::NO_ISSUE:
        // Ignored.
        break;
      case McBopomofoLM::IssueType::MISSING_SECOND_COLUMN:
        sst << _("Only one column was found.");
        break;
      case McBopomofoLM::IssueType::NULL_CHARACTER_IN_TEXT:
        sst << _("Illegal NULL character was found.");
        break;
      default:
        // should not happen
        break;
    }
    sst << "\n";

    ++numIssues;
    if (numIssues >= MAX_ISSUES) {
      break;
    }
  }

  if (userFileIssues_.size() > MAX_ISSUES) {
    sst << "\n";
    size_t remainingIssues = userFileIssues_.size() - MAX_ISSUES;

    if (remainingIssues == 1) {
      sst << _("And one more issue.");
    } else {
      sst << fmt::format(FmtRuntime(_("And {0} more issues.")),
                         remainingIssues);
    }
    sst << "\n";
  }

  if (notifications()) {
    notifications()->call<fcitx::INotifications::showTip>(
        "aichewing-user-file-issues", _("AIChewing"), "fcitx_aichewing",
        _("Issues found in user files"), sst.str(),
        kFcitx5NotificationTimeoutInMs);
  } else {
    FCITX_MCBOPOMOFO_ERROR() << sst.str();
  }
  userFileIssues_.clear();
}

#pragma region LLM

bool McBopomofoEngine::isSensitive(fcitx::InputContext* context) {
  return context->capabilityFlags().testAny(
      fcitx::CapabilityFlag::PasswordOrSensitive);
}

LlmClientConfig McBopomofoEngine::llmClientConfig(
    std::string systemPrompt) const {
  LlmClientConfig config;
  config.backend = config_.llmBackend.value();
  config.model = config_.llmModel.value();
  config.executable = config_.llmExecutable.value();
  config.customCommand = config_.llmCustomCommand.value();
  config.systemPrompt = std::move(systemPrompt);
  return config;
}

void McBopomofoEngine::updateLlmConfig() {
  // Changing the backend drops its requests without an answer, and a backend
  // that failed before may work now.
  dropProofreadingResults();
  llmConsecutiveFailures_ = 0;
  llmFailureNotified_ = false;

  LlmClientConfig conversion =
      llmClientConfig(LlmCorrection::ConversionSystemPrompt());
  LlmClientConfig proofreading =
      llmClientConfig(LlmCorrection::ProofreadingSystemPrompt());

  // The two features have clients of their own, so that a request of one
  // never has to wait for a request of the other.
  if (conversionClient_ == nullptr) {
    conversionClient_ =
        std::make_unique<LlmClient>(&instance_->eventLoop(), conversion);
    proofreadingClient_ =
        std::make_unique<LlmClient>(&instance_->eventLoop(), proofreading);
  } else {
    conversionClient_->setConfig(conversion);
    proofreadingClient_->setConfig(proofreading);
  }

  if (!config_.llmConversionEnabled.value()) {
    conversionTimer_->setEnabled(false);
    conversionClient_->shutdown();
  }
  lastConversionPrompt_.clear();
  if (config_.llmProofreadingMode.value() == LlmProofreadingMode::Off) {
    invalidateProofreading();
    proofreadingClient_->shutdown();
  }
}

void McBopomofoEngine::restartTimer(fcitx::EventSourceTime* timer,
                                    uint64_t usec) {
  timer->setNextInterval(usec);
  timer->setOneShot();
}

bool McBopomofoEngine::llmAvailable() const {
  return llmConsecutiveFailures_ < kMaxLlmConsecutiveFailures ||
         fcitx::now(CLOCK_MONOTONIC) >= llmRetryTime_;
}

void McBopomofoEngine::noteLlmResult(bool ok) {
  if (ok) {
    llmConsecutiveFailures_ = 0;
    llmFailureNotified_ = false;
    return;
  }

  ++llmConsecutiveFailures_;
  if (llmConsecutiveFailures_ < kMaxLlmConsecutiveFailures) {
    return;
  }
  llmRetryTime_ = fcitx::now(CLOCK_MONOTONIC) + kLlmRetryDelayUsec;
  // Typing goes on as usual without the LLM, so say why nothing is being
  // corrected, but only once.
  if (!llmFailureNotified_ && notifications()) {
    llmFailureNotified_ = true;
    notifications()->call<fcitx::INotifications::showTip>(
        "aichewing-llm-failure", _("AIChewing"), "fcitx_aichewing",
        _("AI correction is not working"),
        _("The AI backend can't be started or returns errors. Check that "
          "the claude or codex command is installed and logged in, or "
          "change the backend in the settings."),
        kLlmFailureNotificationTimeoutInMs);
  }
}

void McBopomofoEngine::scheduleLlmConversion(fcitx::InputContext* context) {
  if (!config_.llmConversionEnabled.value() || !llmAvailable() ||
      keyHandler_->inputMode() != InputMode::McBopomofo ||
      dynamic_cast<InputStates::Inputting*>(state_.get()) == nullptr ||
      isSensitive(context)) {
    conversionTimer_->setEnabled(false);
    return;
  }

  conversionContext_ = context->watch();
  // The user has started typing: have the backend ready by the first pause.
  conversionClient_->prewarm();
  restartTimer(
      conversionTimer_.get(),
      static_cast<uint64_t>(config_.llmConversionDelay.value()) * kUsecPerMsec);
}

void McBopomofoEngine::cancelLlmConversion() {
  conversionTimer_->setEnabled(false);
  if (conversionClient_ != nullptr) {
    conversionClient_->cancel();
  }
  lastConversionPrompt_.clear();
}

void McBopomofoEngine::requestLlmConversion() {
  auto* context = conversionContext_.get();
  if (context == nullptr || !context->hasFocus() ||
      dynamic_cast<InputStates::Inputting*>(state_.get()) == nullptr) {
    return;
  }

  LlmConversionRequest request = keyHandler_->buildLlmConversionRequest();
  LlmContext around = llmContextAround(context);
  const std::string& precedingText = around.before;
  // A single character can only be judged by what comes before it.
  if (request.freeSlotCount == 0 ||
      (request.freeSlotCount == 1 && precedingText.empty())) {
    return;
  }

  std::string prompt = LlmCorrection::BuildConversionPrompt(
      request, precedingText, around.after);
  if (prompt == lastConversionPrompt_) {
    return;
  }
  lastConversionPrompt_ = prompt;
  FCITX_MCBOPOMOFO_DEBUG() << "LLM conversion request:\n" << prompt;
  conversionClient_->request(
      prompt, [this, request, around](bool ok, const std::string& text) {
        FCITX_MCBOPOMOFO_DEBUG() << "LLM conversion answer ("
                                 << (ok ? "ok" : "failed") << "): " << text;
        handleLlmConversionResult(request, around, ok, text);
      });
}

void McBopomofoEngine::handleLlmConversionResult(
    const LlmConversionRequest& request, const LlmContext& around, bool ok,
    const std::string& text) {
  noteLlmResult(ok);
  if (!ok) {
    // Allow the same question to be asked again.
    lastConversionPrompt_.clear();
    return;
  }

  // The answer is only applied if the user is still typing, and not while
  // the user is doing something else such as choosing a candidate.
  auto* context = conversionContext_.get();
  if (context == nullptr || !context->hasFocus() ||
      dynamic_cast<InputStates::Inputting*>(state_.get()) == nullptr) {
    return;
  }

  std::vector<LlmConversionChange> changes = keyHandler_->applyLlmConversion(
      request, LlmCorrection::CleanResponse(text));
  if (changes.empty()) {
    return;
  }

  // The buffer as it's now is what the LLM has answered for, so don't ask
  // again, unless the user has typed more in the meantime.
  LlmConversionRequest current = keyHandler_->buildLlmConversionRequest();
  if (current.readings == request.readings) {
    lastConversionPrompt_ = LlmCorrection::BuildConversionPrompt(
        current, around.before, around.after);
  }

  // Tell the user what has changed, since it's easy to miss.
  std::string tooltip;
  for (const auto& change : changes) {
    tooltip += tooltip.empty() ? "AI: " : ", ";
    tooltip += change.before + "→" + change.after;
  }
  auto inputting = keyHandler_->buildInputtingState();
  if (!inputting->tooltip.empty()) {
    tooltip = inputting->tooltip + " / " + tooltip;
  }
  enterNewState(context, std::make_unique<InputStates::Inputting>(
                             inputting->composingBuffer, inputting->cursorIndex,
                             tooltip));
}

static std::string LastLineBeforeCursor(fcitx::InputContext* context) {
  if (!context->capabilityFlags().test(
          fcitx::CapabilityFlag::SurroundingText) ||
      !context->surroundingText().isValid()) {
    return "";
  }
  const auto& surrounding = context->surroundingText();
  std::string before =
      SubstringToCodePoints(surrounding.text(), surrounding.cursor());
  size_t newline = before.find_last_of("\r\n");
  return newline == std::string::npos ? before : before.substr(newline + 1);
}

McBopomofoEngine::LlmContext McBopomofoEngine::llmContextAround(
    fcitx::InputContext* context) const {
  LlmContext around;
  auto limit = static_cast<size_t>(config_.llmContextLength.value());
  if (limit > 0 &&
      context->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
      context->surroundingText().isValid()) {
    // Everything the application reports, on both sides of the cursor. The
    // nearest text matters most, so that is what is kept if there is too
    // much: two thirds of the limit before the cursor, and the rest after.
    const auto& surrounding = context->surroundingText();
    const std::string& text = surrounding.text();
    std::string before = SubstringToCodePoints(text, surrounding.cursor());
    std::string after = text.substr(before.length());
    size_t afterLimit = std::min(limit / 3, CodePointCount(after));
    around.after = SubstringToCodePoints(after, afterLimit);
    around.before = LlmCorrection::LastCodePoints(before, limit - afterLimit);
  }
  if (around.before.empty() && proofreadingContext_.get() == context) {
    // What has been typed here, which we know without the application.
    around.before =
        LlmCorrection::LastCodePoints(recentText_, kTypedContextCodePoints);
  }
  return around;
}

void McBopomofoEngine::noteCommittedText(fcitx::InputContext* context,
                                         const std::string& text,
                                         bool mayProofread) {
  if (text.empty()) {
    return;
  }
  if (isSensitive(context)) {
    invalidateProofreading();
    return;
  }
  if (proofreadingContext_.get() != context) {
    invalidateProofreading();
    proofreadingContext_ = context->watch();
  }

  recentText_ = LlmCorrection::LastCodePoints(recentText_ + text,
                                              kMaxRecentTextCodePoints);
  if (proofreadingRequest_.has_value()) {
    proofreadingRequest_->after += text;
  }
  if (proofreadingSuggestion_.has_value()) {
    proofreadingSuggestion_->after += text;
  }

  if (mayProofread &&
      config_.llmProofreadingMode.value() == LlmProofreadingMode::Automatic) {
    // Wait a little, in case more text follows right away.
    restartTimer(proofreadingTimer_.get(), kProofreadingDelayUsec);
  }
}

void McBopomofoEngine::notePassedThroughKey(fcitx::InputContext* context,
                                            const fcitx::Key& key) {
  if (key.isModifier() || proofreadingContext_.get() == nullptr) {
    return;
  }
  if (proofreadingContext_.get() != context ||
      key.states().testAny(fcitx::KeyStates{fcitx::KeyState::Ctrl,
                                            fcitx::KeyState::Alt,
                                            fcitx::KeyState::Super})) {
    invalidateProofreading();
    return;
  }

  if (key.sym() == FcitxKey_BackSpace) {
    // The application deletes the character before the cursor.
    std::vector<std::string> codePoints = Split(recentText_);
    dropProofreadingResults();
    if (codePoints.size() <= 1) {
      invalidateProofreading();
      return;
    }
    recentText_.resize(recentText_.length() - codePoints.back().length());
    return;
  }

  // The application inserts the character of the key, such as a space or an
  // uppercase letter.
  std::string character = fcitx::Key::keySymToUTF8(key.sym());
  constexpr unsigned char kFirstPrintable = 0x20;
  constexpr unsigned char kDelete = 0x7f;
  if (!character.empty() &&
      static_cast<unsigned char>(character[0]) >= kFirstPrintable &&
      static_cast<unsigned char>(character[0]) != kDelete) {
    noteCommittedText(context, character, /*mayProofread=*/false);
    return;
  }

  // Anything else, such as Enter or an arrow key, may move the cursor.
  invalidateProofreading();
}

void McBopomofoEngine::dropProofreadingResults() {
  proofreadingRequest_.reset();
  proofreadingSuggestion_.reset();
  applyProofreadingWhenReady_ = false;
  proofreadingTimer_->setEnabled(false);
  if (proofreadingClient_ != nullptr) {
    proofreadingClient_->cancel();
  }
  clearNotice();
}

void McBopomofoEngine::invalidateProofreading() {
  dropProofreadingResults();
  recentText_.clear();
  lastProofreadTarget_.clear();
  proofreadingContext_.unwatch();
}

bool McBopomofoEngine::canApplyProofreading() const {
  // Committing is where the state machine rests after a commit, so it counts
  // as having no composing buffer.
  return dynamic_cast<InputStates::Empty*>(state_.get()) != nullptr ||
         dynamic_cast<InputStates::Committing*>(state_.get()) != nullptr ||
         dynamic_cast<InputStates::Inputting*>(state_.get()) != nullptr;
}

bool McBopomofoEngine::handleProofreadingKey(fcitx::InputContext* context) {
  if (config_.llmProofreadingMode.value() == LlmProofreadingMode::Off ||
      isSensitive(context)) {
    return false;
  }
  if (!canApplyProofreading()) {
    return false;
  }

  bool sameContext = proofreadingContext_.get() == context;
  if (sameContext && proofreadingSuggestion_.has_value()) {
    applyProofreading(context);
    return true;
  }
  if (sameContext && proofreadingRequest_.has_value()) {
    applyProofreadingWhenReady_ = true;
    showNotice(context, _("AI: proofreading..."), kWaitingNoticeUsec);
    return true;
  }

  // Nothing is known about the text before the cursor: ask the application.
  if (!sameContext || recentText_.empty()) {
    std::string line = LastLineBeforeCursor(context);
    if (line.empty()) {
      return false;
    }
    invalidateProofreading();
    proofreadingContext_ = context->watch();
    recentText_ = LlmCorrection::LastCodePoints(line, kMaxRecentTextCodePoints);
  }

  // The user asks for it, so proofread even what has been proofread. The
  // request may fail at once, in which case the flag is already cleared and
  // the failure is already shown when startProofreading() returns.
  lastProofreadTarget_.clear();
  applyProofreadingWhenReady_ = true;
  if (!startProofreading(context)) {
    applyProofreadingWhenReady_ = false;
    return false;
  }
  if (proofreadingRequest_.has_value()) {
    showNotice(context, _("AI: proofreading..."), kWaitingNoticeUsec);
  }
  return true;
}

bool McBopomofoEngine::startProofreading(fcitx::InputContext* context) {
  if (config_.llmProofreadingMode.value() == LlmProofreadingMode::Off ||
      isSensitive(context) || proofreadingContext_.get() != context) {
    return false;
  }
  // When the user asks, try even if the LLM has been failing.
  if (!applyProofreadingWhenReady_ && !llmAvailable()) {
    return false;
  }

  // What is remembered starts over whenever the cursor may have moved, and
  // after that it only has what was typed since. If the application reports
  // its text, proofread the whole line before the cursor again instead, so
  // that the text typed earlier keeps being checked as the user goes on. The
  // user who doesn't want the application's text sent doesn't get this.
  if (config_.llmContextLength.value() > 0) {
    std::string line = LastLineBeforeCursor(context);
    if (line.length() > recentText_.length() &&
        LlmCorrection::EndsWith(line, recentText_)) {
      recentText_ =
          LlmCorrection::LastCodePoints(line, kMaxRecentTextCodePoints);
    }
  }

  std::string target =
      LlmCorrection::LastCodePoints(recentText_, kProofreadingTargetCodePoints);
  // Text without any Chinese character has nothing for us to correct.
  bool allAscii = std::all_of(target.cbegin(), target.cend(), [](char c) {
    return static_cast<unsigned char>(c) < 0x80;
  });
  if (allAscii || CodePointCount(target) < 2 ||
      target == lastProofreadTarget_) {
    return false;
  }
  lastProofreadTarget_ = target;

  // The context is the text around the proofread text. If the application
  // reports its text and that ends with the proofread text, the context is
  // what is around it there; otherwise it's what was typed before it.
  LlmContext around = llmContextAround(context);
  std::string precedingText;
  if (LlmCorrection::EndsWith(around.before, target)) {
    precedingText =
        around.before.substr(0, around.before.length() - target.length());
  } else {
    around.after.clear();
    precedingText = LlmCorrection::LastCodePoints(
        recentText_.substr(0, recentText_.length() - target.length()),
        kTypedContextCodePoints);
  }
  std::string prompt = LlmCorrection::BuildProofreadingPrompt(
      precedingText, target, around.after);
  FCITX_MCBOPOMOFO_DEBUG() << "LLM proofreading request:\n" << prompt;
  proofreadingRequest_ = Proofreading{target, "", ""};
  proofreadingClient_->request(
      prompt, [this, target](bool ok, const std::string& text) {
        FCITX_MCBOPOMOFO_DEBUG() << "LLM proofreading answer ("
                                 << (ok ? "ok" : "failed") << "): " << text;
        handleProofreadingResult(target, ok, text);
      });
  return true;
}

void McBopomofoEngine::handleProofreadingResult(const std::string& target,
                                                bool ok,
                                                const std::string& text) {
  noteLlmResult(ok);
  // The answer is for a request that has been dropped or replaced.
  if (!proofreadingRequest_.has_value() ||
      proofreadingRequest_->target != target) {
    return;
  }
  Proofreading proofreading = std::move(*proofreadingRequest_);
  proofreadingRequest_.reset();
  bool apply = applyProofreadingWhenReady_;
  applyProofreadingWhenReady_ = false;

  auto* context = proofreadingContext_.get();
  if (context == nullptr) {
    invalidateProofreading();
    return;
  }

  std::string corrected =
      ok ? LlmCorrection::CleanProofreadingResponse(target, text) : "";
  if (ok && LlmCorrection::IsPlausibleProofreading(target, corrected)) {
    proofreading.corrected = corrected;
    proofreadingSuggestion_ = std::move(proofreading);
    // The user may have opened a candidate panel while waiting. The
    // correction is then only suggested, like one nobody asked for.
    if (apply && canApplyProofreading()) {
      applyProofreading(context);
      return;
    }
    const auto& keys = config_.llmProofreadingKey.value();
    std::string notice =
        "AI: " + LlmCorrection::DescribeCorrection(target, corrected);
    if (!keys.empty()) {
      notice +=
          "  [" + keys[0].toString(fcitx::KeyStringFormat::Localized) + "]";
    }
    showNotice(context, notice, kSuggestionNoticeUsec);
    return;
  }

  if (ok) {
    // The newer text has nothing to correct: an older suggestion is void.
    proofreadingSuggestion_.reset();
    clearNotice();
  } else {
    lastProofreadTarget_.clear();
  }
  if (apply) {
    showNotice(context,
               ok ? _("AI: nothing to correct") : _("AI: proofreading failed"),
               kShortNoticeUsec);
  }
}

void McBopomofoEngine::applyProofreading(fcitx::InputContext* context) {
  if (!proofreadingSuggestion_.has_value()) {
    return;
  }
  Proofreading suggestion = std::move(*proofreadingSuggestion_);
  proofreadingSuggestion_.reset();
  clearNotice();

  // Only the end of the text can be edited, so everything from the first
  // changed character on is deleted and typed again, including what was
  // committed after the proofread text.
  std::string original = suggestion.target + suggestion.after;
  std::string corrected = suggestion.corrected + suggestion.after;
  LlmCorrection::TailEdit edit =
      LlmCorrection::ComputeTailEdit(original, corrected);
  if (!LlmCorrection::EndsWith(recentText_, original) ||
      edit.deletedCodePoints > kMaxProofreadingDeletedCodePoints) {
    dropProofreadingResults();
    return;
  }

  // The application must not have a preedit while its text is edited. The
  // composing buffer is put back once we are done.
  bool isInputting =
      dynamic_cast<InputStates::Inputting*>(state_.get()) != nullptr;
  if (isInputting &&
      context->capabilityFlags().test(fcitx::CapabilityFlag::Preedit)) {
    context->inputPanel().setClientPreedit(fcitx::Text{});
    context->updatePreedit();
  }

  enum class Outcome { Applied, TextChanged, CannotDelete };
  Outcome outcome = Outcome::TextChanged;
  auto count = static_cast<unsigned int>(edit.deletedCodePoints);
  if (context->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
      context->surroundingText().isValid()) {
    // The application tells us its text: delete only if the whole proofread
    // text is right before the cursor, and not just the part to delete,
    // which may be a single character that is found in many places. An
    // application may report less text than that; what it reports must then
    // be the end of the proofread text and cover what is deleted.
    const auto& surrounding = context->surroundingText();
    std::string before =
        SubstringToCodePoints(surrounding.text(), surrounding.cursor());
    bool matches = LlmCorrection::EndsWith(before, original) ||
                   (before.length() >= edit.deleted.length() &&
                    LlmCorrection::EndsWith(original, before));
    if (surrounding.cursor() == surrounding.anchor() && matches) {
      if (count > 0) {
        context->deleteSurroundingText(-static_cast<int>(count), count);
      }
      outcome = Outcome::Applied;
    }
  } else if (!config_.llmProofreadingBackspace.value() ||
             !LlmCorrection::CanDeleteWithBackspace(edit.deleted)) {
    outcome = Outcome::CannotDelete;
  } else {
    // The application doesn't tell us its text, which is typical of
    // terminals, and the user has allowed us to go by what we have seen:
    // every key since the commit has gone through us, so the text should
    // still be before the cursor. Delete it like the user would.
    for (unsigned int i = 0; i < count; ++i) {
      context->forwardKey(fcitx::Key(FcitxKey_BackSpace), /*isRelease=*/false);
      context->forwardKey(fcitx::Key(FcitxKey_BackSpace), /*isRelease=*/true);
    }
    outcome = Outcome::Applied;
  }

  switch (outcome) {
    case Outcome::Applied:
      context->commitString(edit.inserted);
      recentText_ =
          recentText_.substr(0, recentText_.length() - original.length()) +
          corrected;
      lastProofreadTarget_ = LlmCorrection::LastCodePoints(
          recentText_, kProofreadingTargetCodePoints);
      showNotice(context,
                 "AI ✓ " + LlmCorrection::DescribeCorrection(
                               suggestion.target, suggestion.corrected),
                 kShortNoticeUsec);
      break;
    case Outcome::TextChanged:
      invalidateProofreading();
      proofreadingContext_ = context->watch();
      showNotice(context, _("AI: the text has changed, nothing was corrected"),
                 kShortNoticeUsec);
      break;
    case Outcome::CannotDelete:
      showNotice(context,
                 _("AI: can't correct here, this application doesn't report "
                   "its text (see the Backspace option in the settings)"),
                 kSuggestionNoticeUsec);
      break;
  }

  if (isInputting) {
    enterNewState(context, keyHandler_->buildInputtingState());
  }
}

void McBopomofoEngine::showNotice(fcitx::InputContext* context,
                                  const std::string& text, uint64_t usec) {
  notice_ = text;
  updateNoticeInPanel(context);
  restartTimer(noticeTimer_.get(), usec);
}

void McBopomofoEngine::clearNotice() {
  if (notice_.empty()) {
    return;
  }
  notice_.clear();
  noticeTimer_->setEnabled(false);
  if (auto* context = proofreadingContext_.get()) {
    context->inputPanel().setAuxUp(fcitx::Text{});
    context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }
}

void McBopomofoEngine::updateNoticeInPanel(fcitx::InputContext* context) {
  if (notice_.empty() || proofreadingContext_.get() != context) {
    return;
  }
  context->inputPanel().setAuxUp(fcitx::Text(notice_));
  context->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
}

#pragma endregion LLM

FCITX_ADDON_FACTORY(McBopomofoEngineFactory);

}  // namespace McBopomofo
