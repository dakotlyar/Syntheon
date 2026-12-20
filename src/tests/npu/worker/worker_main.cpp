// SPDX-License-Identifier: GPL-3.0-or-later
// syntheon-npu-worker: the NPU test's worker process (Phase 4d §5.1, §13; Phase 4e for AMD). Windows on ARM64 for Qualcomm and
// on x64 for AMD: init's `vendor` says which ("qualcomm" if absent).
//
// Syntheon starts it as a child (same token, same desktop session: GenieX needs that, §13.1) and talks to it over
// stdin/stdout, one JSON object per line, protocol lines marked "SYNNPU1 " (worker/protocol.h). Everything else on
// stdout is noise from the NPU driver, ONNX Runtime or GenieX and is the app's to log. The worker's own diagnostics go
// to stderr. Timing is inside the worker, so the pipe is never in a measured window.
//
//   parent -> worker   init    {runtime_dir, geniex_dir, llm_model, arch}   (AMD: {vendor:"amd", runtime_dir, llm_model})
//                      window  {workload, model, cache, check_dir, seconds}   (AMD: cache is the folder, plus cache_key; the LLM's
//                                                                              model is its folder)
//                      stop    {}                 (ends the window that is running, at the next inference)
//                      quit    {}
//   worker -> parent   ready   {ort_version, provider_version, geniex_version, arch, perf_request}
//                      result  {workload, units, seconds, valid, ttft_ms, cpu_cores, stopped}
//                      error   {message, na}      (na: the NPU test can't run here at all)
//
// Exit codes: 0 after quit, 1 after an init error (error sent first), 2 for a protocol or usage error, 3 if stdin
// closed. Anything else is a crash, and the parent reports its code.

#include "tests/npu/worker/amd_rules.h"
#include "tests/npu/worker/cache_rules.h"
#include "tests/npu/worker/engine_types.h"
#if defined(_WIN32)
#include "tests/npu/worker/geniex_engine.h"
#endif
#include "tests/npu/worker/oga_engine.h"
#include "tests/npu/worker/ort_engine.h"
#include "tests/npu/worker/protocol.h"
#include "tests/npu/worker/win_util.h"

#include <condition_variable>
#include <cstdio>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

using namespace sb::npu::worker;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitInit = 1;
constexpr int kExitProtocol = 2;
constexpr int kExitStdin = 3;

void emit(const Object &o)
{
    win::writeStdout(frameLine(encodeLine(o)));
}

void emitError(const std::string &message, bool notAvailable)
{
    Object o;
    o["ev"] = Value::ofString("error");
    o["message"] = Value::ofString(message);
    o["na"] = Value::ofBool(notAvailable);
    emit(o);
}

struct Queue {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Object> items;
    bool eof = false;
    bool bad = false;   // a line that isn't a command
};

// Reads commands. `stop` takes effect at once; every other command clears it first, so a Stop that arrives while a
// window is running ends that window, and one that arrives between windows isn't carried into the next.
void readerThread(Queue *q, StopFlag *stop)
{
    std::string line;
    while (std::getline(std::cin, line)) {
        const ParsedLine p = parseLine(line);
        if (p.kind == LineKind::Noise && line.empty())
            continue;
        std::lock_guard<std::mutex> lock(q->mutex);
        if (p.kind != LineKind::Message || !has(p.message, "cmd") || line.size() > kMaxLine) {
            q->bad = true;
            q->cv.notify_all();
            return;
        }
        if (getString(p.message, "cmd") == "stop") {
            stop->store(true);
            continue;
        }
        stop->store(false);
        q->items.push_back(p.message);
        q->cv.notify_all();
    }
    std::lock_guard<std::mutex> lock(q->mutex);
    q->eof = true;
    stop->store(true);   // the parent is gone: end any window at once
    q->cv.notify_all();
}

class Worker
{
public:
    explicit Worker(StopFlag *stop) : m_stop(stop) {}

