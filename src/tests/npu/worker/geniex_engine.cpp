// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/geniex_engine.h"

#include "tests/npu/worker/known_answer.h"
#include "tests/npu/worker/llm_window.h"
#include "tests/npu/worker/win_util.h"

#include "third_party/geniex/geniex.h"

#include <cstdio>
#include <cstring>

namespace sb::npu::worker {

namespace {

// TinyLlama's chat template on "The capital of France is", tokenized as OpenVINO GenAI does it, no BOS: the 20 ids Intel's
// LLM workload feeds (S5c §1). tools/npu-pack/verify.py checks them against the pack's tokenizer.
const std::vector<std::int32_t> kPrompt = {529, 29989, 1792, 29989, 29958, 13,    1576,  7483, 310, 3444,
                                           338, 2,     13,   29966, 29989, 465, 22137, 29989, 29958, 13};

constexpr const char *kDevice = "HTP0";
constexpr std::int32_t kSeed = 1;

struct Api {
    decltype(&geniex_init) init = nullptr;
    decltype(&geniex_deinit) deinit = nullptr;
    decltype(&geniex_set_log) setLog = nullptr;
    decltype(&geniex_set_log_level) setLogLevel = nullptr;
    decltype(&geniex_llm_create) create = nullptr;
    decltype(&geniex_llm_destroy) destroy = nullptr;
    decltype(&geniex_llm_reset) reset = nullptr;
    decltype(&geniex_llm_generate) generate = nullptr;
    decltype(&geniex_llm_forward_logits) forwardLogits = nullptr;
    decltype(&geniex_free) freeMem = nullptr;
    decltype(&geniex_get_error_message) errorMessage = nullptr;
    decltype(&geniex_version) version = nullptr;
};

void onLog(geniex_LogLevel level, const char *text)
{
    // GenieX and llama.cpp write their own lines; they go to stderr, which the app reads as the worker's log.
    if (level >= GENIEX_LOG_LEVEL_WARN && text)
        std::fprintf(stderr, "geniex: %s\n", text);
}

struct CallState {
    const StopFlag *stop = nullptr;
    double deadline = 0.0;
};

bool onToken(const char *, void *user)
{
    const CallState *s = static_cast<const CallState *>(user);
    return !s->stop->load() && win::nowSeconds() < s->deadline;
}

} // namespace

struct GenieEngine::Impl {
    HMODULE dll = nullptr;
    Api api;
    geniex_LLM *llm = nullptr;
    bool started = false;
    std::string versionText;

    template <typename F>
    bool resolve(F *slot, const char *name, Failure *f)
    {
        *slot = reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(dll, name)));
        if (!*slot) {
            f->message = std::string("geniex.dll has no ") + name;
            return false;
        }
        return true;
    }
    std::string errorText(int32_t rc)
    {
        const char *m = api.errorMessage ? api.errorMessage(geniex_ErrorCode(rc)) : nullptr;
        return "error " + std::to_string(rc) + (m ? std::string(": ") + m : std::string());
    }
};

GenieEngine::GenieEngine() : d(std::make_unique<Impl>()) {}

GenieEngine::~GenieEngine()
{
    destroy();
    if (d->started && d->api.deinit)
        d->api.deinit();
}

const std::vector<std::int32_t> &GenieEngine::promptIds() { return kPrompt; }
bool GenieEngine::created() const { return d->llm != nullptr; }
const std::string &GenieEngine::version() const { return d->versionText; }

bool GenieEngine::load(const std::wstring &libDir, Failure *f)
{
    win::allowDllFolder(libDir);
    win::allowDllFolder(libDir + L"\\llama_cpp");
    std::string why;
    d->dll = win::loadLibrary(libDir + L"\\geniex.dll", &why);
    if (!d->dll) {
        f->message = why;
        return false;
    }
    Api &a = d->api;
    if (!d->resolve(&a.init, "geniex_init", f) || !d->resolve(&a.deinit, "geniex_deinit", f) || !d->resolve(&a.setLog, "geniex_set_log", f)
        || !d->resolve(&a.setLogLevel, "geniex_set_log_level", f) || !d->resolve(&a.create, "geniex_llm_create", f)
        || !d->resolve(&a.destroy, "geniex_llm_destroy", f) || !d->resolve(&a.reset, "geniex_llm_reset", f)
        || !d->resolve(&a.generate, "geniex_llm_generate", f) || !d->resolve(&a.forwardLogits, "geniex_llm_forward_logits", f)
        || !d->resolve(&a.freeMem, "geniex_free", f) || !d->resolve(&a.errorMessage, "geniex_get_error_message", f)
        || !d->resolve(&a.version, "geniex_version", f))
        return false;
    if (const char *v = a.version())
        d->versionText = v;
    a.setLog(&onLog);
    a.setLogLevel(GENIEX_LOG_LEVEL_WARN);
    const int32_t rc = a.init();
    if (rc != GENIEX_SUCCESS) {
        f->message = "GenieX didn't start: " + d->errorText(rc);
        return false;
    }
    d->started = true;
    return true;
}

