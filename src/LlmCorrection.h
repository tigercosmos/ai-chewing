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

#ifndef SRC_LLMCORRECTION_H_
#define SRC_LLMCORRECTION_H_

#include <cstddef>
#include <string>

#include "KeyHandler.h"

// Prompts and text utilities for the two LLM features of the input method:
//
// - Conversion: while the user is still composing, the LLM chooses the
//   characters for the Bopomofo readings in the composing buffer.
// - Proofreading: after the text is committed, the LLM looks for wrongly
//   chosen characters in it.
//
// Nothing here talks to an LLM or to the input method framework, which keeps
// it easy to test.
namespace McBopomofo::LlmCorrection {

// The instructions for the conversion requests.
std::string ConversionSystemPrompt();

// Builds a conversion request. precedingText and followingText are what the
// text field has before and after the composing buffer; they are for
// reference only and may be empty.
std::string BuildConversionPrompt(const LlmConversionRequest& request,
                                  const std::string& precedingText,
                                  const std::string& followingText = "");

// The instructions for the proofreading requests.
std::string ProofreadingSystemPrompt();

// Builds a proofreading request for text. precedingText and followingText
// are what comes before and after the text; they are for reference only and
// may be empty.
std::string BuildProofreadingPrompt(const std::string& precedingText,
                                    const std::string& text,
                                    const std::string& followingText = "");

// Removes what an LLM may wrap its answer in: surrounding whitespace, a code
// fence, and the label of the line that it was asked to produce.
std::string CleanResponse(const std::string& response);

// Cleans the answer to a proofreading request for original. Unlike
// CleanResponse(), it keeps the whitespace that original begins and ends
// with, which the user typed and the LLM was not asked to judge.
std::string CleanProofreadingResponse(const std::string& original,
                                      const std::string& response);

// Whether corrected is a believable proofreading of original: it has to
// differ, have the same length, and replace only a few Chinese characters
// with other Chinese characters. This filters out answers where the LLM
// rewrote the text, replied with something else entirely, or was misled by
// the text into changing numbers, Latin letters or punctuation.
bool IsPlausibleProofreading(const std::string& original,
                             const std::string& corrected);

// Whether an application deletes text with exactly one Backspace for each
// code point. False if text has code points that combine with others into
// one character on the screen, such as variation selectors and joiners.
bool CanDeleteWithBackspace(const std::string& text);

// How to turn the original text into the corrected one, given that only the
// end of the text can be edited: keep the first keptCodePoints code points,
// delete the rest (deletedCodePoints code points), then type inserted.
struct TailEdit {
  size_t keptCodePoints = 0;
  size_t deletedCodePoints = 0;
  std::string deleted;
  std::string inserted;
};
TailEdit ComputeTailEdit(const std::string& original,
                         const std::string& corrected);

// A short description of the difference for the user, for example
// "我們〔在→再〕去一次", with at most contextCodePoints code points of
// unchanged text on each side.
std::string DescribeCorrection(const std::string& original,
                               const std::string& corrected,
                               size_t contextCodePoints = 3);

// The last n code points of s, or s itself if it's shorter.
std::string LastCodePoints(const std::string& s, size_t n);

// Whether s ends with suffix.
bool EndsWith(const std::string& s, const std::string& suffix);

}  // namespace McBopomofo::LlmCorrection

#endif  // SRC_LLMCORRECTION_H_
