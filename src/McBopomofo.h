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

#ifndef SRC_MCBOPOMOFO_H_
#define SRC_MCBOPOMOFO_H_

#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx/action.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>

#include <memory>
#include <optional>
#include <string>
#include <type_traits>

#include "InputState.h"
#include "KeyHandler.h"
#include "LanguageModelLoader.h"
#include "LlmClient.h"
#include "PathCompat.h"

namespace McBopomofo {

enum class BopomofoKeyboardLayout {
  Standard,
  Eten,
  Hsu,
  Et26,
  HanyuPinyin,
  IBM
};
FCITX_CONFIG_ENUM_NAME_WITH_I18N(BopomofoKeyboardLayout, N_("standard"),
                                 N_("eten"), N_("hsu"), N_("et26"),
                                 N_("hanyupinyin"), N_("ibm"));

enum class SelectionKeys {
  Key_123456789,
  Key_asdfghjkl,
  Key_asdfzxcvb,
};
FCITX_CONFIG_ENUM_NAME_WITH_I18N(SelectionKeys, N_("123456789"),
                                 N_("asdfghjkl"), N_("asdfzxcvb"));

enum class CandidateLayoutHint { NotSet, Vertical, Horizontal };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(CandidateLayoutHint, N_("Not Set"),
                                 N_("Vertical"), N_("Horizontal"));

enum class SelectPhrase { BeforeCursor, AfterCursor };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(SelectPhrase, N_("before_cursor"),
                                 N_("after_cursor"));

enum class MovingCursorOption { Disabled, UseJK, UseHL };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(MovingCursorOption,
                                 N_("Moving cursor is not allowed"),
                                 N_("J and K keys move cursor"),
                                 N_("H and L keys move cursor"));

enum class ShiftLetterKeys { DirectlyOutputUppercase, PutLowercaseToBuffer };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(ShiftLetterKeys,
                                 N_("directly_output_uppercase"),
                                 N_("put_lowercase_to_buffer"));

FCITX_CONFIG_ENUM_NAME_WITH_I18N(LlmBackend, N_("Claude Code"), N_("Codex CLI"),
                                 N_("Custom command"));

// When the committed text is proofread by the LLM.
enum class LlmProofreadingMode {
  // Never.
  Off,
  // When the user presses the proofreading key.
  Manual,
  // After every commit. The correction is only suggested: the user presses
  // the proofreading key to apply it.
  Automatic,
};
FCITX_CONFIG_ENUM_NAME_WITH_I18N(LlmProofreadingMode, N_("Off"),
                                 N_("When the proofreading key is pressed"),
                                 N_("Automatically after committing text"));

constexpr char kDefaultOpenFileWith[] = "xdg-open";
constexpr char kDefaultAddPhraseHookPath[] =
    "/usr/share/fcitx5/data/aichewing-add-phrase-hook.sh";

FCITX_CONFIG_ENUM_NAME_WITH_I18N(KeyHandlerCtrlEnter, N_("disabled"),
                                 N_("output_bpmf_reading"),
                                 N_("output_html_ruby_text"),
                                 N_("output_hanyu_pinyin"),
                                 N_("output_taiwan_braille_unicode"),
                                 N_("output_taiwan_braille_ascii"));

FCITX_CONFIGURATION(
    McBopomofoConfig,
    // Keyboard layout: standard, eten, etc.
    fcitx::OptionWithAnnotation<BopomofoKeyboardLayout,
                                BopomofoKeyboardLayoutI18NAnnotation>
        bopomofoKeyboardLayout{this, "BopomofoKeyboardLayout",
                               _("Bopomofo Keyboard Layout"),
                               BopomofoKeyboardLayout::Standard};

    // Candidate layout.
    fcitx::OptionWithAnnotation<CandidateLayoutHint,
                                CandidateLayoutHintI18NAnnotation>
        candidateLayout{this, "CandidateLayout", _("Candidate List Layout"),
                        CandidateLayoutHint::NotSet};

    // Select selection keys.
    fcitx::OptionWithAnnotation<SelectionKeys, SelectionKeysI18NAnnotation>
        selectionKeys{this, "SelectionKeys", _("Selection Keys"),
                      SelectionKeys::Key_123456789};

    // Select count of selection keys.
    fcitx::Option<int, fcitx::IntConstrain> selectionKeysCount{
        this, "SelectionKeysCount", _("Selection Keys Count"), 9,
        fcitx::IntConstrain(4, 9)};

    // Space key chooses candidate.
    fcitx::Option<bool> chooseCandidateUsingSpace{
        this, "ChooseCandidateUsingSpace", _("Space key chooses candidate"),
        true};

    // Select the phrase as candidate before or after the cursor.
    fcitx::OptionWithAnnotation<SelectPhrase, SelectPhraseI18NAnnotation>
        selectPhrase{this, "SelectPhrase", _("Show Candidate Phrase"),
                     SelectPhrase::BeforeCursor};

    // Move the cursor at the end of the selected candidate phrase.
    fcitx::Option<bool> moveCursorAfterSelection{
        this, "MoveCursorAfterSelection", _("Move cursor after selection"),
        false};

    // This defines an option with annotation for MovingCursorOption
    // enumeration, which configures the cursor behavior when typing in
    // McBopomofo input method. The option allows users to customize how the
    // cursor moves after character selection.
    fcitx::OptionWithAnnotation<MovingCursorOption,
                                MovingCursorOptionI18NAnnotation>
        allowMovingCursorWhenChoosingCandidates{
            this, "AllowMovingCursorWhenChoosingCandidates",
            _("When Choosing Candidates"), MovingCursorOption::Disabled};

    // ESC key clears entire composing buffer.
    fcitx::Option<bool> escKeyClearsEntireComposingBuffer{
        this, "EscKeyClearsEntireComposingBuffer",
        _("ESC key clears entire composing buffer"), false};

    // Keep an uncomposable reading editable; a new Bopomofo component replaces
    // its existing tone marker so the user can continue the reading.
    fcitx::Option<bool> keepInvalidSyllableForFurtherInput{
        this, "KeepInvalidSyllableForFurtherInput",
        _("Keep invalid syllable for further input"), false};

    // Allow inputting Chinese when Caps Lock is on.
    fcitx::Option<bool> capsLockAllowChineseInput{
        this, "capsLockAllowChineseInput",
        _("Allow typing in Chinese while Caps Lock is on (like MS IME)"),
        false};

    // Shift + letter keys.
    fcitx::OptionWithAnnotation<ShiftLetterKeys, ShiftLetterKeysI18NAnnotation>
        shiftLetterKeys{this, "ShiftLetterKeys", _("Shift + Letter Keys"),
                        ShiftLetterKeys::DirectlyOutputUppercase};

    // Shift + Enter keys.
    fcitx::Option<bool> shiftEnterEnabled{
        this, "ShitEnterEnabled",
        _("Shift + Enter Key triggers associated phrases"), true};

    // Repeated punctuation to select next candidate.
    fcitx::Option<bool> repeatedPunctuationToSelectCandidateEnabled{
        this, "RepeatedPunctuationToSelectCandidateEnabled",
        _("Repeated punctuation to select next candidate"), false};

    // Ctrl + enter keys.
    fcitx::OptionWithAnnotation<KeyHandlerCtrlEnter,
                                KeyHandlerCtrlEnterI18NAnnotation>
        ctrlEnterKeys{this, "KeyHandlerCtrlEnter", _("Control + Enter Key"),
                      KeyHandlerCtrlEnter::Disabled};

    // Whether to show "Turn On/Off Bopomofo Font Annotation Support" in the
    // menu.
    fcitx::Option<bool> showBopomofoFontAnnotationSupportInMenu{
        this, "ShowBopomofoFontAnnotationSupportInMenu",
        _("Show the Bopomofo Font Annotation Support toggle in menu"), false};

    // The app to open custom phrase text files.
    fcitx::Option<std::string> openUserPhraseFilesWith{
        this, "OpenUserPhraseFilesWith", _("Open User Phrase Files With"),
        kDefaultOpenFileWith};

    // The path of the hook-script to add a phrase.
    fcitx::Option<std::string> addScriptHookPath{this, "AddScriptHookPath",
                                                 _("Add Phrase Hook Path"),
                                                 kDefaultAddPhraseHookPath};

    // If a script should be triggered when a new phrase is added.
    fcitx::Option<bool> addScriptHookEnabled{
        this, "AddScriptHookEnabled",
        _("Run the hook script after adding a phrase"), false};

    // If half-width punctuation is enabled or not.
    fcitx::HiddenOption<bool> halfWidthPunctuationEnable{
        this, "HalfWidthPunctuationEnable", _("Enable Half Width Punctuation"),
        false};

    // If associated phrase is enabled or not.
    fcitx::HiddenOption<bool> associatedPhrasesEnabled{
        this, "AssociatedPhrasesEnabled", _("Enable Associated Phrases"),
        false};

    // Whether Bopomofo Font Annotation Support is enabled.
    fcitx::HiddenOption<bool> bopomofoFontAnnotationSupportEnabled{
        this, "BopomofoFontAnnotationSupportEnabled",
        _("Enable Bopomofo Font Annotation Support"), false};

    // If the LLM chooses the characters in the composing buffer while the
    // user is typing.
    fcitx::Option<bool> llmConversionEnabled{
        this, "LlmConversionEnabled",
        _("AI: correct the composing buffer while typing"), true};

    // How long the user has to pause typing before the LLM is asked.
    fcitx::Option<int, fcitx::IntConstrain> llmConversionDelay{
        this, "LlmConversionDelay",
        _("AI: pause before correcting while typing (ms)"), 300,
        fcitx::IntConstrain(100, 5000)};

    // If and when the LLM proofreads the committed text.
    fcitx::OptionWithAnnotation<LlmProofreadingMode,
                                LlmProofreadingModeI18NAnnotation>
        llmProofreadingMode{this, "LlmProofreadingMode",
                            _("AI: proofread committed text"),
                            LlmProofreadingMode::Automatic};

    // The key that applies the suggested correction of the committed text,
    // or asks for one if there is none.
    fcitx::KeyListOption llmProofreadingKey{
        this,
        "LlmProofreadingKey",
        _("AI: key to proofread and apply the correction"),
        {fcitx::Key("Control+bracketright")},
        fcitx::KeyListConstrain()};

    // If a correction may be applied by sending Backspace keys, when the
    // application doesn't report the text around its cursor. Off by default,
    // because nothing can then confirm what is being deleted.
    fcitx::Option<bool> llmProofreadingBackspace{
        this, "LlmProofreadingBackspace",
        _("AI: apply corrections with Backspace in applications that don't "
          "report their text, such as terminals"),
        false};

    // How much of the text in the text field is given to the LLM as context.
    // The text is what the application reports around the cursor, which is
    // often the current paragraph and may be nothing at all.
    fcitx::Option<int, fcitx::IntConstrain> llmContextLength{
        this, "LlmContextLength",
        _("AI: characters of the text field to send as context (0 to send "
          "only what was just typed)"),
        1000, fcitx::IntConstrain(0, 8000)};

    // The command line tool that runs the LLM.
    fcitx::OptionWithAnnotation<LlmBackend, LlmBackendI18NAnnotation>
        llmBackend{this, "LlmBackend", _("AI: backend"), LlmBackend::Claude};

    // The model. If empty, the default of the backend is used.
    fcitx::Option<std::string> llmModel{
        this, "LlmModel", _("AI: model (empty for the default)"), ""};

    // The path of the claude or codex executable. If empty, it's looked up.
    fcitx::Option<std::string> llmExecutable{
        this, "LlmExecutable",
        _("AI: path of the claude or codex command (empty to detect)"), ""};

    // The command of the custom backend.
    fcitx::Option<std::string> llmCustomCommand{
        this, "LlmCustomCommand",
        _("AI: custom command (prompt on stdin, answer on stdout)"), ""};

    // Helps to open the user data directory.
    //
    // We have menu items in FCITX's input method to let the users to edit
    // the user phrases, however, the input menu is not visible on some
    // desktop environments, so we provide another button in the preference
    // dialog to open the user data directory.
    fcitx::ExternalOption userDataDir{
        this, "UserDataDir", _("User Data"),
        fcitx::stringutils::concat(
            "xdg-open \"",
            fcitx::stringutils::replaceAll(
                fcitx::stringutils::joinPath(
                    McBopomofo::fcitx5_compat::userDirectory(), "mcbopomofo"),
                "\"", "\"\"\""),
            "\"")};

    fcitx::ExternalOption userManual{
        this, "UserManual", _("User Manual"),
        "xdg-open "
        "\"https://github.com/openvanilla/fcitx5-mcbopomofo/wiki/使用手冊\""};

    fcitx::ExternalOption webTools{
        this, "WebTools", _("Web Tools"),
        fcitx::stringutils::concat(
            "xdg-open "
            "\"https://openvanilla.github.io/McBopomofoWeb/\"")};);

class McBopomofoEngine : public fcitx::InputMethodEngine {
 public:
  explicit McBopomofoEngine(fcitx::Instance* instance);
  fcitx::Instance* instance() { return instance_; }