bool GenieEngine::create(const std::string &model, Failure *f)
{
    destroy();
    geniex_LlmCreateInput ci;
    std::memset(&ci, 0, sizeof ci);
    ci.model_path = model.c_str();
    ci.plugin_id = "llama_cpp";
    ci.device_id = kDevice;   // never null, never "CPU": the default device is not the NPU path (S5)
    ci.config.n_ctx = 1024;
    ci.config.n_gpu_layers = 99;
    ci.config.power_mode = GENIEX_POWER_MODE_BURST;
    const int32_t rc = d->api.create(&ci, &d->llm);
    if (rc != GENIEX_SUCCESS || !d->llm) {
        d->llm = nullptr;
        f->message = "The Qualcomm NPU couldn't be opened for the LLM test (" + d->errorText(rc) + ")";
        f->notAvailable = true;
        return false;
    }
    return true;
}

void GenieEngine::destroy()
{
    if (d->llm && d->api.destroy)
        d->api.destroy(d->llm);
    d->llm = nullptr;
}

bool GenieEngine::knownAnswer(const std::vector<std::int32_t> &expected, Failure *f)
{
    if (!d->llm) {
        f->message = "no LLM is loaded";
        return false;
    }
    // GenieX hands back text, not ids, from a generate call. Its logits give the ids: the greedy choice at each step is
    // the top-1 logit, which is what the sampler (temperature 0, top_k 1) takes.
    std::vector<std::int32_t> ids = kPrompt;
    std::vector<std::int32_t> got;
    for (std::size_t step = 0; step < expected.size(); ++step) {
        d->api.reset(d->llm);
        geniex_LlmForwardLogitsInput in;
        std::memset(&in, 0, sizeof in);
        in.input_ids = ids.data();
        in.input_ids_count = std::int32_t(ids.size());
        in.all_positions = false;
        in.top_n = 1;
        geniex_LlmForwardLogitsOutput out;
        std::memset(&out, 0, sizeof out);
        const int32_t rc = d->api.forwardLogits(d->llm, &in, &out);
        if (rc != GENIEX_SUCCESS || !out.token_ids || !out.logits || out.row_width < 1) {
            if (out.logits)
                d->api.freeMem(out.logits);
            if (out.token_ids)
                d->api.freeMem(out.token_ids);
            f->message = "the LLM's check failed: " + d->errorText(rc);
            return false;
        }
        const std::int32_t next = out.token_ids[0];
        d->api.freeMem(out.logits);
        d->api.freeMem(out.token_ids);
        got.push_back(next);
        ids.push_back(next);
    }
    d->api.reset(d->llm);
    const std::string verdict = checkTokens(got, expected);
    if (!verdict.empty()) {
        f->message = "The NPU gave a wrong answer on the check prompt: " + verdict;
        return false;
    }
    return true;
}

bool GenieEngine::runWindow(double seconds, const StopFlag &stop, WindowResult *out, Failure *f)
{
    *out = WindowResult{};
    if (!d->llm) {
        f->message = "no LLM is loaded";
        return false;
    }
    geniex_SamplerConfig sampler;
    std::memset(&sampler, 0, sizeof sampler);
    sampler.temperature = 0.0f;
    sampler.top_k = 1;
    sampler.seed = kSeed;
    sampler.ignore_eos = true;
    sampler.set_fields = GENIEX_SAMPLER_FIELD_TEMPERATURE | GENIEX_SAMPLER_FIELD_TOP_K | GENIEX_SAMPLER_FIELD_SEED;
    geniex_GenerationConfig gen;
    std::memset(&gen, 0, sizeof gen);
    gen.max_tokens = kLlmMaxTokens;
    gen.sampler_config = &sampler;

    std::vector<LlmCall> calls;
    const double cpu0 = win::processCpuSeconds();
    const double start = win::nowSeconds();
    CallState state;
    state.stop = &stop;
    state.deadline = start + seconds;
    while (win::nowSeconds() < state.deadline && !stop.load()) {
        d->api.reset(d->llm);
        geniex_LlmGenerateInput in;
        std::memset(&in, 0, sizeof in);
        in.config = &gen;
        in.on_token = &onToken;
        in.user_data = &state;
        in.input_ids = kPrompt.data();
        in.input_ids_count = std::int32_t(kPrompt.size());
        geniex_LlmGenerateOutput go;
        std::memset(&go, 0, sizeof go);
        const int32_t rc = d->api.generate(d->llm, &in, &go);
        if (rc < 0) {
            f->message = "LLM generation failed: " + d->errorText(rc);
            return false;
        }
        const geniex_ProfileData &p = go.profile_data;
        LlmCall c;
        c.generatedTokens = p.generated_tokens;
        c.promptTokens = p.prompt_tokens;
        c.stopReason = p.stop_reason ? p.stop_reason : "";
        c.ttftMs = double(p.ttft) / 1000.0;
        c.decodeMs = double(p.decode_time) / 1000.0;
        calls.push_back(c);
        if (go.full_text)
            d->api.freeMem(go.full_text);
    }
    const double wall = win::nowSeconds() - start;
    const double cpu = win::processCpuSeconds() - cpu0;
    out->stopped = stop.load();
    if (calls.empty() && out->stopped)
        return true;   // Stop before the first call: an empty, stopped window
    out->cpuCores = wall > 0 ? cpu / wall : 0.0;
    const LlmVerdict v = evaluateLlmWindow(calls, out->stopped);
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
