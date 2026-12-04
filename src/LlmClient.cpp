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

#include "LlmClient.h"

#include <fcntl.h>
#include <glob.h>
#include <json-c/json.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <utility>

#include "Log.h"

extern char** environ;  // NOLINT(readability-redundant-declaration)

namespace McBopomofo {

namespace {

constexpr char kDefaultClaudeModel[] = "sonnet";

// A request that takes longer than this is given up.
constexpr uint64_t kRequestTimeoutUsec = 30ULL * 1000 * 1000;
// A backend that has not been used for this long is stopped.
constexpr uint64_t kIdleTimeoutUsec = 10ULL * 60 * 1000 * 1000;
// A process that keeps running also keeps the earlier requests as its
// conversation, so it's replaced with a new one from time to time.
constexpr int kMaxTurnsPerProcess = 24;
constexpr size_t kReadBufferSize = 4096;
// How much is read in one go, so that a backend that floods its output can't
// keep the event loop from anything else.
constexpr size_t kMaxReadPerCallback = 64 * 1024;
// An answer is a line of text. A backend with this much unread output is
// broken.
constexpr size_t kMaxPendingOutput = 1024 * 1024;
// How long a stopped backend gets to exit before it's killed.
constexpr uint64_t kReapDelayUsec = 2ULL * 1000 * 1000;
constexpr int kMaxFdToClose = 1024;

bool IsExecutableFile(const std::string& path) {
  struct stat st{};
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
         access(path.c_str(), X_OK) == 0;
}

std::string HomeDirectory() {
  const char* home = getenv("HOME");
  return home != nullptr ? home : "";
}

// The directory that the backend runs in. It's a directory of our own so
// that the tools find no project files to load.
std::string WorkingDirectory() {
  std::string base;
  const char* cache = getenv("XDG_CACHE_HOME");
  if (cache != nullptr && cache[0] == '/') {
    base = cache;
  } else if (!HomeDirectory().empty()) {
    base = HomeDirectory() + "/.cache";
  } else {
    return "/";
  }
  std::string dir = base + "/mcbopomofo-llm";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return ec ? "/" : dir;
}

void SetNonBlocking(int fd) {
  int flags = fcntl(fd, F_GETFL);
  if (flags != -1) {
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
}

std::string DirectoryOf(const std::string& path) {
  size_t pos = path.rfind('/');
  return pos == std::string::npos ? "" : path.substr(0, pos);
}

std::string UserMessageJsonLine(const std::string& prompt) {
  json_object* message = json_object_new_object();
  json_object_object_add(message, "role", json_object_new_string("user"));
  json_object_object_add(message, "content",
                         json_object_new_string_len(
                             prompt.data(), static_cast<int>(prompt.length())));
  json_object* root = json_object_new_object();
  json_object_object_add(root, "type", json_object_new_string("user"));
  json_object_object_add(root, "message", message);
  std::string line =
      json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
  json_object_put(root);
  line += "\n";
  return line;
}

struct StreamResult {
  bool isResult = false;
  bool ok = false;
  std::string text;
};

// Parses a line that "claude --output-format stream-json" prints. Only the
// line that carries the final result of a turn is of interest.
StreamResult ParseStreamLine(const std::string& line) {
  StreamResult result;
  json_object* root = json_tokener_parse(line.c_str());
  if (root == nullptr) {
    return result;
  }
  json_object* type = nullptr;
  if (json_object_is_type(root, json_type_object) &&
      json_object_object_get_ex(root, "type", &type) &&
      json_object_is_type(type, json_type_string) &&
      strcmp(json_object_get_string(type), "result") == 0) {
    result.isResult = true;
    json_object* isError = nullptr;
    bool error = json_object_object_get_ex(root, "is_error", &isError) &&
                 json_object_get_boolean(isError);
    json_object* text = nullptr;
    if (json_object_object_get_ex(root, "result", &text) &&
        json_object_is_type(text, json_type_string)) {
      result.text = json_object_get_string(text);
    }
    result.ok = !error && !result.text.empty();
  }
  json_object_put(root);
  return result;
}

}  // namespace

std::string LlmClient::FindExecutable(const std::string& name) {
  if (name.empty()) {
    return "";
  }
  if (name.find('/') != std::string::npos) {
    return IsExecutableFile(name) ? name : "";
  }

  std::vector<std::string> dirs;
  const char* path = getenv("PATH");
  std::string pathStr = path != nullptr ? path : "";
  size_t begin = 0;
  while (begin <= pathStr.length()) {
    size_t end = pathStr.find(':', begin);
    if (end == std::string::npos) {
      end = pathStr.length();
    }
    if (end > begin) {
      dirs.push_back(pathStr.substr(begin, end - begin));
    }
    begin = end + 1;
  }

  // An input method is usually started by the desktop session, whose PATH
  // doesn't have what the user's shell profile adds.
  std::string home = HomeDirectory();
  if (!home.empty()) {
    for (const char* dir :
         {"/.local/bin", "/.claude/local", "/bin", "/.npm-global/bin",
          "/.bun/bin", "/.volta/bin", "/.cargo/bin"}) {
      dirs.push_back(home + dir);
    }
    glob_t globbed{};
    std::string pattern = home + "/.nvm/versions/node/*/bin";
    if (glob(pattern.c_str(), 0, nullptr, &globbed) == 0) {
      // Prefer the newest version, which sorts last.
      for (size_t i = globbed.gl_pathc; i > 0; --i) {
        dirs.emplace_back(globbed.gl_pathv[i - 1]);
      }
    }
    globfree(&globbed);
  }
  dirs.emplace_back("/usr/local/bin");
  dirs.emplace_back("/opt/homebrew/bin");

  for (const std::string& dir : dirs) {
    std::string candidate = dir + "/" + name;
    if (IsExecutableFile(candidate)) {
      return candidate;
    }
  }
  return "";
}

LlmClient::LlmClient(fcitx::EventLoop* eventLoop, LlmClientConfig config)
    : eventLoop_(eventLoop), config_(std::move(config)) {}

LlmClient::~LlmClient() {
  destructing_ = true;
  shutdown();
  reapTimer_.reset();
  retiredSources_.clear();
  for (pid_t pid : retiredChildren_) {
    kill(-pid, SIGKILL);
    waitpid(pid, nullptr, 0);
  }
}

void LlmClient::setConfig(LlmClientConfig config) {
  if (config == config_) {
    return;
  }
  shutdown();
  config_ = std::move(config);
}

void LlmClient::request(std::string prompt, Callback callback) {
  waiting_ = Request{std::move(prompt), std::move(callback)};
  pump();
}

void LlmClient::cancel() {
  waiting_.reset();
  if (running_.has_value()) {
    running_->callback = nullptr;
  }
}

bool LlmClient::busy() const {
  return running_.has_value() || waiting_.has_value();
}

void LlmClient::prewarm() {
  if (isPersistent() && process_.pid == -1) {
    startProcess();
    armIdleTimer();
  }
}

void LlmClient::shutdown() {
  waiting_.reset();
  running_.reset();
  retire(std::move(timeout_));
  retire(std::move(idleTimer_));
  stopProcess();
}

void LlmClient::pump() {
  if (running_.has_value() || !waiting_.has_value()) {
    return;
  }
  running_ = std::move(waiting_);
  waiting_.reset();

  bool started = true;
  if (isPersistent()) {
    std::string line = UserMessageJsonLine(running_->prompt);
    bool hadProcess = process_.pid != -1;
    started = (hadProcess || startProcess()) && writeToProcess(line);
    if (!started && hadProcess) {
      // The process has gone since its last answer: start another one.
      stopProcess();
      started = startProcess() && writeToProcess(line);
    }
  } else {
    // Any process of an earlier request is abandoned by now.
    stopProcess();
    started = startProcess();
    std::string input = config_.systemPrompt.empty()
                            ? running_->prompt
                            : config_.systemPrompt + "\n\n" + running_->prompt;
    started = started && writeToProcess(input);
    if (started) {
      // Let the process see the end of its input.
      ::shutdown(process_.stdinFd, SHUT_WR);
    }
  }

  if (!started) {
    stopProcess();
    finish(false, "");
    return;
  }
  armTimeout();
}

bool LlmClient::startProcess() {
  std::string executable;
  std::vector<std::string> args;
  switch (config_.backend) {
    case LlmBackend::Claude:
      executable = FindExecutable(
          config_.executable.empty() ? "claude" : config_.executable);
      // No tools, no MCP servers, no settings, no skills and nothing saved:
      // all we need is text in and text out, as fast as possible.
      args = {executable,
              "-p",
              "--model",
              config_.model.empty() ? kDefaultClaudeModel : config_.model,
              "--tools",
              "",
              "--strict-mcp-config",
              "--setting-sources",
              "",
              "--disable-slash-commands",
              "--no-session-persistence",
              "--system-prompt",
              config_.systemPrompt,
              "--input-format",
              "stream-json",
              "--output-format",
              "stream-json",
              "--verbose"};
      break;
    case LlmBackend::Codex:
      executable = FindExecutable(
          config_.executable.empty() ? "codex" : config_.executable);
      args = {executable,
              "exec",
              "--skip-git-repo-check",
              "--ephemeral",
              "--ignore-rules",
              "--sandbox",
              "read-only",
              "--color",
              "never",
              "-c",
              "model_reasoning_effort=\"low\""};
      if (!config_.model.empty()) {
        args.emplace_back("--model");
        args.push_back(config_.model);
      }
      args.emplace_back("-");
      break;
    case LlmBackend::Custom:
      if (!config_.customCommand.empty()) {
        executable = "/bin/sh";
        args = {executable, "-c", config_.customCommand};
      }
      break;
  }

  if (executable.empty()) {
    FCITX_MCBOPOMOFO_WARN() << "LLM backend executable not found";
    return false;
  }

  // Everything the child needs is prepared before fork(), since only
  // async-signal-safe functions may be called between fork() and exec().
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (std::string& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);

  // Tools installed with a version manager need their own directory in PATH,
  // for example to find the "node" that runs them.
  std::vector<std::string> env;
  std::string pathEntry = "PATH=" + DirectoryOf(executable);
  bool hasPath = false;
  for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
    if (strncmp(*e, "PATH=", 5) == 0 && config_.backend != LlmBackend::Custom) {
      env.push_back(pathEntry + ":" + (*e + 5));
      hasPath = true;
    } else {
      env.emplace_back(*e);
    }
  }
  if (!hasPath && config_.backend != LlmBackend::Custom) {
    env.push_back(pathEntry + ":/usr/local/bin:/usr/bin:/bin");
  }
  std::vector<char*> envp;
  envp.reserve(env.size() + 1);
  for (std::string& e : env) {
    envp.push_back(e.data());
  }
  envp.push_back(nullptr);