  void activate(const fcitx::InputMethodEntry& entry,
                fcitx::InputContextEvent& event) override;
  void reset(const fcitx::InputMethodEntry& entry,
             fcitx::InputContextEvent& event) override;
  void keyEvent(const fcitx::InputMethodEntry& entry,
                fcitx::KeyEvent& keyEvent) override;

  const fcitx::Configuration* getConfig() const override;
  void setConfig(const fcitx::RawConfig& config) override;
  void reloadConfig() override;

 private:
  FCITX_ADDON_DEPENDENCY_LOADER(chttrans, instance_->addonManager());
  FCITX_ADDON_DEPENDENCY_LOADER(notifications, instance_->addonManager());
  fcitx::Instance* instance_;

  bool handleCandidateKeyEvent(
      fcitx::InputContext* context, fcitx::Key key, fcitx::Key origKey,
      fcitx::CommonCandidateList* candidateList,
      const McBopomofo::KeyHandler::StateCallback& stateCallback,
      const McBopomofo::KeyHandler::ErrorCallback& errorCallback);

  // Handles state transitions.
  void enterNewState(fcitx::InputContext* context,
                     std::unique_ptr<InputState> newState);

  // Handles a single state or a StateSequence. If the incoming state is a
  // StateSequence, each state in the sequence is processed via enterNewState
  // in order.
  void handleStateOrSequence(fcitx::InputContext* context,
                             std::unique_ptr<InputState> newState);

