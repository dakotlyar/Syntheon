// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/oga_engine.h"

#include "tests/npu/worker/amd_rules.h"
#include "tests/npu/worker/known_answer.h"
#include "tests/npu/worker/llm_window.h"
#include "tests/npu/worker/win_util.h"

#include "third_party/onnxruntime_genai/ort_genai_c.h"

#if defined(_WIN32)
#define LIBFILE_OGA "onnxruntime-genai.dll"
#else
#define LIBFILE_OGA "libonnxruntime-genai.so"
#endif

namespace sb::npu::worker {

namespace {

struct Api {
    decltype(&OgaCreateModel) createModel = nullptr;
    decltype(&OgaDestroyModel) destroyModel = nullptr;
    decltype(&OgaCreateGeneratorParams) createParams = nullptr;
    decltype(&OgaDestroyGeneratorParams) destroyParams = nullptr;
    decltype(&OgaGeneratorParamsSetSearchNumber) setNumber = nullptr;
    decltype(&OgaCreateGenerator) createGenerator = nullptr;
    decltype(&OgaDestroyGenerator) destroyGenerator = nullptr;
    decltype(&OgaGenerator_AppendTokens) append = nullptr;
    decltype(&OgaGenerator_GenerateNextToken) next = nullptr;
    decltype(&OgaGenerator_IsDone) isDone = nullptr;
    decltype(&OgaGenerator_GetSequenceCount) seqCount = nullptr;
    decltype(&OgaGenerator_GetSequenceData) seqData = nullptr;
    decltype(&OgaResultGetError) resultError = nullptr;
    decltype(&OgaDestroyResult) destroyResult = nullptr;
};

} // namespace

struct OgaEngine::Impl {
    win::Module dll = nullptr;
    Api api;
    OgaModel *model = nullptr;

    template <typename F>
    bool resolve(F *slot, const char *name, Failure *f)
    {
        *slot = reinterpret_cast<F>(win::symbol(dll, name));
        if (!*slot) {
            f->message = std::string("the ORT GenAI library has no ") + name;
            return false;
        }
        return true;
    }

    // A call's result: "" when it succeeded, else the library's text. Always frees the result.
    std::string errorOf(OgaResult *r)
    {
        if (!r)
            return {};
        const char *m = api.resultError(r);
        std::string text = m ? m : "an error without a message";
        api.destroyResult(r);
        return text;
    }