  std::string cwd = WorkingDirectory();

  // The standard input is a socket and not a pipe, so that writing to a
  // process that has gone can't raise SIGPIPE in the input method.
  int inFds[2];
  int outFds[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, inFds) != 0) {
    return false;
  }
  if (pipe2(outFds, O_CLOEXEC) != 0) {
    close(inFds[0]);
    close(inFds[1]);
    return false;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(inFds[0]);
    close(inFds[1]);
    close(outFds[0]);
    close(outFds[1]);
    return false;
  }

  if (pid == 0) {
    // In its own process group, so that it can be killed with its children.
    setpgid(0, 0);
    dup2(inFds[1], STDIN_FILENO);
    dup2(outFds[1], STDOUT_FILENO);
    int devNull = open("/dev/null", O_WRONLY);
    if (devNull >= 0) {
      dup2(devNull, STDERR_FILENO);
    }
    for (int fd = STDERR_FILENO + 1; fd < kMaxFdToClose; ++fd) {
      close(fd);
    }
    if (chdir(cwd.c_str()) != 0) {
      _exit(126);
    }
    execve(executable.c_str(), argv.data(), envp.data());
    _exit(127);
  }

  setpgid(pid, pid);
  close(inFds[1]);
  close(outFds[1]);
  SetNonBlocking(inFds[0]);
  SetNonBlocking(outFds[0]);

