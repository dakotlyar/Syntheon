// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/ort_engine.h"

#include "tests/npu/worker/amd_rules.h"
#include "tests/npu/worker/cache_rules.h"
#include "tests/npu/worker/known_answer.h"
#include "tests/npu/worker/protocol.h"
#include "tests/npu/worker/win_util.h"

#include "third_party/onnxruntime/onnxruntime_c_api.h"

#include <cmath>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#define LIBFILE_ORT "onnxruntime.dll"
#else
#define LIBFILE_ORT "libonnxruntime.so"
#endif

namespace sb::npu::worker {

namespace {

constexpr std::size_t kMaxCheckFile = 64u << 20;   // a 640x640 float image is 4.9 MB

size_t elementSize(ONNXTensorElementDataType t)
{
    switch (t) {
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT32:
        return 4;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8:
        return 1;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT16:
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16:
        return 2;
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64:
        return 8;
    default:
        return 0;
    }
}

std::string statusText(const OrtApi *api, OrtStatus *s)
{
    std::string text = api->GetErrorMessage(s);
    api->ReleaseStatus(s);
    return text;
}

} // namespace

struct OrtEngine::Impl {
    win::Module ortDll = nullptr;
    const OrtApi *api = nullptr;
    OrtEnv *env = nullptr;
    const OrtEpDevice *npu = nullptr;
    int arch = -1;
    bool amd = false;
    win::Path vaipConfig;
    win::Path runtimeDir;
    std::string ortVer, providerVer;

    // The loaded model.
    Model model;
    OrtSession *session = nullptr;
    OrtMemoryInfo *memory = nullptr;
    OrtAllocator *allocator = nullptr;
    std::string inputName;
    std::vector<std::string> outputNames;
    ONNXTensorElementDataType inputType = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
    std::vector<int64_t> inputDims;
    size_t inputBytes = 0;
    std::vector<std::uint8_t> synthetic;   // the fixed input of every window

