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

#include <fcitx-utils/event.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "LlmClient.h"
#include "gtest/gtest.h"

namespace McBopomofo {

class LlmClientTest : public ::testing::Test {
 protected:
  // Runs the event loop until done() is called, or fails after a while.
  void runLoop() {
    auto watchdog = loop_.addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + 10ULL * 1000 * 1000, 0,
        [this](fcitx::EventSourceTime*, uint64_t) {
          ADD_FAILURE() << "timed out waiting for the LLM client";
          loop_.exit();
          return true;
        });
    loop_.exec();
  }

  void done() { loop_.exit(); }

  static LlmClientConfig CustomCommand(const std::string& command) {
    LlmClientConfig config;
    config.backend = LlmBackend::Custom;
    config.customCommand = command;
    return config;
  }

  // Writes a script that speaks the stream-json protocol of "claude -p":
  // one line with a result for every line of input.
  static std::string WriteFakeClaude() {
    char path[] = "/tmp/mcbopomofo-fake-claude-XXXXXX";
    int fd = mkstemp(path);
    EXPECT_GE(fd, 0);
    close(fd);
    std::ofstream script(path);
    script << "#!/bin/sh\n"
              "echo '{\"type\":\"system\",\"subtype\":\"init\"}'\n"
              "n=0\n"
              "while IFS= read -r line; do\n"
              "  n=$((n+1))\n"
              "  case \"$line\" in\n"
              "    *fail*) echo '{\"type\":\"result\",\"is_error\":true,"
              "\"result\":\"boom\"}' ;;\n"
              "    *) echo \"{\\\"type\\\":\\\"assistant\\\"}\"\n"
              "       echo \"{\\\"type\\\":\\\"result\\\","
              "\\\"is_error\\\":false,\\\"result\\\":\\\"answer $n\\\"}\" ;;\n"
              "  esac\n"
              "done\n";
    script.close();
    chmod(path, 0700);
    return path;
  }

  fcitx::EventLoop loop_;
};

TEST_F(LlmClientTest, CustomCommandGetsPromptOnStdin) {
  LlmClientConfig config = CustomCommand("cat");
  config.systemPrompt = "system";
  LlmClient client(&loop_, config);

  bool gotOk = false;
  std::string gotText;
  client.request("hello 你好", [&](bool ok, const std::string& text) {
    gotOk = ok;
    gotText = text;
    done();
  });
  EXPECT_TRUE(client.busy());
  runLoop();

  EXPECT_TRUE(gotOk);
  EXPECT_EQ(gotText, "system\n\nhello 你好");
  EXPECT_FALSE(client.busy());
}

TEST_F(LlmClientTest, CommandWithoutOutputFails) {
  LlmClient client(&loop_, CustomCommand("cat > /dev/null; exit 3"));
  bool called = false;
  bool gotOk = true;
  client.request("hello", [&](bool ok, const std::string&) {
    called = true;
    gotOk = ok;
    done();
  });
  runLoop();
  EXPECT_TRUE(called);
  EXPECT_FALSE(gotOk);
}

TEST_F(LlmClientTest, MissingBackendFailsWithoutBlocking) {
  LlmClientConfig config;
  config.backend = LlmBackend::Codex;
  config.executable = "/nonexistent/codex";
  LlmClient client(&loop_, config);

  bool called = false;
  bool gotOk = true;
  client.request("hello", [&](bool ok, const std::string&) {
    called = true;
    gotOk = ok;
  });
  // No process could be started, so the failure is reported right away.
  EXPECT_TRUE(called);
  EXPECT_FALSE(gotOk);
  EXPECT_FALSE(client.busy());
}

TEST_F(LlmClientTest, NewerRequestReplacesWaitingOne) {
  LlmClient client(&loop_, CustomCommand("sleep 0.2; cat"));
  std::vector<std::string> answers;
  auto record = [&](bool ok, const std::string& text) {
    EXPECT_TRUE(ok);
    answers.push_back(text);
    if (text == "third") {
      done();
    }
  };
  client.request("first", record);
  client.request("second", record);
  client.request("third", record);
  runLoop();

  // "second" was still waiting when "third" came, so it was never run.
  EXPECT_EQ(answers, (std::vector<std::string>{"first", "third"}));
}