    // Returns false when the loop should end, with *exitCode.
    bool handle(const Object &cmd, int *exitCode)
    {
        const std::string name = getString(cmd, "cmd");
        if (name == "quit") {
            *exitCode = kExitOk;
            return false;
        }
        if (name == "init")
            return init(cmd, exitCode);
        if (name == "window") {
            window(cmd);
            return true;
        }
        emitError("unknown command: " + name, false);
        *exitCode = kExitProtocol;
        return false;
    }

private:
    bool init(const Object &cmd, int *exitCode)
    {
        if (getString(cmd, "vendor", "qualcomm") == "amd")
            return initAmd(cmd, exitCode);
#if defined(_WIN32)
        return initQualcomm(cmd, exitCode);
#else
        emitError("only AMD NPUs are tested on Linux", false);
        *exitCode = kExitProtocol;
        return false;
#endif
    }

#if defined(_WIN32)
    bool initQualcomm(const Object &cmd, int *exitCode)
    {
        Failure f;
        // GenieX opens the NPU only for a process with the interactive desktop's token (or an administrator's, S3). Before
        // anything runs: not from a service, a scheduled task or a remote shell (§13.1).
        if (!win::hasInteractiveOrAdminToken()) {
            emitError("The Qualcomm NPU can only be tested from a signed-in desktop session, not a remote shell, service or scheduled task.", true);
            *exitCode = kExitInit;
            return false;
        }
        const win::Path qnnDir = win::widen(getString(cmd, "runtime_dir"));
        const win::Path genieDir = win::widen(getString(cmd, "geniex_dir"));
        const std::string llmModel = getString(cmd, "llm_model");
        const int arch = int(getNumber(cmd, "arch", -1));
        if (!win::isAbsolute(qnnDir) || arch < 0) {
            emitError("the worker was started without a runtime folder or a chip generation", false);
            *exitCode = kExitProtocol;
            return false;
        }
        const PerfRequest perf = perfRequestForArch(arch);
        if (!m_ort.init(qnnDir, arch, &f)) {
            emitError(f.message, f.notAvailable);
            *exitCode = kExitInit;
            return false;
        }
        // The LLM is opened once now and closed again (about a second): if the NPU can't be opened for it, the whole NPU test
        // is N/A before any image window runs. Never the CPU, never the default device (§13.1). With no model named, the
        // caller only wants the image models (the setup's "does the NPU respond" check) and GenieX isn't loaded.
        if (!llmModel.empty()) {
            if (!win::isAbsolute(genieDir)) {
                emitError("the worker was started without GenieX's folder", false);
                *exitCode = kExitProtocol;
                return false;
            }
            // GenieX is always loaded (so a PC without it is N/A at once). The step that asks the NPU for its top state
            // (§15.3) is the per-architecture table's: v81 opens and closes a session now, in burst, before any image window;
            // v73 and an unknown chip do nothing more than ORT's burst. A failed step is the NPU test being N/A, never a
            // slower run.
            if (!m_genie.load(genieDir, &f)) {
                emitError(f.message, f.notAvailable);
                *exitCode = kExitInit;
                return false;
            }
            if (perf.topStateStep) {
                if (!m_genie.create(llmModel, &f)) {
                    emitError("The NPU couldn't be asked for its top speed: " + f.message, f.notAvailable);
                    *exitCode = kExitInit;
                    return false;
                }
                m_genie.destroy();
            }
            m_haveGenie = true;
        }
        Object ready;
        ready["ev"] = Value::ofString("ready");
        ready["ort_version"] = Value::ofString(m_ort.ortVersion());
        ready["provider_version"] = Value::ofString(m_ort.providerVersion());
        ready["geniex_version"] = Value::ofString(m_genie.version());
        ready["arch"] = Value::ofNumber(arch);
        ready["perf_request"] = Value::ofString(perf.id);
        emit(ready);
        m_ready = true;
        return true;
    }

#endif // _WIN32