  process_ = Process{};
  process_.pid = pid;
  process_.stdinFd = inFds[0];
  process_.stdoutFd = outFds[0];
  process_.io = eventLoop_->addIOEvent(
      process_.stdoutFd, fcitx::IOEventFlag::In,
      [this](fcitx::EventSourceIO*, int, fcitx::IOEventFlags) {
        collectGarbage();
        onReadable();
        return true;
      });
  FCITX_MCBOPOMOFO_INFO() << "LLM backend started: " << executable;
  return true;
}

void LlmClient::stopProcess() {
  if (process_.pid == -1) {
    return;
  }
  retire(std::move(process_.io));
  if (process_.stdinFd >= 0) {
    close(process_.stdinFd);
  }
  if (process_.stdoutFd >= 0) {
    close(process_.stdoutFd);
  }
  kill(-process_.pid, SIGTERM);
  retiredChildren_.push_back(process_.pid);
  process_ = Process{};
  scheduleReap();
}

void LlmClient::scheduleReap() {
  // The destructor reaps by itself, and by then the event loop may have
  // finished and no longer takes timers.
  if (destructing_) {
    return;
  }
  if (reapTimer_ != nullptr) {
    reapTimer_->setNextInterval(kReapDelayUsec);
    reapTimer_->setOneShot();
    return;
  }
  reapTimer_ = eventLoop_->addTimeEvent(
      CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kReapDelayUsec, 0,
      [this](fcitx::EventSourceTime* timer, uint64_t) {
        collectGarbage();
        // Whatever is left has ignored SIGTERM.
        for (pid_t pid : retiredChildren_) {
          kill(-pid, SIGKILL);
        }
        if (!retiredChildren_.empty()) {
          timer->setNextInterval(kReapDelayUsec);
          timer->setOneShot();
        }
        return true;
      });
}