  // Methods below enterNewState raw pointers as they don't affect ownership.
  void handleEmptyState(fcitx::InputContext* context, InputState* prev,
                        InputStates::Empty* current);
  void handleEmptyIgnoringPreviousState(
      fcitx::InputContext* context, InputState* prev,
      InputStates::EmptyIgnoringPrevious* current);
  void handleCommittingState(fcitx::InputContext* context, InputState* prev,
                             InputStates::Committing* current);
  void handleInputtingState(fcitx::InputContext* context, InputState* prev,
                            InputStates::Inputting* current);
  void handleCandidatesState(fcitx::InputContext* context, InputState* prev,
                             InputState* current);
  void handleMarkingState(fcitx::InputContext* context, InputState* prev,
                          InputStates::Marking* current);
  void handleStateWithCustomInput(fcitx::InputContext* context,
                                  std::string composingBuffer);

  // Helpers.

  // Updates the preedit with a not-empty state's composing buffer and
  // cursor index.
  void updatePreedit(fcitx::InputContext* context,
                     InputStates::NotEmpty* state);

  void showAndClearUserFileIssues();

  fcitx::CandidateLayoutHint getCandidateLayoutHint() const;

#pragma region LLM

  // Whether the context has text that must never be sent to an LLM.
  static bool isSensitive(fcitx::InputContext* context);
  LlmClientConfig llmClientConfig(std::string systemPrompt) const;
  void updateLlmConfig();
  static void restartTimer(fcitx::EventSourceTime* timer, uint64_t usec);
  // Whether to ask the LLM at all. It's left alone for a while after it has
  // failed several times in a row, for example because the command line tool
  // is not installed or not logged in.
  bool llmAvailable() const;
  void noteLlmResult(bool ok);

