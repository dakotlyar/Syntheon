// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The known-answer rules (Phase 4d §5.3). Before any window, each model runs once on a real input whose answer is
// stored in the pack (check.json beside check-input.bin). A miss is an Error ("The NPU gave a wrong answer on the
// check image"), never a score: a quantized model on a new driver is the realistic way to a plausible wrong
// number (EC-P3, +2 silent-wrong).
//
// Pure functions over plain numbers, so the rules are tested with fixed outputs and no NPU. Plain C++ (no Qt).
//
// check.json (flat, written by tools/npu-pack):
//   classify:  {"class": 281}
//   detect:    {"boxes": [x1,y1,x2,y2,class,  x1,y1,x2,y2,class, ...]}   // pixels in the model's input space
//   llm:       {"tokens": [id, id, ...]}                                // the first generated token ids

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sb::npu::worker {

// ---- classify
// The index of the largest score, or -1 for an empty list or one with a NaN or infinite score.
int topClass(const float *scores, std::size_t count);
// "" if the top-1 is `expected` and strictly ahead of every other class, else why not (a quantized model's integer
// logits can tie, and a tie isn't an answer).
std::string checkClassify(const float *scores, std::size_t count, int expected);

// ---- detect
struct Detection {
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    float score = 0;
    int cls = -1;
};
struct ExpectedBox {
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    int cls = -1;
};
inline constexpr float kDetectScoreMin = 0.25f;
inline constexpr float kDetectIouMin = 0.5f;

float iou(const Detection &a, const Detection &b);

// Decodes a YOLOv8 head's output: `channels` = 4 box values (centre x, centre y, width, height, in pixels) then one
// score per class, for `anchors` positions. `channelFirst` is [channels][anchors] (the usual export); false is
// [anchors][channels]. Keeps scores >= kDetectScoreMin, then per-class non-maximum suppression at IoU 0.7. False and
// *problem if a value isn't finite or the shape is impossible.
bool decodeYolo(const float *out, std::size_t channels, std::size_t anchors, bool channelFirst, std::vector<Detection> *dets,
                std::string *problem);

// Reads {"boxes":[...]} groups of five. False and *problem if the list isn't a multiple of five or is empty.
bool expectedBoxesFromNumbers(const std::vector<double> &numbers, std::vector<ExpectedBox> *out, std::string *problem);

// "" if every expected box has a detection of the same class, IoU >= kDetectIouMin and score >= kDetectScoreMin.
std::string checkDetections(const std::vector<Detection> &found, const std::vector<ExpectedBox> &expected);

// ---- llm
// "" if the first expected.size() ids are the same as `got`'s, else why not.
std::string checkTokens(const std::vector<std::int32_t> &got, const std::vector<std::int32_t> &expected);

} // namespace sb::npu::worker
