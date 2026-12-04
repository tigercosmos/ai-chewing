// Copyright (c) 2026 and onwards The McBopomofo Authors.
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

// An end-to-end test of the LLM features: a real fcitx5 instance loads the
// input method addon, a test frontend plays the application, and a shell
// command plays the LLM.

#include <fcitx-utils/event.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/testing.h>
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputmethodgroup.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <testfrontend_public.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

// The "LLM": it answers with the last line of the prompt, in which it
// "corrects" 再 to 在 when asked to convert, and 去 to 趣 when asked to
// proofread.
constexpr char kFakeLlmCommand[] =
    "tail -n 1 | sed -e '/^選字：/{s///;s/再/在/;}' "
    "-e '/^文字：/{s///;s/去/趣/;}'";

// Long enough for a timer of the input method and the command above.
constexpr uint64_t kStepUsec = 1500ULL * 1000;

class Scenario {
 public:
  explicit Scenario(fcitx::Instance* instance) : instance_(instance) {}

  void addStep(std::function<void()> step) {
    steps_.push_back(std::move(step));
  }

  // Runs the steps one after another, with a pause in between for what
  // happens asynchronously, and then quits.
  void start() {
    timer_ = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC), 0,
        [this](fcitx::EventSourceTime* timer, uint64_t) {
          if (next_ == steps_.size()) {
            instance_->exit();
            return true;
          }
          FCITX_INFO() << "Step " << next_ + 1;
          steps_[next_++]();
          timer->setNextInterval(kStepUsec);
          timer->setOneShot();
          return true;
        });
  }

 private:
  fcitx::Instance* instance_;
  std::vector<std::function<void()>> steps_;
  size_t next_ = 0;
  std::unique_ptr<fcitx::EventSourceTime> timer_;
};

bool Contains(const std::string& s, const std::string& part) {
  return s.find(part) != std::string::npos;
}

}  // namespace

int main() {
  fcitx::setupTestingEnvironment(TESTING_BINARY_DIR, TESTING_ADDON_DIRS,
                                 {TESTING_DATA_DIR});

  char arg0[] = "McBopomofoEngineTest";
  char arg1[] = "--disable=all";
  char arg2[] = "--enable=testfrontend,mcbopomofo";
  char* argv[] = {arg0, arg1, arg2};
  fcitx::Instance instance(FCITX_ARRAY_SIZE(argv), argv);
  instance.addonManager().registerDefaultLoader(nullptr);

  fcitx::AddonInstance* testfrontend = nullptr;
  fcitx::InputContext* ic = nullptr;
  fcitx::ICUUID uuid;

  auto typeKeys = [&](const std::string& keys) {
    for (char c : keys) {
      testfrontend->call<fcitx::ITestFrontend::keyEvent>(
          uuid, fcitx::Key(static_cast<fcitx::KeySym>(c)), false);
    }
  };
  auto pressKey = [&](const std::string& key) {
    testfrontend->call<fcitx::ITestFrontend::keyEvent>(uuid, fcitx::Key(key),
                                                       false);
  };
  auto expectCommit = [&](const std::string& text) {
    testfrontend->call<fcitx::ITestFrontend::pushCommitExpectation>(text);
  };
  auto preedit = [&]() { return ic->inputPanel().preedit().toString(); };
  auto auxUp = [&]() { return ic->inputPanel().auxUp().toString(); };
  auto auxDown = [&]() { return ic->inputPanel().auxDown().toString(); };

  Scenario scenario(&instance);

  scenario.addStep([&]() {
    auto group = instance.inputMethodManager().currentGroup();
    group.inputMethodList().clear();
    group.inputMethodList().emplace_back("mcbopomofo");
    group.setDefaultInputMethod("mcbopomofo");
    instance.inputMethodManager().setGroup(group);

    auto* mcbopomofo = instance.addonManager().addon("mcbopomofo", true);
    FCITX_ASSERT(mcbopomofo != nullptr);
    fcitx::RawConfig config;
    config.setValueByPath("LlmBackend", "Custom command");
    config.setValueByPath("LlmCustomCommand", kFakeLlmCommand);
    config.setValueByPath("LlmConversionDelay", "100");
    mcbopomofo->setConfig(config);

    testfrontend = instance.addonManager().addon("testfrontend");
    FCITX_ASSERT(testfrontend != nullptr);
    uuid =
        testfrontend->call<fcitx::ITestFrontend::createInputContext>("testapp");
    ic = instance.inputContextManager().findByUUID(uuid);
    FCITX_ASSERT(ic != nullptr);
    ic->focusIn();
    FCITX_ASSERT(instance.inputMethod(ic) == "mcbopomofo");

    // ㄗㄞˋ ㄑㄩˋ ㄧ ㄘˋ
    typeKeys("y94fm4u h4");
    FCITX_ASSERT(preedit() == "再去一次") << preedit();
  });

  scenario.addStep([&]() {
    // The LLM has changed the composing buffer while it's still open, and
    // the change is pointed out.
    FCITX_ASSERT(preedit() == "在去一次") << preedit();
    FCITX_ASSERT(Contains(auxDown(), "再→在")) << auxDown();

    expectCommit("在去一次");
    pressKey("Return");
    FCITX_ASSERT(preedit().empty());
  });

  scenario.addStep([&]() {
    // The committed text has been proofread, and a correction is offered.
    FCITX_ASSERT(Contains(auxUp(), "〔去→趣〕")) << auxUp();

    // The application doesn't report its text, so by default nothing is
    // deleted: no commit is expected here, and an unexpected one fails the
    // test.
    pressKey("Control+bracketright");
    FCITX_ASSERT(Contains(auxUp(), "Backspace")) << auxUp();

    // Allow deleting with Backspace from now on.
    fcitx::RawConfig config;
    config.setValueByPath("LlmProofreadingBackspace", "True");
    instance.addonManager().addon("mcbopomofo")->setConfig(config);

    // Type on: ㄑㄩˋ
    typeKeys("fm4");
    expectCommit("去");
    pressKey("Return");
  });

  scenario.addStep([&]() {
    // What was committed before is proofread together with the new text.
    FCITX_ASSERT(Contains(auxUp(), "在〔去→趣〕一次去")) << auxUp();

    // The correction can be applied while the next sentence is being typed:
    // ㄧ ㄘˋ. The text from the changed character on is deleted with
    // Backspace and typed again, and the composing buffer stays.
    typeKeys("u h4");
    FCITX_ASSERT(preedit() == "一次") << preedit();
    FCITX_ASSERT(Contains(auxUp(), "〔去→趣〕")) << auxUp();
    expectCommit("趣一次去");
    pressKey("Control+bracketright");
    FCITX_ASSERT(Contains(auxUp(), "✓")) << auxUp();
    FCITX_ASSERT(preedit() == "一次") << preedit();

    expectCommit("一次");
    pressKey("Return");
  });

  scenario.addStep([&]() {
    FCITX_ASSERT(Contains(auxUp(), "〔去→趣〕")) << auxUp();

    // A key that the application handles on its own may move the cursor, so
    // the offer is withdrawn, and the key has nothing to apply.
    pressKey("Left");
    FCITX_ASSERT(auxUp().empty()) << auxUp();
    pressKey("Control+bracketright");
  });

  scenario.addStep([&]() {
    testfrontend->call<fcitx::ITestFrontend::destroyInputContext>(uuid);
  });

  fcitx::EventDispatcher dispatcher;
  dispatcher.attach(&instance.eventLoop());
  dispatcher.schedule([&]() { scenario.start(); });
  instance.exec();
  return 0;
}
