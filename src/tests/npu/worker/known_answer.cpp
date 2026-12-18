// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/known_answer.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace sb::npu::worker {

int topClass(const float *scores, std::size_t count)
{
    if (!scores || count == 0)
        return -1;
    int best = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (!std::isfinite(scores[i]))
            return -1;
        if (scores[i] > scores[best])
            best = int(i);
    }
    return best;
}

std::string checkClassify(const float *scores, std::size_t count, int expected)
{
    const int top = topClass(scores, count);
    if (top < 0)
        return "the classifier's output was empty or had a value that isn't a number";
    if (top != expected)
        return "the classifier named class " + std::to_string(top) + " on the check image, not " + std::to_string(expected);
    // A quantized classifier's integer logits can tie: then "the top" is whichever comes first, not an answer.
    for (std::size_t i = 0; i < count; ++i)
        if (int(i) != top && scores[i] >= scores[top])
            return "the classifier's top two classes tie on the check image";
    return {};
}

float iou(const Detection &a, const Detection &b)
{
    const float ix = std::max(0.0f, std::min(a.x2, b.x2) - std::max(a.x1, b.x1));
    const float iy = std::max(0.0f, std::min(a.y2, b.y2) - std::max(a.y1, b.y1));
    const float inter = ix * iy;
    const float areaA = std::max(0.0f, a.x2 - a.x1) * std::max(0.0f, a.y2 - a.y1);
    const float areaB = std::max(0.0f, b.x2 - b.x1) * std::max(0.0f, b.y2 - b.y1);
    const float uni = areaA + areaB - inter;
    return uni > 0.0f ? inter / uni : 0.0f;
}

bool decodeYolo(const float *out, std::size_t channels, std::size_t anchors, bool channelFirst, std::vector<Detection> *dets,
                std::string *problem)
{
    dets->clear();
    if (!out || channels < 5 || anchors == 0) {
        if (problem)
            *problem = "the detector's output has an impossible shape";
        return false;
    }
    const std::size_t classes = channels - 4;
    const auto at = [&](std::size_t channel, std::size_t anchor) {
        return channelFirst ? out[channel * anchors + anchor] : out[anchor * channels + channel];
    };
    std::vector<Detection> candidates;
    for (std::size_t a = 0; a < anchors; ++a) {
        std::size_t bestClass = 0;
        float best = at(4, a);
        for (std::size_t c = 0; c < classes; ++c) {
            const float v = at(4 + c, a);
            if (!std::isfinite(v)) {
                if (problem)
                    *problem = "the detector's output has a value that isn't a number";
                return false;
            }
            if (v > best) {
                best = v;
                bestClass = c;
            }
        }
        for (std::size_t k = 0; k < 4; ++k) {
            if (!std::isfinite(at(k, a))) {
                if (problem)
                    *problem = "the detector's output has a value that isn't a number";
                return false;
            }
        }
        if (best < kDetectScoreMin)
            continue;
        const float cx = at(0, a), cy = at(1, a), w = at(2, a), h = at(3, a);
        Detection d;
        d.x1 = cx - w / 2;
        d.y1 = cy - h / 2;
        d.x2 = cx + w / 2;
        d.y2 = cy + h / 2;
        d.score = best;
        d.cls = int(bestClass);
        candidates.push_back(d);
    }
    // Per-class NMS at IoU 0.7, best score first.
    std::sort(candidates.begin(), candidates.end(), [](const Detection &a, const Detection &b) { return a.score > b.score; });
    for (const Detection &c : candidates) {
        bool suppressed = false;
        for (const Detection &k : *dets) {
            if (k.cls == c.cls && iou(k, c) > 0.7f) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed)
            dets->push_back(c);
    }
    return true;
}

bool expectedBoxesFromNumbers(const std::vector<double> &n, std::vector<ExpectedBox> *out, std::string *problem)
{
    out->clear();
    if (n.empty() || n.size() % 5 != 0) {
        if (problem)
            *problem = "the check file's boxes aren't groups of five numbers";
        return false;
    }
    for (std::size_t i = 0; i < n.size(); i += 5)
        out->push_back({float(n[i]), float(n[i + 1]), float(n[i + 2]), float(n[i + 3]), int(n[i + 4])});
    return true;
}

std::string checkDetections(const std::vector<Detection> &found, const std::vector<ExpectedBox> &expected)
{
    if (expected.empty())
        return "the check file has no boxes";
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const ExpectedBox &e = expected[i];
        const Detection want{e.x1, e.y1, e.x2, e.y2, 1.0f, e.cls};
        bool ok = false;
        for (const Detection &d : found) {
            if (d.cls == e.cls && d.score >= kDetectScoreMin && iou(d, want) >= kDetectIouMin) {
                ok = true;
                break;
            }
        }
        if (!ok)
            return "the detector missed box " + std::to_string(i + 1) + " of " + std::to_string(expected.size())
                   + " on the check image (class " + std::to_string(e.cls) + ")";
    }
    return {};
}

std::string checkTokens(const std::vector<std::int32_t> &got, const std::vector<std::int32_t> &expected)
{
    if (expected.empty())
        return "the check file has no tokens";
    if (got.size() < expected.size())
        return "the model gave " + std::to_string(got.size()) + " tokens on the check prompt, fewer than the " + std::to_string(expected.size())
               + " it should";
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (got[i] != expected[i])
            return "the model's token " + std::to_string(i + 1) + " on the check prompt was " + std::to_string(got[i]) + ", not "
                   + std::to_string(expected[i]);
    return {};
}

} // namespace sb::npu::worker