TEST_F(LlmClientTest, CancelSuppressesCallbacks) {
  LlmClient client(&loop_, CustomCommand("sleep 0.1; cat"));
  bool cancelledCalled = false;
  client.request("first",
                 [&](bool, const std::string&) { cancelledCalled = true; });
  client.request("second",
                 [&](bool, const std::string&) { cancelledCalled = true; });
  client.cancel();

  std::string gotText;
  client.request("third", [&](bool, const std::string& text) {
    gotText = text;
    done();
  });
  runLoop();
  EXPECT_FALSE(cancelledCalled);
  EXPECT_EQ(gotText, "third");
}

TEST_F(LlmClientTest, RequestCanBeMadeFromCallback) {
  LlmClient client(&loop_, CustomCommand("cat"));
  std::string gotText;
  client.request("first", [&](bool, const std::string&) {
    client.request("second", [&](bool, const std::string& text) {
      gotText = text;
      done();
    });
  });
  runLoop();
  EXPECT_EQ(gotText, "second");
}

TEST_F(LlmClientTest, PersistentBackendAnswersManyRequestsWithOneProcess) {
  std::string script = WriteFakeClaude();
  LlmClientConfig config;
  config.backend = LlmBackend::Claude;
  config.executable = script;
  LlmClient client(&loop_, config);
  client.prewarm();

  std::vector<std::string> answers;
  std::vector<bool> oks;
  int remaining = 30;
  std::function<void(bool, const std::string&)> next =
      [&](bool ok, const std::string& text) {
        oks.push_back(ok);
        answers.push_back(text);
        if (--remaining == 0) {
          done();
          return;
        }
        client.request(remaining == 28 ? "please fail" : "hello \"quoted\"",
                       next);
      };
  client.request("hello", next);
  runLoop();
  unlink(script.c_str());

  ASSERT_EQ(answers.size(), 30U);
  // The same process counts the requests it has seen.
  EXPECT_EQ(answers[0], "answer 1");
  EXPECT_TRUE(oks[0]);
  // An error result is reported as a failure.
  EXPECT_FALSE(oks[2]);
  EXPECT_EQ(answers[3], "answer 4");
  // The process is replaced after a number of requests, and the count
  // starts over.
  EXPECT_EQ(answers[23], "answer 24");
  EXPECT_EQ(answers[24], "answer 1");
  EXPECT_TRUE(oks[29]);
}

TEST_F(LlmClientTest, PersistentBackendRestartsAfterItDies) {
  char path[] = "/tmp/mcbopomofo-fake-claude-XXXXXX";
  int fd = mkstemp(path);
  ASSERT_GE(fd, 0);
  close(fd);
  {
    // Answers one request and exits.
    std::ofstream script(path);
    script << "#!/bin/sh\nIFS= read -r line\n"
              "echo '{\"type\":\"result\",\"result\":\"once\"}'\n";
  }
  chmod(path, 0700);

  LlmClientConfig config;
  config.backend = LlmBackend::Claude;
  config.executable = path;
  LlmClient client(&loop_, config);

  std::vector<std::string> answers;
  client.request("a", [&](bool, const std::string& text) {
    answers.push_back(text);
    // Give the process the time to exit before the next request.
    usleep(100 * 1000);
    client.request("b", [&](bool ok, const std::string& text2) {
      // The process that answered "a" is gone, so a new one answers.
      answers.push_back(ok ? text2 : "failed");
      done();
    });
  });
  runLoop();
  unlink(path);

  EXPECT_EQ(answers, (std::vector<std::string>{"once", "once"}));
}

TEST_F(LlmClientTest, BackendThatFloodsItsOutputIsStopped) {
  LlmClient client(&loop_, CustomCommand("cat > /dev/null; yes"));

  // "yes" never stops by itself: the client has to give up on it, and long
  // before the request times out.
  uint64_t start = fcitx::now(CLOCK_MONOTONIC);
  bool gotOk = true;
  client.request("hello", [&](bool ok, const std::string&) {
    gotOk = ok;
    done();
  });
  runLoop();
  EXPECT_FALSE(gotOk);
  EXPECT_LT(fcitx::now(CLOCK_MONOTONIC) - start, 5ULL * 1000 * 1000);
}

TEST_F(LlmClientTest, FindExecutable) {
  EXPECT_EQ(LlmClient::FindExecutable("/bin/sh"), "/bin/sh");
  EXPECT_EQ(LlmClient::FindExecutable("/nonexistent/sh"), "");
  EXPECT_EQ(LlmClient::FindExecutable(""), "");
  EXPECT_FALSE(LlmClient::FindExecutable("sh").empty());
  EXPECT_EQ(LlmClient::FindExecutable("no-such-command-mcbopomofo"), "");
}

}  // namespace McBopomofo