    bool initAmd(const Object &cmd, int *exitCode)
    {
        Failure f;
        const win::Path dir = win::widen(getString(cmd, "runtime_dir"));
        const std::string llmModel = getString(cmd, "llm_model");
        if (!win::isAbsolute(dir)) {
            emitError("the worker was started without a runtime folder", false);
            *exitCode = kExitProtocol;
            return false;
        }
        // The provider finds its files from this variable: only Syntheon's pinned folder, never another Ryzen AI install. The
        // report file is where the provider writes its operator counts (into the cache folder, with enable_cache_file_io_in_mem=0).
        win::setEnv("RYZEN_AI_INSTALLATION_PATH", dir);
        win::setEnv("XLNX_ONNX_EP_REPORT_FILE", win::widen("vitisai_ep_report.json"));
#if !defined(_WIN32)
        // Linux: XRT finds its own files from XILINX_XRT (the pinned xrt folder next to the engine's); without it the NPU part of the
        // model never runs and the CPU part fails on a missing tensor.
        win::setEnv("XILINX_XRT", dir + SBP(SBSEP "..") + SBP(SBSEP "xrt"));
#endif
        // The Ryzen AI provider library is looked for from the working folder (Linux: relative to it, not to the GenAI library), so the
        // worker works from the runtime's own folder, never from where Syntheon was started.
        if (!win::changeFolder(dir)) {
            emitError("couldn't work from the runtime's folder", false);
            *exitCode = kExitInit;
            return false;
        }
#if !defined(_WIN32)
        // Linux: the NPU maps its buffers into locked memory. Below the floor the classifier fails and the LLM hangs without a message, so
        // nothing is opened: the app has already asked for the limit to be raised (the guided step), this is the last line.
        {
            rlimit lim{};
            const std::uint64_t soft = getrlimit(RLIMIT_MEMLOCK, &lim) == 0 && lim.rlim_cur != RLIM_INFINITY ? std::uint64_t(lim.rlim_cur) : ~std::uint64_t(0);
            const std::string problem = checkMemlock(soft, !llmModel.empty());
            if (!problem.empty()) {
                emitError(problem, true);
                *exitCode = kExitInit;
                return false;
            }
        }
#endif
        m_amd = true;
        if (!m_ort.initAmd(dir, dir + SBP(SBSEP "vaip_config.json"), &f)) {
            emitError(f.message, f.notAvailable);
            *exitCode = kExitInit;
            return false;
        }
        // The LLM is opened once now and closed again (about two seconds): if the NPU can't be opened for it, the test is N/A
        // before any window runs. With no model named, the caller only wants the image model (the setup's check).
        if (!llmModel.empty()) {
            // The model's zero-byte files must be in its folder: the runtime crashes (0xC0000409) opening the folder without them,
            // so a copy that lacks one is an error here, not a crash. Each is a plain relative name.
            const win::Path llmDir = win::widen(llmModel);
            const std::string required = getString(cmd, "llm_required");
            std::size_t from = 0;
            while (from <= required.size() && !required.empty()) {
                std::size_t bar = required.find('|', from);
                if (bar == std::string::npos)
                    bar = required.size();
                const std::string name = required.substr(from, bar - from);
                from = bar + 1;
                const win::Path rel = win::widen(name);
                if (name.empty() || name.find("..") != std::string::npos || name.find('\\') != std::string::npos || name[0] == '/' || name.find(':') != std::string::npos
                    || !win::isAbsolute(llmDir) || !win::exists(llmDir + SBP(SBSEP) + rel)) {
                    emitError("The AMD LLM model's copy is missing a file it needs (" + name + ")", false);
                    *exitCode = kExitInit;
                    return false;
                }
            }
            if (!m_oga.load(dir, &f) || !m_oga.create(llmModel, &f)) {
                emitError(f.message, f.notAvailable);
                *exitCode = kExitInit;
                return false;
            }
            m_oga.destroy();
            m_haveLlm = true;
        }
        Object ready;
        ready["ev"] = Value::ofString("ready");
        ready["ort_version"] = Value::ofString(m_ort.ortVersion());
        ready["provider_version"] = Value::ofString("");
        ready["geniex_version"] = Value::ofString("");
        ready["arch"] = Value::ofNumber(0);
        ready["perf_request"] = Value::ofString("");
        emit(ready);
        m_ready = true;
        return true;
    }

