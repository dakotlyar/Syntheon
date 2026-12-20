// SPDX-License-Identifier: GPL-3.0-or-later
// A fake syntheon-npu-worker for tst_npu_qualcomm_engine: it speaks the worker's line protocol (src/tests/npu/worker/protocol.h),
// or a planted defect. No Qt, no NPU.
//   fake-npuworker <mode>
//     ok            ready; every window gets a fixed result and (when a cache path is given) the cache file is written, as a
//                   compile would. Noise lines, as the NPU driver prints them, are mixed in before and after each line.
//     noisy         like ok, with 300 noise lines before each answer
//     truncated     ready, then a window answer cut off in the middle of its JSON (newline-ended)
//     truncated-eof ready, then a window answer cut off with no newline, and the worker ends
//     garbage       ready, then a line with the prefix that isn't JSON at all
//     unknown       ready, then an event nobody asked for
//     exit3         ready, then exit code 3 at the first window
//     crash         ready, then an abnormal end at the first window (abort)
//     init-na       an error event with na true at init, exit code 1
//     init-fail     an error event with na false at init, exit code 1
//     partial       like ok, but the driver's text before each answer is left without its newline (the worker's leading newline ends it)
//     slow-init     init is never answered and Stop is ignored (the app must kill it)
//     slow          ready; a window runs until `stop` arrives, then answers with stopped true and a short span
//     ignore-stop   ready; a window never answers and `stop` is ignored (the app must kill it)
// FAKE_NPU_LOG=<file>: every command received is appended as "<cmd> <workload>".
// FAKE_NPU_PATHS=<file>: the model, check_dir and llm_model paths of init and window commands are appended, one "key=value" a line.
// FAKE_NPU_CWD=<file>: the worker's working folder is written to it at init.
#include "tests/npu/worker/protocol.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

using namespace sb::npu::worker;

namespace {

std::mutex g_out;
void put(const std::string &line)
{
    std::lock_guard<std::mutex> l(g_out);
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}
// As the real worker writes a protocol line: framed, so it starts a line of its own even after unfinished driver text.
void emit(const Object &o)
{
    std::lock_guard<std::mutex> l(g_out);
    const std::string text = frameLine(encodeLine(o));
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}
void noise(int n = 2)
{
    for (int i = 0; i < n; ++i)
        put("Error sending IOCTL to KMDF driver. Err: 0x5 (access denied) " + std::to_string(i));
}

Object ev(const char *name)
{
    Object o;
    o["ev"] = Value::ofString(name);
    return o;
}

void logCommand(const Object &cmd)
{
    if (const char *path = std::getenv("FAKE_NPU_LOG")) {
        std::ofstream f(path, std::ios::app);
        f << getString(cmd, "cmd") << ' ' << getString(cmd, "workload") << '\n';
    }
}

std::mutex g_mutex;
std::condition_variable g_cv;
std::deque<Object> g_cmds;
std::atomic<bool> g_stop{false};
bool g_eof = false;

void reader()
{
    std::string line;
    while (std::getline(std::cin, line)) {
        const ParsedLine p = parseLine(line);
        if (p.kind != LineKind::Message)
            continue;
        logCommand(p.message);
        if (getString(p.message, "cmd") == "stop") {
            g_stop = true;
            g_cv.notify_all();
            continue;
        }
        std::lock_guard<std::mutex> l(g_mutex);
        g_cmds.push_back(p.message);
        g_cv.notify_all();
    }
    std::lock_guard<std::mutex> l(g_mutex);
    g_eof = true;
    g_cv.notify_all();
}

void touch(const std::string &path)
{
    std::ofstream f(path, std::ios::binary);
    f << "fake compile cache";
}

// The reader thread sits in a blocking read of stdin, holding stdio's lock on it: a normal exit would wait for that lock for ever.
[[noreturn]] void finish(int code)
{
    std::fflush(stdout);
    std::_Exit(code);
}

} // namespace