    // Calls an API function; on a status, writes its text and returns false.
#define ORT_TRY(expr, failure_)                                                                                       \
    do {                                                                                                                \
        if (OrtStatus *s_ = (expr)) {                                                                                   \
            (failure_)->message = std::string(#expr).substr(0, std::string(#expr).find('(')) + ": " + statusText(api, s_); \
            return false;                                                                                               \
        }                                                                                                               \
    } while (0)

    void releaseModel()
    {
        if (session) {
            api->ReleaseSession(session);
            session = nullptr;
        }
        if (memory) {
            api->ReleaseMemoryInfo(memory);
            memory = nullptr;
        }
        outputNames.clear();
        synthetic.clear();
    }

    // The arch inside a cache file, or -1 if it can't be read.
    int cacheArch(const win::Path &path)
    {
        OrtAllocator *al = nullptr;
        if (OrtStatus *s = api->GetAllocatorWithDefaultOptions(&al)) {
            api->ReleaseStatus(s);
            return -1;
        }
        char *info = nullptr;
        if (OrtStatus *s = api->GetCompatibilityInfoFromModel(path.c_str(), "QNNExecutionProvider", al, &info)) {
            api->ReleaseStatus(s);
            return -1;
        }
        if (!info)
            return -1;
        const int a = hexagonArchFromCompat(info);
        api->AllocatorFree(al, info);
        return a;
    }

    bool newOptions(OrtSessionOptions **so, Failure *f)
    {
        ORT_TRY(api->CreateSessionOptions(so), f);
        ORT_TRY(api->AddSessionConfigEntry(*so, "session.disable_cpu_ep_fallback", "1"), f);
        return true;
    }
    bool appendEp(OrtSessionOptions *so, Failure *f)
    {
        const char *keys[3] = {"backend_type", "htp_performance_mode", "htp_graph_finalization_optimization_mode"};
        const char *values[3] = {"htp", "burst", "3"};
        ORT_TRY(api->SessionOptionsAppendExecutionProvider_V2(so, env, &npu, 1, keys, values, 3), f);
        return true;
    }

    // Compiles `model.modelPath` into model.cachePath (written beside it, then renamed into place).
    bool compile(Failure *f)
    {
        // Written beside the cache under another name, then renamed into place: a half-written file is never the cache.
        win::Path tmp = model.cachePath;
        if (tmp.size() > 5 && tmp.compare(tmp.size() - 5, 5, SBP(".onnx")) == 0)
            tmp.resize(tmp.size() - 5);
        tmp += SBP(".tmp.onnx");
        win::removeFile(tmp);
        OrtSessionOptions *so = nullptr;
        if (!newOptions(&so, f))
            return false;
        bool ok = true;
        const std::string tmpUtf8 = win::narrow(tmp);
        if (OrtStatus *s = api->AddSessionConfigEntry(so, "ep.context_enable", "1")) {
            f->message = statusText(api, s);
            ok = false;
        } else if (OrtStatus *s2 = api->AddSessionConfigEntry(so, "ep.context_embed_mode", "1")) {
            f->message = statusText(api, s2);
            ok = false;
        } else if (OrtStatus *s3 = api->AddSessionConfigEntry(so, "ep.context_file_path", tmpUtf8.c_str())) {
            f->message = statusText(api, s3);
            ok = false;
        } else {
            ok = appendEp(so, f);
        }
        OrtSession *compiled = nullptr;
        if (ok) {
            if (OrtStatus *s = api->CreateSession(env, model.modelPath.c_str(), so, &compiled)) {
                f->message = "compiling the model for the NPU failed: " + statusText(api, s);
                ok = false;
            }
        }
        if (compiled)
            api->ReleaseSession(compiled);
        api->ReleaseSessionOptions(so);
        if (!ok) {
            win::removeFile(tmp);
            return false;
        }
        if (!win::exists(tmp) || win::isReparsePoint(tmp)) {
            f->message = "the NPU compile didn't produce a cache file";
            return false;
        }
        std::string moveError;
        if (!win::replaceFile(tmp, model.cachePath, &moveError)) {
            win::removeFile(tmp);
            f->message = "couldn't put the compile cache in place (" + moveError + ")";
            return false;
        }
        return true;
    }

    // The cache file is code: a link is refused, and one built for another chip is deleted (then rebuilt).
    bool ensureCache(Failure *f)
    {
        if (win::exists(model.cachePath)) {
            if (win::isReparsePoint(model.cachePath)) {
                f->message = "the NPU compile cache is a link, so it isn't used";
                return false;
            }
            if (cacheArch(model.cachePath) != arch)
                win::removeFile(model.cachePath);   // another chip's, damaged, or from another build: rebuild
        }
        if (!win::exists(model.cachePath) && !compile(f))
            return false;
        // The cache we are about to load must be this chip's, whichever way it got here.
        if (cacheArch(model.cachePath) != arch) {
            win::removeFile(model.cachePath);
            f->message = "the compiled model isn't for this chip's NPU generation";
            return false;
        }
        return true;
    }

    // The AMD session: the Vitis AI provider compiles into model.cachePath\\<key> on first use and loads from it after that. The
    // operator report it writes there is read, and the placement must be what the pack says, before anything is scored.
    bool loadAmd(Failure *f)
    {
        std::vector<std::uint8_t> json;
        std::string why;
        if (!win::readFile(model.checkDir + SBP(SBSEP "check.json"), &json, 1u << 20, &why)) {
            f->message = "the pack's check file is missing: " + why;
            return false;
        }
        Object check;
        if (!parseJson(std::string_view(reinterpret_cast<const char *>(json.data()), json.size()), &check, &why)) {
            f->message = "the pack's check file isn't valid: " + why;
            return false;
        }
        if (!has(check, "vitis_ep_cpu") || !has(check, "npu_subgraphs")) {
            f->message = "the pack's check file doesn't say how the model is placed on the NPU";
            return false;
        }
        const std::string cacheDir = win::narrow(model.cachePath);
        OrtSessionOptions *so = nullptr;
        if (!newOptions(&so, f))
            return false;
        // config_file isn't set here: the provider takes vaip_config.json from RYZEN_AI_INSTALLATION_PATH (the worker points it at the
        // pinned folder), and setting it as well made ONNX Runtime warn that it was set twice.
        const char *keys[4] = {"cache_dir", "cache_key", "enable_cache_file_io_in_mem", "target"};
        const char *values[4] = {cacheDir.c_str(), model.cacheKey.c_str(), "0", "X2"};
        bool ok = true;
        if (OrtStatus *s = api->SessionOptionsAppendExecutionProvider(so, "VitisAI", keys, values, 4)) {
            f->message = "the AMD NPU provider didn't start: " + statusText(api, s);
            ok = false;
        } else if (OrtStatus *s2 = api->CreateSession(env, model.modelPath.c_str(), so, &session)) {
            f->message = "the model didn't load on the AMD NPU: " + statusText(api, s2);
            ok = false;
        }
        api->ReleaseSessionOptions(so);
        if (!ok)
            return false;
        // Where it ran. The file is written while the model compiles and stays in the cache entry, so a load from the cache reads it too.
        const win::Path report = model.cachePath + SBP(SBSEP) + win::widen(model.cacheKey) + SBP(SBSEP "vitisai_ep_report.json");
        std::vector<std::uint8_t> text;
        if (win::isReparsePoint(report) || !win::readFile(report, &text, 16u << 20, &why)) {
            f->message = "The NPU's operator report wasn't found, so Syntheon can't tell where the model ran";
            return false;
        }
        VitisReport r;
        if (!parseVitisReport(std::string_view(reinterpret_cast<const char *>(text.data()), text.size()), &r, &why)) {
            f->message = "The NPU's operator report couldn't be read: " + why;
            return false;
        }
        const std::string verdict = checkPlacement(r, int(getNumber(check, "vitis_ep_cpu", 0)), int(getNumber(check, "npu_subgraphs", 1)));
        if (!verdict.empty()) {
            f->message = verdict;
            return false;
        }
        return true;
    }

    void fillSynthetic()
    {
        // A fixed pattern (a simple linear congruential generator), the same bytes in every window and on every run.
        synthetic.assign(inputBytes, 0);
        std::uint32_t x = 0x9E3779B9u;
        const size_t es = elementSize(inputType);
        for (size_t i = 0; i + es <= inputBytes; i += es) {
            x = x * 1664525u + 1013904223u;
            const std::uint32_t r = x >> 8;
            if (inputType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                const float v = float(r & 0xFFFF) / 65536.0f;
                std::memcpy(&synthetic[i], &v, 4);
            } else if (inputType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                const std::uint16_t half = 0x3000 | std::uint16_t(r & 0x03FF);   // 0.125 .. 0.25
                std::memcpy(&synthetic[i], &half, 2);
            } else {
                std::memcpy(&synthetic[i], &r, es > 4 ? 4 : es);
            }
        }
    }

    bool describeModel(Failure *f)
    {
        size_t ni = 0, no = 0;
        ORT_TRY(api->SessionGetInputCount(session, &ni), f);
        ORT_TRY(api->SessionGetOutputCount(session, &no), f);
        if (ni != 1 || no < 1 || no > 8) {
            f->message = "the model doesn't have one input and 1 to 8 outputs";
            return false;
        }
        char *name = nullptr;
        ORT_TRY(api->SessionGetInputName(session, 0, allocator, &name), f);
        inputName = name;
        api->AllocatorFree(allocator, name);
        outputNames.clear();
        for (size_t i = 0; i < no; ++i) {
            char *o = nullptr;
            ORT_TRY(api->SessionGetOutputName(session, i, allocator, &o), f);
            outputNames.push_back(o);
            api->AllocatorFree(allocator, o);
        }
        OrtTypeInfo *ti = nullptr;
        ORT_TRY(api->SessionGetInputTypeInfo(session, 0, &ti), f);
        const OrtTensorTypeAndShapeInfo *si = nullptr;
        if (OrtStatus *s = api->CastTypeInfoToTensorInfo(ti, &si)) {
            api->ReleaseTypeInfo(ti);
            f->message = statusText(api, s);
            return false;
        }
        size_t rank = 0;
        api->GetTensorElementType(si, &inputType);
        api->GetDimensionsCount(si, &rank);
        inputDims.assign(rank, 0);
        api->GetDimensions(si, inputDims.data(), rank);
        api->ReleaseTypeInfo(ti);
        inputBytes = elementSize(inputType);
        for (int64_t &d : inputDims) {
            if (d < 1)
                d = 1;   // a dynamic batch is run as 1
            inputBytes *= size_t(d);
        }
        if (elementSize(inputType) == 0 || inputBytes == 0) {
            f->message = "the model's input type isn't supported";
            return false;
        }
        return true;
    }

    // One inference on `data` (inputBytes long). *outputs get the model's outputs: the caller releases them.
    bool runOnce(const std::uint8_t *data, std::vector<OrtValue *> *outputs, Failure *f)
    {
        OrtValue *in = nullptr;
        ORT_TRY(api->CreateTensorWithDataAsOrtValue(memory, const_cast<std::uint8_t *>(data), inputBytes, inputDims.data(),
                                                    inputDims.size(), inputType, &in), f);
        const char *inNames[1] = {inputName.c_str()};
        std::vector<const char *> outNames;
        for (const std::string &n : outputNames)
            outNames.push_back(n.c_str());
        outputs->assign(outputNames.size(), nullptr);
        OrtStatus *s = api->Run(session, nullptr, inNames, &in, 1, outNames.data(), outNames.size(), outputs->data());
        api->ReleaseValue(in);
        if (s) {
            f->message = "an inference failed on the NPU: " + statusText(api, s);
            return false;
        }
        return true;
    }

    void releaseAll(std::vector<OrtValue *> *v)
    {
        for (OrtValue *&o : *v) {
            if (o)
                api->ReleaseValue(o);
            o = nullptr;
        }
    }

    // A number tensor's values as floats and its shape. The Qualcomm ResNet ends in an unsigned 8-bit tensor (the quantized
    // logits), the detector in a float one; the order of the integers is the order of the numbers they stand for. False for
    // a type that isn't one of those (or a tensor that can't be read).
    bool numericTensor(OrtValue *v, std::vector<float> *values, std::vector<int64_t> *dims)
    {
        OrtTensorTypeAndShapeInfo *info = nullptr;
        if (OrtStatus *s = api->GetTensorTypeAndShape(v, &info)) {
            api->ReleaseStatus(s);
            return false;
        }
        ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
        api->GetTensorElementType(info, &type);
        size_t rank = 0, count = 0;
        api->GetDimensionsCount(info, &rank);
        dims->assign(rank, 0);
        api->GetDimensions(info, dims->data(), rank);
        api->GetTensorShapeElementCount(info, &count);
        api->ReleaseTensorTypeAndShapeInfo(info);
        void *p = nullptr;
        if (OrtStatus *s = api->GetTensorMutableData(v, &p)) {
            api->ReleaseStatus(s);
            return false;
        }
        values->resize(count);
        switch (type) {
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT:
            std::memcpy(values->data(), p, count * sizeof(float));
            return true;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8:
            for (size_t i = 0; i < count; ++i) (*values)[i] = float(static_cast<const std::uint8_t *>(p)[i]);
            return true;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8:
            for (size_t i = 0; i < count; ++i) (*values)[i] = float(static_cast<const std::int8_t *>(p)[i]);
            return true;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16:
            for (size_t i = 0; i < count; ++i) (*values)[i] = float(static_cast<const std::uint16_t *>(p)[i]);
            return true;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT16:
            for (size_t i = 0; i < count; ++i) (*values)[i] = float(static_cast<const std::int16_t *>(p)[i]);
            return true;
        default:
            return false;
        }
    }

    // Is the last inference's output a plausible one: a tensor of finite numbers (a type this doesn't read is only
    // required not to be missing)?
    bool outputsPlausible(const std::vector<OrtValue *> &outputs)
    {
        for (OrtValue *v : outputs) {
            if (!v)
                return false;
            std::vector<float> values;
            std::vector<int64_t> dims;
            if (numericTensor(v, &values, &dims)) {
                if (values.empty())
                    return false;
                for (float x : values)
                    if (!std::isfinite(x))
                        return false;
            }
        }
        return !outputs.empty();
    }

    bool knownAnswer(Failure *f)
    {
        std::vector<std::uint8_t> json;
        std::string why;
        if (!win::readFile(model.checkDir + SBP(SBSEP "check.json"), &json, 1u << 20, &why)) {
            f->message = "the pack's check file is missing: " + why;
            return false;
        }
        Object check;
        if (!parseJson(std::string_view(reinterpret_cast<const char *>(json.data()), json.size()), &check, &why)) {
            f->message = "the pack's check file isn't valid: " + why;
            return false;
        }
        std::vector<std::uint8_t> input;
        if (!win::readFile(model.checkDir + SBP(SBSEP "check-input.bin"), &input, kMaxCheckFile, &why)) {
            f->message = "the pack's check image is missing: " + why;
            return false;
        }
        if (input.size() != inputBytes) {
            f->message = "the pack's check image isn't the size this model takes";
            return false;
        }
        std::vector<OrtValue *> outputs;
        if (!runOnce(input.data(), &outputs, f))
            return false;
        std::string verdict;
        std::vector<float> values;
        std::vector<int64_t> dims;
        if (!numericTensor(outputs[0], &values, &dims)) {
            verdict = "the model's output isn't a number tensor this check reads";
        } else if (model.workload == "classify") {
            if (!has(check, "class"))
                verdict = "the check file has no class";
            else
                verdict = checkClassify(values.data(), values.size(), int(getNumber(check, "class", -1)));
        } else {
            const std::vector<double> *boxes = getNumbers(check, "boxes");
            std::vector<ExpectedBox> expected;
            std::vector<Detection> found;
            std::string problem;
            if (!boxes || !expectedBoxesFromNumbers(*boxes, &expected, &problem)) {
                verdict = problem.empty() ? "the check file has no boxes" : problem;
            } else if (dims.size() != 3 || dims[0] != 1) {
                verdict = "the detector's output isn't [1, channels, anchors]";
            } else {
                const bool channelFirst = dims[1] < dims[2];
                const size_t channels = size_t(channelFirst ? dims[1] : dims[2]);
                const size_t anchors = size_t(channelFirst ? dims[2] : dims[1]);
                if (!decodeYolo(values.data(), channels, anchors, channelFirst, &found, &problem))
                    verdict = problem;
                else
                    verdict = checkDetections(found, expected);
            }
        }
        releaseAll(&outputs);
        if (!verdict.empty()) {
            f->message = "The NPU gave a wrong answer on the check image: " + verdict;
            return false;
        }
        return true;
    }
};

OrtEngine::OrtEngine() : d(std::make_unique<Impl>()) {}

OrtEngine::~OrtEngine()
{
    d->releaseModel();
    if (d->env)
        d->api->ReleaseEnv(d->env);
    // The library stays loaded: ONNX Runtime and the provider don't survive a FreeLibrary reliably, and the process ends.
}

const std::string &OrtEngine::ortVersion() const { return d->ortVer; }
const std::string &OrtEngine::providerVersion() const { return d->providerVer; }

namespace {
// Shared by both paths: onnxruntime.dll by full path from the pinned folder, and an environment.
bool loadOrt(const win::Path &dir, win::Module *dll, const OrtApi **apiOut, OrtEnv **env, std::string *version, Failure *failure)
{
    win::allowDllFolder(dir);
    std::string why;
    *dll = win::loadLibrary(dir + SBP(SBSEP LIBFILE_ORT), &why);
    if (!*dll) {
        failure->message = why;
        return false;
    }
    using GetBase = const OrtApiBase *(ORT_API_CALL *)(void);
    const GetBase getBase = reinterpret_cast<GetBase>(win::symbol(*dll, "OrtGetApiBase"));
    if (!getBase) {
        failure->message = "the ONNX Runtime library has no OrtGetApiBase";
        return false;
    }
    const OrtApiBase *base = getBase();
    *apiOut = base ? base->GetApi(ORT_API_VERSION) : nullptr;
    if (!*apiOut) {
        failure->message = std::string("this ONNX Runtime (") + (base ? base->GetVersionString() : "?") + ") is older than the one Syntheon needs";
        return false;
    }
    *version = base->GetVersionString();
    if (OrtStatus *s = (*apiOut)->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "syntheon", env)) {
        failure->message = "CreateEnv: " + statusText(*apiOut, s);
        return false;
    }
    return true;
}
} // namespace

bool OrtEngine::initAmd(const win::Path &runtimeDir, const win::Path &vaipConfig, Failure *failure)
{
    d->amd = true;
    d->runtimeDir = runtimeDir;
    d->vaipConfig = vaipConfig;
#if defined(_WIN32)
    // Windows' package carries vaip_config.json and the provider reads it from RYZEN_AI_INSTALLATION_PATH. The Linux runtime has none in
    // the folder (the provider runs without one there), so nothing is checked for.
    if (!win::exists(vaipConfig)) {
        failure->message = "the Ryzen AI runtime has no vaip_config.json";
        return false;
    }
#endif
    if (!loadOrt(runtimeDir, &d->ortDll, &d->api, &d->env, &d->ortVer, failure))
        return false;
    if (OrtStatus *s = d->api->GetAllocatorWithDefaultOptions(&d->allocator)) {
        failure->message = statusText(d->api, s);
        return false;
    }
    return true;
}

bool OrtEngine::init(const win::Path &qnnDir, int expectedArch, Failure *failure)
{
    d->arch = expectedArch;
    if (!loadOrt(qnnDir, &d->ortDll, &d->api, &d->env, &d->ortVer, failure))
        return false;
    const OrtApi *api = d->api;
    if (OrtStatus *s = api->RegisterExecutionProviderLibrary(d->env, "QNNExecutionProvider", (qnnDir + SBP(SBSEP "onnxruntime_providers_qnn.dll")).c_str())) {
        failure->message = "the QNN provider didn't load: " + statusText(api, s);
        return false;
    }
    const OrtEpDevice *const *devices = nullptr;
    size_t count = 0;
    if (OrtStatus *s = api->GetEpDevices(d->env, &devices, &count)) {
        failure->message = "GetEpDevices: " + statusText(api, s);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (std::strcmp(api->EpDevice_EpName(devices[i]), "QNNExecutionProvider") != 0)
            continue;
        if (api->HardwareDevice_Type(api->EpDevice_Device(devices[i])) != OrtHardwareDeviceType_NPU)
            continue;
        d->npu = devices[i];
        if (const OrtKeyValuePairs *meta = api->EpDevice_EpMetadata(devices[i])) {
            const char *const *k = nullptr;
            const char *const *v = nullptr;
            size_t n = 0;
            api->GetKeyValuePairs(meta, &k, &v, &n);
            for (size_t j = 0; j < n; ++j)
                if (std::strcmp(k[j], "version") == 0)
                    d->providerVer = v[j];
        }
        break;
    }
    if (!d->npu) {
        failure->message = "The Qualcomm NPU wasn't found by the runtime";
        failure->notAvailable = true;
        return false;
    }
    if (OrtStatus *s = api->GetAllocatorWithDefaultOptions(&d->allocator)) {
        failure->message = statusText(api, s);
        return false;
    }
    return true;
}

bool OrtEngine::load(const Model &model, Failure *failure, const StopFlag &)
{
    d->releaseModel();
    d->model = model;
    const OrtApi *api = d->api;
    if (d->amd) {
        if (!d->loadAmd(failure))
            return false;
        if (OrtStatus *s = api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &d->memory)) {
            failure->message = statusText(api, s);
            return false;
        }
        if (!d->describeModel(failure))
            return false;
        d->fillSynthetic();
        return d->knownAnswer(failure);
    }
    if (!d->ensureCache(failure))
        return false;
    OrtSessionOptions *so = nullptr;
    if (!d->newOptions(&so, failure))
        return false;
    bool ok = d->appendEp(so, failure);
    if (ok) {
        if (OrtStatus *s = api->CreateSession(d->env, model.cachePath.c_str(), so, &d->session)) {
            failure->message = "the model didn't load on the NPU: " + statusText(api, s);
            ok = false;
        }
    }
    api->ReleaseSessionOptions(so);
    if (!ok)
        return false;
    if (OrtStatus *s = api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &d->memory)) {
        failure->message = statusText(api, s);
        return false;
    }
    if (!d->describeModel(failure))
        return false;
    d->fillSynthetic();
    return d->knownAnswer(failure);
}

bool OrtEngine::runWindow(double seconds, const StopFlag &stop, WindowResult *out, Failure *failure)
{
    *out = WindowResult{};
    if (!d->session) {
        failure->message = "no model is loaded";
        return false;
    }
    std::vector<OrtValue *> last;
    std::vector<OrtValue *> current;
    const double cpu0 = win::processCpuSeconds();
    const double start = win::nowSeconds();
    double now = start;
    while (now - start < seconds) {
        if (stop.load()) {
            out->stopped = true;
            break;
        }
        if (!d->runOnce(d->synthetic.data(), &current, failure)) {
            d->releaseAll(&last);
            return false;
        }
        ++out->units;
        d->releaseAll(&last);
        last.swap(current);
        now = win::nowSeconds();
    }
    out->seconds = now - start;
    const double cpu = win::processCpuSeconds() - cpu0;
    out->cpuCores = out->seconds > 0 ? cpu / out->seconds : 0.0;
    // The output is checked once, after the clock has stopped, as Intel's engine does.
    out->valid = (out->units > 0 && d->outputsPlausible(last)) ? out->units : 0;
    d->releaseAll(&last);
    return true;
}

} // namespace sb::npu::worker
