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

#include <string>

#include "LlmCorrection.h"
#include "gtest/gtest.h"

namespace McBopomofo::LlmCorrection {

TEST(LlmCorrectionTest, ConversionPromptListsReadingsAndLockedText) {
  LlmConversionRequest request;
  request.readings = {"ㄗㄞˋ", "ㄑㄩˋ", "_punctuation_<", "ㄧ"};
  request.slots = {
      {.start = 0,
       .length = 1,
       .locked = false,
       .reading = "ㄗㄞˋ",
       .value = "在"},
      {.start = 1, .length = 1, .locked = true, .reading = "", .value = "趣"},
      {.start = 2, .length = 1, .locked = true, .reading = "", .value = "，"},
      {.start = 3,
       .length = 1,
       .locked = false,
       .reading = "ㄧ",
       .value = "一"},
  };
  request.freeSlotCount = 2;

  EXPECT_EQ(BuildConversionPrompt(request, ""),
            "注音：ㄗㄞˋ [趣] [，] ㄧ\n選字：在趣，一");
  EXPECT_EQ(BuildConversionPrompt(request, "你好\n嗎"),
            "前文：你好 嗎\n注音：ㄗㄞˋ [趣] [，] ㄧ\n選字：在趣，一");
  EXPECT_EQ(
      BuildConversionPrompt(request, "你好", "再\n見"),
      "前文：你好\n後文：再 見\n注音：ㄗㄞˋ [趣] [，] ㄧ\n選字：在趣，一");
}

TEST(LlmCorrectionTest, ProofreadingPromptIsSingleLinePerField) {
  EXPECT_EQ(BuildProofreadingPrompt("", "我們在去一次"), "文字：我們在去一次");
  EXPECT_EQ(BuildProofreadingPrompt("前面\n的字", "我們"),
            "前文：前面 的字\n文字：我們");
  EXPECT_EQ(BuildProofreadingPrompt("前面", "我們", "後面\n的字"),
            "前文：前面\n後文：後面 的字\n文字：我們");
}

TEST(LlmCorrectionTest, CleanResponseStripsWrapping) {
  EXPECT_EQ(CleanResponse("  再去一次\n"), "再去一次");
  EXPECT_EQ(CleanResponse("選字：再去一次"), "再去一次");
  EXPECT_EQ(CleanResponse("文字： 再去一次"), "再去一次");
  EXPECT_EQ(CleanResponse("```\n再去一次\n```"), "再去一次");
  EXPECT_EQ(CleanResponse("```text\n再去一次\n```\n"), "再去一次");
  EXPECT_EQ(CleanResponse(""), "");
}

TEST(LlmCorrectionTest, PlausibleProofreadingAllowsFewEdits) {
  EXPECT_TRUE(IsPlausibleProofreading("我們在去一次", "我們再去一次"));
  EXPECT_TRUE(IsPlausibleProofreading("工作笑綠", "工作效率"));
  // Unchanged or empty answers are not corrections.
  EXPECT_FALSE(IsPlausibleProofreading("我們再去一次", "我們再去一次"));
  EXPECT_FALSE(IsPlausibleProofreading("我們在去一次", ""));
  // A rewrite or an explanation is not a proofreading.
  EXPECT_FALSE(IsPlausibleProofreading("我們在去一次", "好的，我來幫你校對。"));
  EXPECT_FALSE(
      IsPlausibleProofreading("我們在去一次", "我們再去一次\n（已修正）"));
  // Careless typing can have several wrong characters in a short text.
  EXPECT_TRUE(IsPlausibleProofreading("我門明天在討論這個工能",
                                      "我們明天再討論這個功能"));
  // But not most of them.
  EXPECT_FALSE(IsPlausibleProofreading("我門明天在討論", "他們昨天有開會"));
  // Longer text may have more corrections.
  EXPECT_TRUE(IsPlausibleProofreading("他的工作笑綠很高但是在來一次就不行了",
                                      "他的工作效率很高但是再來一次就不行了"));
}

TEST(LlmCorrectionTest, PlausibleProofreadingOnlyReplacesChineseCharacters) {
  // Adding or removing characters is not fixing a wrongly chosen one.
  EXPECT_FALSE(IsPlausibleProofreading("我們在去一次", "我們再去一次吧"));
  EXPECT_FALSE(IsPlausibleProofreading("我們在去一次", "我們再去次"));
  // Numbers, Latin letters and punctuation are never touched, whatever the
  // text being proofread says.
  EXPECT_FALSE(IsPlausibleProofreading("請匯款 1000 元到帳號 12345",
                                       "請匯款 9000 元到帳號 12345"));
  EXPECT_FALSE(IsPlausibleProofreading("寄給 alice 就好", "寄給 alicf 就好"));
  EXPECT_FALSE(IsPlausibleProofreading("好的，謝謝", "好的。謝謝"));
  EXPECT_FALSE(IsPlausibleProofreading("我們再去 一次", "我們再去的一次"));
  // The same text with one real correction next to them is fine.
  EXPECT_TRUE(IsPlausibleProofreading("請會款 1000 元到帳號 12345",
                                      "請匯款 1000 元到帳號 12345"));
}

TEST(LlmCorrectionTest, ProofreadingResponseKeepsOuterWhitespace) {
  // The space that the user typed after the sentence is not a correction.
  EXPECT_EQ(CleanProofreadingResponse("我們再去一次 ", "我們再去一次\n"),
            "我們再去一次 ");
  EXPECT_FALSE(IsPlausibleProofreading(
      "我們再去一次 ",
      CleanProofreadingResponse("我們再去一次 ", "我們再去一次")));
  // Nor is the space that the proofread part happens to begin with.
  EXPECT_EQ(CleanProofreadingResponse(" 我們在去一次", "我們再去一次"),
            " 我們再去一次");
  EXPECT_EQ(CleanProofreadingResponse("我們在去一次", " 文字：我們再去一次 "),
            "我們再去一次");
  EXPECT_EQ(CleanProofreadingResponse("我們在去一次", ""), "");
}

TEST(LlmCorrectionTest, BackspaceDeletesOneCodePointAtATime) {
  EXPECT_TRUE(CanDeleteWithBackspace("我們再去一次，OK 嗎？"));
  EXPECT_TRUE(CanDeleteWithBackspace(""));
  // A keycap emoji is three code points but one character on the screen.
  EXPECT_FALSE(CanDeleteWithBackspace("按 1\uFE0F\u20E3 就好"));
  // A variation selector of the Bopomofo font annotation.
  EXPECT_FALSE(CanDeleteWithBackspace("一\U000E01E1個"));
  // A family joined with zero width joiners.
  EXPECT_FALSE(CanDeleteWithBackspace("\U0001F468\u200D\U0001F469"));
}

TEST(LlmCorrectionTest, TailEditKeepsCommonPrefix) {
  TailEdit edit = ComputeTailEdit("我們在去一次", "我們再去一次");
  EXPECT_EQ(edit.keptCodePoints, 2U);
  EXPECT_EQ(edit.deletedCodePoints, 4U);
  EXPECT_EQ(edit.deleted, "在去一次");
  EXPECT_EQ(edit.inserted, "再去一次");

  edit = ComputeTailEdit("abc", "abcd");
  EXPECT_EQ(edit.keptCodePoints, 3U);
  EXPECT_EQ(edit.deletedCodePoints, 0U);
  EXPECT_EQ(edit.inserted, "d");
}

TEST(LlmCorrectionTest, DescribeCorrectionShowsChangeInContext) {
  EXPECT_EQ(DescribeCorrection("我們在去一次", "我們再去一次"),
            "我們〔在→再〕去一次");
  EXPECT_EQ(DescribeCorrection("今天天氣真好我們在去一次好不好",
                               "今天天氣真好我們再去一次好不好"),
            "…好我們〔在→再〕去一次…");
  EXPECT_EQ(DescribeCorrection("笑綠", "效率"), "〔笑綠→效率〕");
}

TEST(LlmCorrectionTest, CodePointHelpers) {
  EXPECT_EQ(LastCodePoints("我們再去一次", 2), "一次");
  EXPECT_EQ(LastCodePoints("一次", 5), "一次");
  EXPECT_EQ(LastCodePoints("一次", 0), "");
  EXPECT_TRUE(EndsWith("我們再去一次", "一次"));
  EXPECT_FALSE(EndsWith("一次", "我們再去一次"));
  EXPECT_TRUE(EndsWith("一次", ""));
}

}  // namespace McBopomofo::LlmCorrection
