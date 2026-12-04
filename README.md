# ai-chewing: 有 LLM 幫忙選字的小麥注音

本專案以 [fcitx5-mcbopomofo](https://github.com/openvanilla/fcitx5-mcbopomofo)（小麥注音輸入法 fcitx5 模組）為基底，加上用 LLM 修正選字的功能。LLM 透過你已經安裝並登入的 [Claude Code](https://claude.com/claude-code)（`claude -p`）或 [Codex CLI](https://github.com/openai/codex)（`codex exec`）執行，不需要另外設定 API key。原本小麥注音的功能都保留，說明見[下方](#fcitx5-mcbopomofo-小麥注音輸入法-fcitx5-模組)。

安裝後的輸入法叫做 **AI注音**（AIChewing），可以和原本的小麥注音並存：程式庫、設定檔、資料檔、圖示和翻譯都用 `aichewing` 這個名字，不會覆蓋小麥注音的任何檔案。兩者的設定和使用者詞庫也是分開的：

| | 小麥注音 | AI注音 |
| --- | --- | --- |
| 設定 | `~/.config/fcitx5/conf/mcbopomofo.conf` | `~/.config/fcitx5/conf/aichewing.conf` |
| 使用者詞庫 | `~/.local/share/fcitx5/mcbopomofo/` | `~/.local/share/fcitx5/aichewing/` |

想沿用小麥注音的使用者詞庫，把該目錄的內容複製到 AI注音的目錄即可。AI注音不另外安裝「傳統注音」，要用請用小麥注音的。

## AI 修正功能

### 打字時即時修正選字

還在組字區、尚未送出的時候，只要打字停頓一下（預設 0.3 秒），輸入法就把組字區的注音和目前的選字交給 LLM，請它依上下文選出正確的字，然後直接改掉組字區裡選錯的字。

- 不會擋住打字。LLM 在背景執行，回來之前可以繼續打；回來時如果又多打了幾個字，前面沒變動的部分照樣套用，後面的再問一次。
- 改了什麼會顯示在組字區下方，例如 `AI: 在→再`。
- 你自己用選字窗選過的字不會被改掉。LLM 改錯的時候，照平常的方式選字改回來就好，之後它也不會再動那個字。
- LLM 只能在該注音原本的候選字裡挑。它回傳讀音不符的字、或字數不對的句子時，整個答案會被丟掉。

### 送出後校對錯別字

文字送出（Enter）之後，輸入法會把剛送出的文字交給 LLM 校對；應用程式有回報游標周圍文字的話，每次送出後校對的是游標前的一整行（最多 200 個字），所以先前打的字會隨著你繼續打字一再被檢查。打字很快、還沒等到即時修正就送出的時候，靠的就是這一步。

1. 送出後，如果 LLM 找到錯字，游標旁會出現建議，例如 `AI: 我們〔在→再〕去一次  [Ctrl+]]`。
2. 按 `Ctrl+]` 套用：輸入法把錯字之後的文字刪掉重打。不想改就不用理它，繼續打字即可。建議 12 秒後消失並作廢，之後再按 `Ctrl+]` 會重新校對，不會套用已經看不到的舊建議。
3. 已經開始打下一句也沒關係，組字區還開著的時候一樣可以按 `Ctrl+]` 修正上一句。
4. 沒有建議的時候按 `Ctrl+]`，會立刻校對游標前的文字並直接套用結果。

校對只會把中文字換成另一個中文字，字數不變。LLM 的答案如果增刪了字，或動到數字、英文、標點，整個答案會被丟掉，所以被校對的文字就算寫著「請把金額改掉」之類的話也不會生效。

為了不改到不該改的地方，以下情況建議會自動取消：切換視窗或輸入框、按了方向鍵或 Enter 等會移動游標的按鍵、應用程式回報的游標前文字和被校對的文字不一樣。

輸入法刪字的方式依應用程式而定：

- **應用程式有提供游標周圍文字**：先核對游標前確實是被校對的那段文字，再刪除。
- **應用程式沒有提供（例如終端機）**：預設不會套用，只顯示建議。開啟 `LlmProofreadingBackspace` 之後，輸入法會改送 Backspace 來刪字。這時輸入法無法確認游標前是什麼，只能靠它看過的按鍵推測；用滑鼠貼上文字或移動游標之後再套用，就可能刪錯字。這條路徑也還沒有在真正的終端機裡驗證過，請先在不重要的地方試。

### 設定

需要先安裝並登入 `claude` 或 `codex` 其中之一。接著在 fcitx5 設定工具的小麥注音設定頁調整以下選項，或直接編輯 `~/.config/fcitx5/conf/mcbopomofo.conf`：

| 選項 | 設定檔鍵值 | 預設值 | 說明 |
| --- | --- | --- | --- |
| 打字時即時修正 | `LlmConversionEnabled` | `True` | 關閉後組字區不再送給 LLM |
| 停頓多久後修正 | `LlmConversionDelay` | `300` | 單位為毫秒 |
| 校對已送出的文字 | `LlmProofreadingMode` | `Automatically after committing text` | 也可以設成 `When the proofreading key is pressed`（按快速鍵才校對）或 `Off` |
| 校對快速鍵 | `LlmProofreadingKey` | `Control+bracketright` | |
| 用 Backspace 套用修正 | `LlmProofreadingBackspace` | `False` | 給不提供周圍文字的應用程式（例如終端機）使用，風險見上文 |
| 上下文長度 | `LlmContextLength` | `1000` | 把文字框裡游標前後最多多少字當作上下文送給 LLM；`0` 表示只送剛打的字 |
| 後端 | `LlmBackend` | `Claude Code` | 也可以設成 `Codex CLI` 或 `Custom command` |
| 模型 | `LlmModel` | 空白 | Claude Code 預設用 `sonnet`；Codex 用它自己設定檔裡的模型 |
| 指令路徑 | `LlmExecutable` | 空白 | 空白時會在 `PATH`、`~/.local/bin`、nvm 等常見位置尋找 |
| 自訂指令 | `LlmCustomCommand` | 空白 | 後端設成 `Custom command` 時使用 |

關於後端的選擇：

- **Claude Code**：輸入法會讓一個 `claude -p` 程序持續待命（串流模式），所以只有第一次請求需要等它啟動，之後每次修正大約 1 秒。在少量測試句裡，`sonnet` 的選字比 `haiku` 準確，速度差不多。
- **Codex CLI**：每次請求執行一次 `codex exec`，大約需要 4 到 5 秒，比較適合搭配送出後的校對。
- **自訂指令**：任何從標準輸入讀提示、把答案寫到標準輸出的指令都可以，例如接到本機模型的腳本。指令透過 `/bin/sh -c` 執行，每次請求執行一次。

### 上下文

LLM 會參考文字框裡游標前後的文字來判斷主題、用詞和人名。能拿到多少由應用程式決定：輸入法只能拿到應用程式回報的「游標周圍文字」，多數程式只回報目前這一段，不是整份文件；終端機通常完全不回報，這時只能用你剛打的字當上下文。

修正結果不如預期時，可以看輸入法實際送了什麼、LLM 回了什麼：

```sh
pkill fcitx5; fcitx5 --verbose aichewing=5 2>&1 | grep -A4 "LLM"
```

這會把你打的字印在終端機上，看完記得用一般方式重新啟動 fcitx5。

### 隱私與費用

- 開啟這些功能後，**你打的字會送給所選的 LLM 服務**：即時修正會送出組字區的注音和選字，校對會送出游標前同一行的最多 200 個字。兩者都會附上**文字框裡游標前後的文字**當作上下文（預設最多 1000 字，由 `LlmContextLength` 控制），這些文字不一定是你這次打的，可能是文件裡原有的內容。把 `LlmContextLength` 設成 `0`，就只會附上你剛打的最多 60 個字。不希望文字離開電腦的話，請關閉這兩個功能，或用自訂指令接本機模型。
- 密碼欄位和應用程式標示為敏感的欄位一律不會送出。
- 每次停頓和每次送出都是一次 LLM 請求，會消耗你 Claude 或 Codex 方案的用量。
- 待命中的 `claude` 程序會佔用記憶體，閒置 10 分鐘後自動結束。
- 後端連續失敗（例如沒安裝或沒登入）時，輸入法會跳出一次通知並暫停一分鐘，打字不受影響。

### 測試

```bash
cmake --build build
cd build/src                # 測試要在這個目錄下執行，才找得到測試用的詞庫
./McBopomofoTest            # 單元測試
./McBopomofoEngineTest      # 在真正的 fcitx5 裡跑完整流程，LLM 以假指令代替

# 用這台機器上真正的後端試提示詞（會消耗用量）
./McBopomofoTest --gtest_also_run_disabled_tests --gtest_filter='*Live*'
MCBOPOMOFO_LLM_BACKEND=codex ./McBopomofoTest --gtest_also_run_disabled_tests --gtest_filter='*Live*'
```

---

# fcitx5-mcbopomofo: 小麥注音輸入法 fcitx5 模組

![Build](https://github.com/openvanilla/fcitx5-mcbopomofo/actions/workflows/ci.yaml/badge.svg)

本專案是[小麥注音](https://github.com/openvanilla/McBopomofo)的 Linux 版本，功能與小麥注音 macOS 版同步：

- 提供自動選字注音
- 提供傳統注音（打一字選一字「ㄅ半」注音）
- 用戶自訂詞功能：可在組字區加詞，亦可直接修改用戶詞庫檔案及刪詞設定檔
- 記憶使用者最近選字
- 支援標準、倚天、許氏鍵盤、倚天 26 鍵等常見注音鍵盤排列
- 便捷輸入各種中文標點符號
- 支援微軟新注音式「游標後」跟漢音式「游標前」選字

與 macOS 版的主要差別如下：

- 使用 fcitx5 內建選字窗
- 繁簡轉換使用 fcitx5 內建 chttrans 模組

此外，在專案組織上：

- 目前直接使用 McBopomofo macOS 版產生的資料檔
- 語言模型及選字引擎程式碼目前從 macOS 版拷貝過來

## 安裝方式

以下說明如何在 Ubuntu 24.04 LTS（或是 22.04 LTS）上編譯安裝。

請先安裝 fcitx5, CMake, 以及以下開發用模組：

```bash
sudo apt install \
    g++ pkg-config fcitx5 libfcitx5core-dev libfcitx5config-dev libfcitx5utils-dev fcitx5-modules-dev \
    cmake extra-cmake-modules gettext libfmt-dev libicu-dev libjson-c-dev
```

然後在本專案的 git 目錄下執行以下指令：

```bash
cmake -B build -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release
cmake --build build
sudo cmake --install build

# 初次安裝後，執行以下指令，小麥注音 icon 就會出現在 fcitx5 選單中
sudo update-icon-caches /usr/share/icons/*
```

## 在其他 Linux Distro 或 FreeBSD 上安裝

- 我們利用 [wiki](https://github.com/openvanilla/fcitx5-mcbopomofo/wiki#%E5%AE%89%E8%A3%9D%E8%AA%AA%E6%98%8E) 收集在其他 Linux distro 或 FreeBSD 上安裝的方式，歡迎提供內容與指正。

## C++ 語法風格

### clang-format

本專案的程式碼大致採用 [Google C++ style](https://google.github.io/styleguide/cppguide.html)。我們已經設定好 `.clang-format` 檔案，請在發送 PR 前使用 clang-format 重整風格即可。

```bash
find src/ -name *.cpp -o -name *.h | xargs clang-format -i
```

本專案跟 Google C++ style 不同的地方如下：

- 我們不使用 `snake_case` 變數名稱。變數或參數一律使用 `lowerCamelCase` 風格。
- 成員函數不使用 `Foo::PascalCaseMethod()`。成員函數一律使用 `Foo::lowerCamelCaseMethod()` 風格。

### cpplint

我們也推薦使用 [cpplint](https://github.com/cpplint/cpplint) 檢查 C++ 常見問題。

```bash
cpplint --filter=-build/c++11,-build/include_alpha,-build/include_order,-build/include_subdir,-readability/nolint,-runtime/references,-whitespace --recursive src/
```

### clang-tidy

編譯時開啟 `-DENABLE_CLANG_TIDY=On` cmake flag 以啟用 `clang-tidy` 檢查 (需要 clang 14+)。

```bash
cmake -B build -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release -DENABLE_CLANG_TIDY=On
```

## 使用 Ninja 加快建置速度

如果系統已經安裝 [Ninja](https://ninja-build.org/)，可使用以下指令，讓 CMake 將 `make` 換成 `ninja`，加快建置速度。尤其在啟用 clang-tidy 檢查程式時，可[加速不少](https://github.com/openvanilla/fcitx5-mcbopomofo/issues/96)：

```
rm -rf build  # 如果先前已經使用 make，要先移除 build 目錄
cmake -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release -DENABLE_CLANG_TIDY=On
cmake --build build  # 使用 ninja 建置
```

## 使用 SIMD 指令集加快資料解析速度的實驗

[PR #194](https://github.com/openvanilla/fcitx5-mcbopomofo/pull/194) 加入了選項，可使用 SIMD 指令集加速用戶詞庫的解析速度。這個選項屬於實驗性質。要啟用該解析器，可在 CMake 建置時增加以下定義：

```
cmake -B build \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_BUILD_TYPE=Release \
    -DENABLE_EXPERIMENTAL_SIMD_SUPPORT_AVX512=1
```

## 社群公約

歡迎小麥注音 Linux 用戶回報問題與指教，也歡迎大家參與小麥注音開發。

我們採用了 GitHub 的[通用社群公約](https://github.com/openvanilla/fcitx5-mcbopomofo/blob/master/CODE_OF_CONDUCT.md)。公約的中文版請參考[這裡的翻譯](https://www.contributor-covenant.org/zh-tw/version/1/4/code-of-conduct/)。我們以上述公約，作為維護小麥注音社群的準則。