    // A generator for one call, with min_length = max_length = prompt + newTokens.
    struct Gen {
        Impl *owner = nullptr;
        OgaGeneratorParams *params = nullptr;
        OgaGenerator *gen = nullptr;
        ~Gen()
        {
            if (gen)
                owner->api.destroyGenerator(gen);
            if (params)
                owner->api.destroyParams(params);
        }
    };
    bool makeGenerator(Gen *g, int newTokens, Failure *f)
    {
        g->owner = this;
        const double total = double(kAmdLlmPromptTokens + newTokens);
        std::string e = errorOf(api.createParams(model, &g->params));
        if (e.empty())
            e = errorOf(api.setNumber(g->params, "min_length", total));
        if (e.empty())
            e = errorOf(api.setNumber(g->params, "max_length", total));
        if (e.empty())
            e = errorOf(api.createGenerator(model, g->params, &g->gen));
        if (!e.empty()) {
            f->message = "The AMD LLM couldn't be set up: " + e;
            return false;
        }
        return true;
    }
};

OgaEngine::OgaEngine() : d(std::make_unique<Impl>()) {}

OgaEngine::~OgaEngine()
{
    destroy();
    // The library stays loaded and OgaShutdown isn't called: the process ends with _Exit, and a vendor teardown is no use to it.
}

bool OgaEngine::created() const { return d->model != nullptr; }

bool OgaEngine::load(const win::Path &libDir, Failure *f)
{
    win::allowDllFolder(libDir);
    std::string why;
    d->dll = win::loadLibrary(libDir + SBP(SBSEP LIBFILE_OGA), &why);
    if (!d->dll) {
        f->message = why;
        return false;
    }
    Api &a = d->api;
    return d->resolve(&a.createModel, "OgaCreateModel", f) && d->resolve(&a.destroyModel, "OgaDestroyModel", f)
        && d->resolve(&a.createParams, "OgaCreateGeneratorParams", f) && d->resolve(&a.destroyParams, "OgaDestroyGeneratorParams", f)
        && d->resolve(&a.setNumber, "OgaGeneratorParamsSetSearchNumber", f) && d->resolve(&a.createGenerator, "OgaCreateGenerator", f)
        && d->resolve(&a.destroyGenerator, "OgaDestroyGenerator", f) && d->resolve(&a.append, "OgaGenerator_AppendTokens", f)
        && d->resolve(&a.next, "OgaGenerator_GenerateNextToken", f) && d->resolve(&a.isDone, "OgaGenerator_IsDone", f)
        && d->resolve(&a.seqCount, "OgaGenerator_GetSequenceCount", f) && d->resolve(&a.seqData, "OgaGenerator_GetSequenceData", f)
        && d->resolve(&a.resultError, "OgaResultGetError", f) && d->resolve(&a.destroyResult, "OgaDestroyResult", f);
}

bool OgaEngine::create(const std::string &folder, Failure *f)
{
    destroy();
    const std::string e = d->errorOf(d->api.createModel(folder.c_str(), &d->model));
    if (!e.empty() || !d->model) {
        d->model = nullptr;
        f->message = "The AMD NPU couldn't be opened for the LLM test (" + e + ")";
        f->notAvailable = true;
        return false;
    }
    return true;
}

void OgaEngine::destroy()
{
    if (d->model && d->api.destroyModel)
        d->api.destroyModel(d->model);
    d->model = nullptr;
}

bool OgaEngine::knownAnswer(const std::vector<std::int32_t> &expected, Failure *f)
{
    if (!d->model) {
        f->message = "no LLM is loaded";
        return false;
    }
    const int n = int(expected.size());
    Impl::Gen g;
    if (!d->makeGenerator(&g, n, f))
        return false;
    const std::vector<std::int32_t> &prompt = amdLlmPromptIds();
    std::string e = d->errorOf(d->api.append(g.gen, prompt.data(), prompt.size()));
    for (int i = 0; e.empty() && i < n; ++i)
        e = d->errorOf(d->api.next(g.gen));
    if (!e.empty()) {
        f->message = "the LLM's check failed: " + e;
        return false;
    }
    const std::size_t count = d->api.seqCount(g.gen, 0);
    const std::int32_t *data = d->api.seqData(g.gen, 0);
    if (!data || count != prompt.size() + std::size_t(n)) {
        f->message = "the LLM's check gave " + std::to_string(count) + " ids, not " + std::to_string(prompt.size() + std::size_t(n));
        return false;
    }
    const std::vector<std::int32_t> got(data + prompt.size(), data + count);
    const std::string verdict = checkTokens(got, expected);
    if (!verdict.empty()) {
        f->message = "The NPU gave a wrong answer on the check prompt: " + verdict;
        return false;
    }
    return true;
}

bool OgaEngine::runWindow(double seconds, const StopFlag &stop, WindowResult *out, Failure *f)
{
    *out = WindowResult{};
    if (!d->model) {
        f->message = "no LLM is loaded";
        return false;
    }
    const std::vector<std::int32_t> &prompt = amdLlmPromptIds();
    std::vector<LlmCall> calls;
    const double cpu0 = win::processCpuSeconds();
    const double start = win::nowSeconds();
    const double deadline = start + seconds;
    while (win::nowSeconds() < deadline && !stop.load()) {
        Impl::Gen g;
        if (!d->makeGenerator(&g, kLlmMaxTokens, f))
            return false;
        const double t0 = win::nowSeconds();
        std::string e = d->errorOf(d->api.append(g.gen, prompt.data(), prompt.size()));
        if (e.empty())
            e = d->errorOf(d->api.next(g.gen));
        const double tFirst = win::nowSeconds();
        std::int64_t generated = 1;
        bool cut = false;
        while (e.empty() && !d->api.isDone(g.gen)) {
            if (stop.load() || win::nowSeconds() >= deadline) {
                cut = true;
                break;
            }
            e = d->errorOf(d->api.next(g.gen));
            ++generated;
        }
        const double tEnd = win::nowSeconds();
        if (!e.empty()) {
            f->message = "LLM generation failed: " + e;
            return false;
        }
        // The library's own count of what the sequence holds is what the call produced.
        const std::size_t count = d->api.seqCount(g.gen, 0);
        if (count < prompt.size() || std::int64_t(count - prompt.size()) != generated) {
            f->message = "the LLM's token count didn't match what it generated";
            return false;
        }
        LlmCall c;
        c.generatedTokens = generated;
        c.promptTokens = std::int64_t(prompt.size());
        c.stopReason = cut ? "user" : (generated == kLlmMaxTokens ? "length" : "eos");
        c.ttftMs = (tFirst - t0) * 1000.0;
        c.decodeMs = (tEnd - tFirst) * 1000.0;
        calls.push_back(c);
    }
    const double wall = win::nowSeconds() - start;
    const double cpu = win::processCpuSeconds() - cpu0;
    out->stopped = stop.load();
    if (calls.empty() && out->stopped)
        return true;
    out->cpuCores = wall > 0 ? cpu / wall : 0.0;
    const LlmVerdict v = evaluateLlmWindow(calls, out->stopped, kAmdLlmPromptTokens);
    if (!v.ok) {
        f->message = v.error;
        return false;
    }
    if (!out->stopped) {
        const std::string cpuProblem = checkCpuCores(cpu, wall);
        if (!cpuProblem.empty()) {
            f->message = cpuProblem;
            return false;
        }
    }
    out->units = v.decodeTokens;
    out->seconds = v.decodeSeconds;
    out->valid = v.decodeTokens > 0 ? v.decodeTokens : 0;
    out->ttftMs = v.ttftMs;
    return true;
}

} // namespace sb::npu::worker