    // The tokens a pack's LLM check file lists: false and an Error sent when it isn't there or isn't valid.
    bool readLlmCheck(const win::Path &checkDir, std::vector<std::int32_t> *expected)
    {
        std::vector<std::uint8_t> json;
        std::string why;
        Object check;
        const std::vector<double> *tokens = nullptr;
        if (!win::isAbsolute(checkDir) || !win::readFile(checkDir + SBP(SBSEP "check.json"), &json, 1u << 20, &why)
            || !parseJson(std::string_view(reinterpret_cast<const char *>(json.data()), json.size()), &check, &why)
            || !(tokens = getNumbers(check, "tokens"))) {
            emitError("the pack's LLM check file is missing or isn't valid", false);
            return false;
        }
        for (double t : *tokens)
            expected->push_back(std::int32_t(t));
        return true;
    }

    void window(const Object &cmd)
    {
        if (!m_ready) {
            emitError("a window was asked for before init", false);
            return;
        }
        const std::string workload = getString(cmd, "workload");
        const double seconds = getNumber(cmd, "seconds", 5.0);
        if (!(seconds > 0.0 && seconds <= 60.0)) {
            emitError("the window length is out of range", false);
            return;
        }
        Failure f;
        WindowResult r;
        bool ok = false;
        if (workload == "classify" || workload == "detect") {
            const std::string key = workload + "|" + getString(cmd, "model") + "|" + getString(cmd, "cache") + "|" + getString(cmd, "cache_key");
            if (key != m_loadedKey) {
                m_loadedKey.clear();
                OrtEngine::Model m;
                m.workload = workload;
                m.modelPath = win::widen(getString(cmd, "model"));
                m.cachePath = win::widen(getString(cmd, "cache"));
                m.checkDir = win::widen(getString(cmd, "check_dir"));
                m.cacheKey = getString(cmd, "cache_key");
                if (m_amd && m.cacheKey.empty()) {
                    emitError("the AMD model's cache key is missing", false);
                    return;
                }
                if (!win::isAbsolute(m.modelPath) || !win::isAbsolute(m.cachePath) || !win::isAbsolute(m.checkDir)) {
                    emitError("the model, cache and check paths must be absolute", false);
                    return;
                }
                if (!m_ort.load(m, &f, *m_stop)) {
                    emitError(f.message, f.notAvailable);
                    return;
                }
                m_loadedKey = key;
            }
            ok = m_ort.runWindow(seconds, *m_stop, &r, &f);
        } else if (workload == "llm" && m_amd) {
            if (!m_haveLlm) {
                emitError("the LLM wasn't opened at init", false);
                return;
            }
            if (!m_oga.created()) {
                if (!m_oga.create(getString(cmd, "model"), &f)) {
                    emitError(f.message, f.notAvailable);
                    return;
                }
                // The first LLM window of the test: the known answer first, then the windows.
                std::vector<std::int32_t> expected;
                if (!readLlmCheck(win::widen(getString(cmd, "check_dir")), &expected)) {
                    m_oga.destroy();
                    return;
                }
                if (!m_oga.knownAnswer(expected, &f)) {
                    emitError(f.message, false);
                    m_oga.destroy();
                    return;
                }
            }
            ok = m_oga.runWindow(seconds, *m_stop, &r, &f);
#if defined(_WIN32)
        } else if (workload == "llm") {
            if (!m_haveGenie) {
                emitError("the LLM wasn't opened at init", false);
                return;
            }
            if (!m_genie.created()) {
                if (!m_genie.create(getString(cmd, "model"), &f)) {
                    emitError(f.message, f.notAvailable);
                    return;
                }
                // The first LLM window of the test: the known answer first, then the windows.
                const win::Path checkDir = win::widen(getString(cmd, "check_dir"));
                std::vector<std::uint8_t> json;
                std::string why;
                Object check;
                const std::vector<double> *tokens = nullptr;
                if (!win::isAbsolute(checkDir) || !win::readFile(checkDir + SBP(SBSEP "check.json"), &json, 1u << 20, &why)
                    || !parseJson(std::string_view(reinterpret_cast<const char *>(json.data()), json.size()), &check, &why)
                    || !(tokens = getNumbers(check, "tokens"))) {
                    emitError("the pack's LLM check file is missing or isn't valid", false);
                    m_genie.destroy();
                    return;
                }
                std::vector<std::int32_t> expected;
                for (double t : *tokens)
                    expected.push_back(std::int32_t(t));
                if (!m_genie.knownAnswer(expected, &f)) {
                    emitError(f.message, false);
                    m_genie.destroy();
                    return;
                }
            }
            ok = m_genie.runWindow(seconds, *m_stop, &r, &f);
#endif
        } else {
            emitError("unknown workload: " + workload, false);
            return;
        }
        if (!ok) {
            emitError(f.message, f.notAvailable);
            return;
        }
        Object o;
        o["ev"] = Value::ofString("result");
        o["workload"] = Value::ofString(workload);
        o["units"] = Value::ofNumber(double(r.units));
        o["seconds"] = Value::ofNumber(r.seconds);
        o["valid"] = Value::ofNumber(double(r.valid));
        o["ttft_ms"] = Value::ofNumber(r.ttftMs);
        o["cpu_cores"] = Value::ofNumber(r.cpuCores);
        o["stopped"] = Value::ofBool(r.stopped);
        emit(o);
    }