  // Conversion: the LLM chooses the characters in the composing buffer.

  // Asks for a conversion once the user pauses typing.
  void scheduleLlmConversion(fcitx::InputContext* context);
  void requestLlmConversion();
  // Forgets the composing buffer that a conversion was asked for.
  void cancelLlmConversion();
  // The text around the composing buffer that the LLM is given as context.
  struct LlmContext {
    std::string before;
    std::string after;
  };
  LlmContext llmContextAround(fcitx::InputContext* context) const;
  void handleLlmConversionResult(const LlmConversionRequest& request,
                                 const LlmContext& around, bool ok,
                                 const std::string& text);
  // The text right before the composing buffer, as context for the LLM.

  // Proofreading: the LLM corrects the text that has been committed.

  // Keeps track of the text that the context has received.
  // mayProofread is false for text that the input method didn't produce.
  void noteCommittedText(fcitx::InputContext* context, const std::string& text,
                         bool mayProofread = true);
  // Follows a key that the application handles on its own.
  void notePassedThroughKey(fcitx::InputContext* context,
                            const fcitx::Key& key);
  // Forgets the committed text, when we no longer know what is before the
  // cursor of the application.
  void invalidateProofreading();
  void dropProofreadingResults();
  bool handleProofreadingKey(fcitx::InputContext* context);
  bool startProofreading(fcitx::InputContext* context);
  void handleProofreadingResult(const std::string& target, bool ok,
                                const std::string& text);
  void applyProofreading(fcitx::InputContext* context);
  // Whether the state allows the committed text to be edited: not while a
  // candidate panel or the like is open.
  bool canApplyProofreading() const;
  // Shows a line of text above the composing buffer for a while.
  void showNotice(fcitx::InputContext* context, const std::string& text,
                  uint64_t usec);
  void clearNotice();
  void updateNoticeInPanel(fcitx::InputContext* context);