int main(int argc, char **argv)
{
    const std::string mode = argc > 1 ? argv[1] : "ok";
    std::thread(reader).detach();
    for (;;) {
        Object cmd;
        {
            std::unique_lock<std::mutex> l(g_mutex);
            g_cv.wait(l, [] { return !g_cmds.empty() || g_eof; });
            if (g_cmds.empty())
                finish(3);
            cmd = g_cmds.front();
            g_cmds.pop_front();
        }
        const std::string name = getString(cmd, "cmd");
        if (name == "quit")
            finish(0);
        if (name == "init") {
            if (const char *p = std::getenv("FAKE_NPU_CWD"))
                std::ofstream(p) << std::filesystem::current_path().string();
            if (const char *p = std::getenv("FAKE_NPU_PATHS")) {
                std::ofstream f(p, std::ios::app);
                f << "llm_model=" << getString(cmd, "llm_model") << '\n';
                if (!getString(cmd, "llm_required").empty())
                    f << "llm_required=" << getString(cmd, "llm_required") << '\n';
            }
            if (mode == "slow-init")
                std::this_thread::sleep_for(std::chrono::seconds(30));
            noise();
            if (mode == "init-na" || mode == "init-fail") {
                Object e = ev("error");
                e["message"] = Value::ofString("The Qualcomm NPU can only be tested from a signed-in desktop session, not a remote shell, service or scheduled task.");
                e["na"] = Value::ofBool(mode == "init-na");
                emit(e);
                finish(1);
            }
            Object r = ev("ready");
            r["ort_version"] = Value::ofString("1.30.0");
            r["provider_version"] = Value::ofString("2.9.0");
            r["arch"] = Value::ofNumber(getNumber(cmd, "arch"));
            r["perf_request"] = Value::ofString(getNumber(cmd, "arch") == 81 ? "qualcomm:v81-genie-vote" : "qualcomm:v73-burst");
            emit(r);
            noise(1);
            continue;
        }
        if (name != "window")
            finish(2);
        const std::string workload = getString(cmd, "workload");
        if (const char *p = std::getenv("FAKE_NPU_PATHS")) {
            std::ofstream f(p, std::ios::app);
            f << "model=" << getString(cmd, "model") << '\n' << "check_dir=" << getString(cmd, "check_dir") << '\n';
        }
        g_stop = false;
        if (mode == "exit3")
            finish(3);
        if (mode == "crash")
            std::abort();
        if (mode == "truncated") {
            put("SYNNPU1 {\"ev\":\"result\",\"units\":12");
            std::this_thread::sleep_for(std::chrono::seconds(30));
            finish(0);
        }
        if (mode == "truncated-eof") {
            std::fputs("SYNNPU1 {\"ev\":\"result\",\"un", stdout);
            std::fflush(stdout);
            finish(0);
        }
        if (mode == "garbage") {
            put("SYNNPU1 this is not json");
            std::this_thread::sleep_for(std::chrono::seconds(30));
            finish(0);
        }
        if (mode == "unknown") {
            emit(ev("wat"));
            continue;
        }
        if (mode == "ignore-stop") {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            finish(0);
        }
        if (mode == "slow") {
            {
                std::unique_lock<std::mutex> l(g_mutex);
                g_cv.wait_for(l, std::chrono::seconds(20), [] { return g_stop.load(); });
            }
            Object r = ev("result");
            r["workload"] = Value::ofString(workload);
            r["units"] = Value::ofNumber(10);
            r["seconds"] = Value::ofNumber(0.2);
            r["valid"] = Value::ofNumber(10);
            r["stopped"] = Value::ofBool(true);
            emit(r);
            continue;
        }
        // ok / noisy / partial
        if (mode == "partial") {
            std::lock_guard<std::mutex> l(g_out);
            std::fputs("Error sending IOCTL to KMDF driver. Err: 0x5 (unfinished", stdout);
            std::fflush(stdout);
        } else if (mode == "noisy")
            noise(300);
        else
            noise(2);
        if (!getString(cmd, "cache").empty())
            touch(getString(cmd, "cache"));
        Object r = ev("result");
        r["workload"] = Value::ofString(workload);
        const double units = workload == "classify" ? 2500 : workload == "detect" ? 1300 : 380;
        r["units"] = Value::ofNumber(units);
        r["seconds"] = Value::ofNumber(workload == "llm" ? 4.97 : 5.0);
        r["valid"] = Value::ofNumber(units);
        r["ttft_ms"] = Value::ofNumber(workload == "llm" ? 35.1 : 0.0);
        r["cpu_cores"] = Value::ofNumber(1.0);
        r["stopped"] = Value::ofBool(false);
        emit(r);
        noise(1);
        // A line that mentions the prefix but doesn't start with it is driver text, not protocol.
        put("note: SYNNPU1 {\"ev\":\"error\"} printed by a driver in the middle of a line");
    }
}