    StopFlag *m_stop;
    OrtEngine m_ort;
#if defined(_WIN32)
    GenieEngine m_genie;
#endif
    OgaEngine m_oga;
    bool m_ready = false;
#if defined(_WIN32)
    bool m_haveGenie = false;
#endif
    bool m_amd = false;
    bool m_haveLlm = false;
    std::string m_loadedKey;
};

} // namespace

int main(int argc, char **)
{
#if defined(_WIN32)
    // A crash must end the process at once with its code, not wait on a dialog nobody sees.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    // Libraries are looked for in System32 and the folders added with AddDllDirectory (the runtime's), never the current
    // folder or PATH.
    SetDllDirectoryW(L"");
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#endif

    if (argc != 1) {
        std::fprintf(stderr, "syntheon-npu-worker: started by Syntheon; takes no arguments\n");
        return kExitProtocol;
    }

    StopFlag stop{false};
    Queue queue;
    std::thread reader(readerThread, &queue, &stop);
    reader.detach();

    Worker worker(&stop);
    int code = kExitOk;
    for (;;) {
        Object cmd;
        {
            std::unique_lock<std::mutex> lock(queue.mutex);
            queue.cv.wait(lock, [&] { return !queue.items.empty() || queue.eof || queue.bad; });
            if (queue.bad) {
                emitError("a line that isn't a command arrived", false);
                code = kExitProtocol;
                break;
            }
            if (queue.items.empty()) {
                code = kExitStdin;
                break;
            }
            cmd = std::move(queue.items.front());
            queue.items.pop_front();
        }
        if (!worker.handle(cmd, &code))
            break;
    }
    std::fflush(stdout);
    std::fflush(stderr);
    // Skip static destructors AND the libraries' detach code, which would run vendor code (an unloaded plugin, a driver thread): the
    // process ends here. ExitProcess (what _Exit calls) still runs every loaded DLL's detach, and ORT GenAI's crashes the process with
    // 0xC0000409 after the LLM has been used, turning a finished run's exit code into a failure. TerminateProcess runs none of it.
    // (Linux: the process hangs at exit after the LLM instead; _exit ends it at once.)
    win::endProcess(code);
}