bool LlmClient::writeToProcess(const std::string& data) {
  if (process_.stdinFd < 0) {
    return false;
  }
  size_t written = 0;
  while (written < data.length()) {
    ssize_t n = send(process_.stdinFd, data.data() + written,
                     data.length() - written, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      // The socket buffer holds far more than a prompt, so a full buffer
      // means that the process is not reading: treat it as broken.
      return false;
    }
    written += static_cast<size_t>(n);
  }
  return true;
}

void LlmClient::onReadable() {
  if (process_.stdoutFd < 0) {
    return;
  }

  bool eof = false;
  size_t readNow = 0;
  char buffer[kReadBufferSize];
  // The event is level-triggered: what is left is read in the next callback.
  while (readNow < kMaxReadPerCallback) {
    ssize_t n = read(process_.stdoutFd, buffer, sizeof(buffer));
    if (n > 0) {
      process_.output.append(buffer, static_cast<size_t>(n));
      readNow += static_cast<size_t>(n);
      continue;
    }
    if (n == 0) {
      eof = true;
    } else if (errno == EINTR) {
      continue;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
      eof = true;
    }
    break;
  }

  if (process_.output.length() > kMaxPendingOutput) {
    FCITX_MCBOPOMOFO_WARN() << "LLM backend writes too much output";
    stopProcess();
    if (running_.has_value()) {
      finish(false, "");
    }
    return;
  }

  if (isPersistent()) {
    if (!eof) {
      handlePersistentOutput();
      return;
    }
    // The process is gone. Stop it before looking at its last words, so
    // that a callback that makes a request gets a new process, and so that
    // the new process is not mistaken for the one that has ended.
    FCITX_MCBOPOMOFO_WARN() << "LLM backend exited unexpectedly";
    std::string rest = std::move(process_.output);
    stopProcess();
    if (!running_.has_value()) {
      return;
    }
    StreamResult result;
    size_t begin = 0;
    while (!result.isResult) {
      size_t newline = rest.find('\n', begin);
      if (newline == std::string::npos) {
        break;
      }
      result = ParseStreamLine(rest.substr(begin, newline - begin));
      begin = newline + 1;
    }
    finish(result.isResult && result.ok, result.text);
    return;
  }

  if (eof) {
    std::string output = std::move(process_.output);
    stopProcess();
    if (running_.has_value()) {
      finish(!output.empty(), output);
    }
  }
}

void LlmClient::handlePersistentOutput() {
  while (true) {
    size_t newline = process_.output.find('\n');
    if (newline == std::string::npos) {
      return;
    }
    std::string line = process_.output.substr(0, newline);
    process_.output.erase(0, newline + 1);

    StreamResult result = ParseStreamLine(line);
    if (!result.isResult) {
      continue;
    }
    ++process_.turns;
    if (running_.has_value()) {
      // finish() may start the next request, which is why it must be the
      // last thing done with the line.
      bool recycle = process_.turns >= kMaxTurnsPerProcess;
      if (recycle) {
        stopProcess();
      }
      finish(result.ok, result.text);
      if (recycle) {
        prewarm();
        return;
      }
    }
  }
}

void LlmClient::finish(bool ok, const std::string& text) {
  Callback callback;
  if (running_.has_value()) {
    callback = std::move(running_->callback);
  }
  running_.reset();
  retire(std::move(timeout_));
  armIdleTimer();

  if (callback) {
    callback(ok, text);
  }
  pump();
}

void LlmClient::armTimeout() {
  retire(std::move(timeout_));
  timeout_ = eventLoop_->addTimeEvent(
      CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kRequestTimeoutUsec, 0,
      [this](fcitx::EventSourceTime*, uint64_t) {
        collectGarbage();
        if (running_.has_value()) {
          FCITX_MCBOPOMOFO_WARN() << "LLM request timed out";
          stopProcess();
          finish(false, "");
        }
        return true;
      });
}

void LlmClient::armIdleTimer() {
  retire(std::move(idleTimer_));
  idleTimer_ = eventLoop_->addTimeEvent(
      CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kIdleTimeoutUsec, 0,
      [this](fcitx::EventSourceTime*, uint64_t) {
        collectGarbage();
        if (!busy()) {
          stopProcess();
        }
        return true;
      });
}

void LlmClient::retire(std::unique_ptr<fcitx::EventSource> source) {
  if (source != nullptr) {
    source->setEnabled(false);
    retiredSources_.push_back(std::move(source));
  }
}

void LlmClient::collectGarbage() {
  // Everything here was retired in an earlier callback, so none of it is the
  // event source that is being dispatched now.
  retiredSources_.clear();
  retiredChildren_.erase(
      std::remove_if(retiredChildren_.begin(), retiredChildren_.end(),
                     [](pid_t pid) {
                       pid_t result = waitpid(pid, nullptr, WNOHANG);
                       return result == pid || (result < 0 && errno == ECHILD);
                     }),
      retiredChildren_.end());
}

}  // namespace McBopomofo
