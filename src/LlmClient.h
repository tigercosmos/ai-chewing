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

#ifndef SRC_LLMCLIENT_H_
#define SRC_LLMCLIENT_H_

#include <fcitx-utils/event.h>
#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace McBopomofo {

enum class LlmBackend {
  // Claude Code, kept running as one "claude -p" process that takes a stream
  // of requests, so that only the first request pays for the start-up.
  Claude,
  // OpenAI Codex CLI: one "codex exec" process for each request.
  Codex,
  // A shell command that reads the prompt from the standard input and writes
  // the answer to the standard output: one process for each request.
  Custom,
};

struct LlmClientConfig {
  LlmBackend backend = LlmBackend::Claude;
  // The model to use. If empty, the default of the backend is used.
  std::string model;
  // The executable of the backend. If empty, it's searched for in PATH and
  // in the places where the command line tools are usually installed.
  std::string executable;
  // The shell command of the Custom backend.
  std::string customCommand;
  // The instructions that every request shares.
  std::string systemPrompt;

  bool operator==(const LlmClientConfig& o) const {
    return backend == o.backend && model == o.model &&
           executable == o.executable && customCommand == o.customCommand &&
           systemPrompt == o.systemPrompt;
  }
};

// Asks an LLM command line tool for answers without blocking the event loop.
//
// Only one request runs at a time. A request made while another one is
// running waits in a queue that holds a single request: a newer request
// replaces the waiting one, whose callback is then never invoked. This suits
// an input method, which is only interested in the answer for the latest
// state of what the user is typing.
class LlmClient {
 public:
  // Invoked on the event loop. If ok is false, there is no usable answer.
  using Callback = std::function<void(bool ok, const std::string& text)>;

  LlmClient(fcitx::EventLoop* eventLoop, LlmClientConfig config);
  ~LlmClient();

  LlmClient(const LlmClient&) = delete;
  LlmClient& operator=(const LlmClient&) = delete;

  // Updates the configuration. A running backend is stopped if the
  // configuration differs, and any request is dropped.
  void setConfig(LlmClientConfig config);

  void request(std::string prompt, Callback callback);

  // Drops the waiting request, and ignores the answer of the running one.
  void cancel();

  // Whether a request is running or waiting.
  [[nodiscard]] bool busy() const;

  // Starts the backend ahead of the first request, if the backend is one that
  // keeps running.
  void prewarm();

  // Stops the backend and drops any request.
  void shutdown();

  // Finds the executable with the given name. Returns an empty string if it's
  // not found. Exposed for testing.
  static std::string FindExecutable(const std::string& name);

 private:
  struct Request {
    std::string prompt;
    Callback callback;
  };

  struct Process {
    pid_t pid = -1;
    int stdinFd = -1;
    int stdoutFd = -1;
    std::unique_ptr<fcitx::EventSourceIO> io;
    std::string output;
    // The number of requests the process has answered.
    int turns = 0;
  };

  [[nodiscard]] bool isPersistent() const {
    return config_.backend == LlmBackend::Claude;
  }

  void pump();
  bool startProcess();
  void stopProcess();
  bool writeToProcess(const std::string& data);
  void onReadable();
  void handlePersistentOutput();
  void finish(bool ok, const std::string& text);
  void armTimeout();
  void armIdleTimer();
  void retire(std::unique_ptr<fcitx::EventSource> source);
  void collectGarbage();
  void scheduleReap();

  fcitx::EventLoop* eventLoop_;
  LlmClientConfig config_;
  Process process_;
  std::optional<Request> running_;
  std::optional<Request> waiting_;
  std::unique_ptr<fcitx::EventSourceTime> timeout_;
  std::unique_ptr<fcitx::EventSourceTime> idleTimer_;
  // Reaps the stopped backends, and kills those that don't exit.
  std::unique_ptr<fcitx::EventSourceTime> reapTimer_;

  // Event sources can't be destroyed safely inside their own callbacks, and
  // children must be reaped after they exit: both are parked here and taken
  // care of at the beginning of a later callback.
  std::vector<std::unique_ptr<fcitx::EventSource>> retiredSources_;
  std::vector<pid_t> retiredChildren_;
  bool destructing_ = false;
};

}  // namespace McBopomofo

#endif  // SRC_LLMCLIENT_H_