  std::unique_ptr<LlmClient> conversionClient_;
  std::unique_ptr<LlmClient> proofreadingClient_;
  std::unique_ptr<fcitx::EventSourceTime> conversionTimer_;
  std::unique_ptr<fcitx::EventSourceTime> proofreadingTimer_;
  std::unique_ptr<fcitx::EventSourceTime> noticeTimer_;

  fcitx::TrackableObjectReference<fcitx::InputContext> conversionContext_;
  // The last conversion prompt, so that the same question is not asked twice.
  std::string lastConversionPrompt_;

  // The context that the committed text below went into.
  fcitx::TrackableObjectReference<fcitx::InputContext> proofreadingContext_;
  // The text right before the cursor of the application, as far as we can
  // tell from what has been committed.
  std::string recentText_;

  struct Proofreading {
    // The end of recentText_ that was sent for proofreading.
    std::string target;
    // What has been added to recentText_ after target since then.
    std::string after;
    std::string corrected;
  };
  // The proofreading that is waiting for the answer of the LLM.
  std::optional<Proofreading> proofreadingRequest_;
  // The proofreading that has a correction for the user to apply.
  std::optional<Proofreading> proofreadingSuggestion_;
  // The user has asked for the correction, so apply it when it arrives.
  bool applyProofreadingWhenReady_ = false;
  // The last text that was proofread, so that it's not sent twice.
  std::string lastProofreadTarget_;

  std::string notice_;

  int llmConsecutiveFailures_ = 0;
  uint64_t llmRetryTime_ = 0;
  bool llmFailureNotified_ = false;

#pragma endregion LLM

  std::shared_ptr<LanguageModelLoader> languageModelLoader_;
  std::vector<McBopomofoLM::UserFileIssue> userFileIssues_;
  std::shared_ptr<KeyHandler> keyHandler_;
  std::unique_ptr<InputState> state_;
  McBopomofoConfig config_;
  fcitx::KeyList selectionKeys_;
  fcitx::KeyList numpadSelectionKeys_;

  std::unique_ptr<fcitx::SimpleAction> halfWidthPunctuationAction_;
  std::unique_ptr<fcitx::SimpleAction> associatedPhrasesAction_;
  std::unique_ptr<fcitx::SimpleAction> bopomofoFontAnnotationSupportAction_;
  std::unique_ptr<fcitx::SimpleAction> editUserPhrasesAction_;
  std::unique_ptr<fcitx::SimpleAction> excludedPhrasesAction_;
};

class McBopomofoEngineFactory : public fcitx::AddonFactory {
  fcitx::AddonInstance* create(fcitx::AddonManager* manager) override {
    FCITX_UNUSED(manager);
    return new McBopomofoEngine(manager->instance());
  }
};

}  // namespace McBopomofo

#endif  // SRC_MCBOPOMOFO_H_
