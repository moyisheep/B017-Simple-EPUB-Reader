// DiagChannel.cpp — 命名管道诊断通道实现（Windows 命名管道；其它平台明确报「未实现」）。
#include "DiagChannel.h"

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace diag {

Reply Reply::success(std::string body)
{
    Reply r;
    r.ok = true;
    r.text = std::move(body);
    return r;
}

Reply Reply::error(std::string reason)
{
    Reply r;
    r.ok = false;
    r.text = reason.empty() ? std::string("失败（原因未填写）") : std::move(reason);
    return r;
}

// ---------------------------------------------------------------- Registry

bool Registry::add(const std::string& name, Handler handler, const char* where)
{
    const std::string site = where ? where : "?";
    for (const Entry& e : m_entries) {
        if (e.name != name) continue;
        if (m_duplicate.empty()) {
            m_duplicate = "命令重名 " + name + "；已注册：" + e.where + "，重复注册：" + site;
        }
        return false;
    }
    Entry entry;
    entry.name = name;
    entry.handler = std::move(handler);
    entry.where = site;
    m_entries.push_back(std::move(entry));
    return true;
}

bool Registry::has(const std::string& name) const
{
    for (const Entry& e : m_entries) {
        if (e.name == name) return true;
    }
    return false;
}

std::vector<std::string> Registry::names() const
{
    std::vector<std::string> out;
    out.reserve(m_entries.size());
    for (const Entry& e : m_entries) out.push_back(e.name);
    std::sort(out.begin(), out.end());
    return out;
}

void Registry::finalize(const char* where, const char* log_dir) const
{
    if (m_duplicate.empty()) return;
    char line[1024];
    std::snprintf(line, sizeof(line), "[diag] 启动断言失败（%s）：%s\n",
                  where ? where : "?", m_duplicate.c_str());
    std::fputs(line, stderr);
    std::fflush(stderr);
    // app_wx 是 GUI 子系统：无人值守脚本拿不到控制台时，这条断言必须落在文件里。
    if (log_dir && *log_dir) {
        std::string path = log_dir;
        if (path.back() != '/' && path.back() != '\\') path += '/';
        path += "diag_startup_error.txt";
        std::ofstream out(path, std::ios::app);
        out << line;
    }
    std::abort();
}

namespace {

// 未知命令的提示：按编辑距离挑最接近的一条（命令行手误不该只回「失败」）。
std::size_t edit_distance(const std::string& a, const std::string& b)
{
    std::vector<std::size_t> prev(b.size() + 1), cur(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = j;
    for (std::size_t i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        prev.swap(cur);
    }
    return prev[b.size()];
}

std::string closest_name(const std::vector<std::string>& names, const std::string& want)
{
    std::string best;
    std::size_t best_cost = std::size_t(-1);
    for (const std::string& name : names) {
        const std::size_t cost = edit_distance(name, want);
        if (cost < best_cost) {
            best_cost = cost;
            best = name;
        }
    }
    return best;
}

} // namespace

Reply Registry::invoke(const std::string& name, const std::vector<std::string>& args) const
{
    for (const Entry& e : m_entries) {
        if (e.name != name) continue;
        if (!e.handler) return Reply::error("命令 " + name + " 注册了空处理器（注册点 " + e.where + "）");
        return e.handler(args);
    }
    std::string reason = "未知命令：" + (name.empty() ? std::string("<空>") : name);
    if (!m_entries.empty()) reason += "；最接近的是 " + closest_name(names(), name);
    reason += "；本通道共 " + std::to_string(m_entries.size()) + " 条命令";
    return Reply::error(reason);
}

Registry& registry()
{
    static Registry instance;
    return instance;
}

// ---------------------------------------------------------------- Channel

namespace {

struct Pending {
    std::string id;
    std::string command;
    std::vector<std::string> args;
    bool done = false;
    Reply reply;
};

std::mutex g_queueMutex;
std::condition_variable g_queueCv;
std::deque<std::shared_ptr<Pending>> g_queue;

std::mutex g_gateMutex;
std::string g_gate;

std::atomic<bool> g_stop{false};

constexpr int kReplyTimeoutMs = 15000;

std::vector<std::string> split_spaces(const std::string& line)
{
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (at < line.size()) {
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
        const std::size_t start = at;
        while (at < line.size() && line[at] != ' ' && line[at] != '\t') ++at;
        if (at > start) parts.push_back(line.substr(start, at - start));
    }
    return parts;
}

#if defined(_WIN32)

// 带缓冲的按行读取：请求是行分隔文本，一次 ReadFile 可能拿到任意切分。
struct PipeReader {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::string buf;

    bool read_line(std::string& out)
    {
        for (;;) {
            const std::size_t at = buf.find('\n');
            if (at != std::string::npos) {
                out = buf.substr(0, at);
                buf.erase(0, at + 1);
                if (!out.empty() && out.back() == '\r') out.pop_back();
                return true;
            }
            char chunk[4096];
            DWORD got = 0;
            if (!ReadFile(pipe, chunk, static_cast<DWORD>(sizeof(chunk)), &got, nullptr)) return false;
            if (got == 0) return false;
            buf.append(chunk, got);
        }
    }
};

bool pipe_write(HANDLE pipe, const std::string& text)
{
    std::size_t sent = 0;
    while (sent < text.size()) {
        DWORD wrote = 0;
        if (!WriteFile(pipe, text.data() + sent,
                       static_cast<DWORD>(text.size() - sent), &wrote, nullptr)) {
            return false;
        }
        if (wrote == 0) return false;
        sent += wrote;
    }
    return true;
}

void write_reply(HANDLE pipe, const std::string& id, const Reply& reply)
{
    if (reply.ok) {
        std::string text = reply.text;
        if (!text.empty() && text.back() == '\n') text.pop_back();
        std::size_t lines = 0;
        if (!text.empty()) lines = 1 + static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
        pipe_write(pipe, id + " ok " + std::to_string(lines) + "\n" + text + "\n");
        return;
    }
    std::string reason = reply.text.empty() ? std::string("失败（原因未填写）") : reply.text;
    for (char& c : reason) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    pipe_write(pipe, id + " err " + reason + "\n");
}

void serve_client(HANDLE pipe)
{
    PipeReader reader;
    reader.pipe = pipe;
    std::string header;
    if (!reader.read_line(header)) return;
    const std::vector<std::string> parts = split_spaces(header);
    if (parts.size() < 2) {
        write_reply(pipe, parts.empty() ? std::string("0") : parts[0],
                    Reply::error("请求头格式错误：应为 \"<id> <命令> <参数个数>\"，收到 \"" + header + "\""));
        return;
    }
    const std::string id = parts[0];
    const std::string command = parts[1];
    int arg_count = 0;
    if (parts.size() >= 3) {
        arg_count = std::atoi(parts[2].c_str());
        if (arg_count < 0) arg_count = 0;
        if (arg_count > 64) {
            write_reply(pipe, id, Reply::error("参数个数 " + parts[2] + " 超出上限 64"));
            return;
        }
    }
    auto job = std::make_shared<Pending>();
    job->id = id;
    job->command = command;
    job->args.reserve(static_cast<std::size_t>(arg_count));
    for (int i = 0; i < arg_count; ++i) {
        std::string arg;
        if (!reader.read_line(arg)) {
            write_reply(pipe, id, Reply::error("请求被截断：声明了 " + std::to_string(arg_count) +
                                               " 个参数，只收到 " + std::to_string(i) + " 个"));
            return;
        }
        job->args.push_back(arg);
    }
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        g_queue.push_back(job);
    }
    g_queueCv.notify_all();

    Reply reply;
    bool done = false;
    {
        std::unique_lock<std::mutex> lock(g_queueMutex);
        done = g_queueCv.wait_for(lock, std::chrono::milliseconds(kReplyTimeoutMs),
                                  [&job] { return job->done; });
        if (done) reply = job->reply;
    }
    if (!done) {
        reply = Reply::error("命令 " + command + " 在 " + std::to_string(kReplyTimeoutMs) +
                             " ms 内没有被执行：UI 线程没有在跑诊断泵（窗口是否还没创建？）");
        std::lock_guard<std::mutex> lock(g_queueMutex);
        for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
            if (it->get() == job.get()) {
                g_queue.erase(it);
                break;
            }
        }
    }
    write_reply(pipe, id, reply);
}

void serve_loop(std::string pipe_name)
{
    for (;;) {
        HANDLE pipe = CreateNamedPipeA(pipe_name.c_str(), PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       PIPE_UNLIMITED_INSTANCES, 64 * 1024, 64 * 1024, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            std::fprintf(stderr, "[diag] 创建命名管道 %s 失败（GetLastError=%lu）\n",
                         pipe_name.c_str(), static_cast<unsigned long>(GetLastError()));
            std::fflush(stderr);
            return;
        }
        const BOOL connected = ConnectNamedPipe(pipe, nullptr);
        if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe);
            if (g_stop.load()) return;
            continue;
        }
        serve_client(pipe);
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        if (g_stop.load()) return;
    }
}

#endif // _WIN32

} // namespace

std::string Channel::default_name()
{
#if defined(_WIN32)
    return std::string("\\\\.\\pipe\\simplereader-diag-") +
           std::to_string(static_cast<unsigned long>(GetCurrentProcessId()));
#else
    return std::string("simplereader-diag");
#endif
}

std::string Channel::start(const std::string& pipe_name)
{
#if defined(_WIN32)
    if (pipe_name.empty()) return std::string();
    m_pipe = pipe_name;
    g_stop.store(false);
    std::thread worker(serve_loop, pipe_name);
    worker.detach();
    return pipe_name;
#else
    // 未实现必须留痕：静默不启动会让调用方以为通道存在。
    std::fprintf(stderr, "[diag] 命名管道通道未在其他平台实现（Linux 暂不构建）：%s 未启动\n",
                 pipe_name.c_str());
    std::fflush(stderr);
    return std::string();
#endif
}

void Channel::stop()
{
    if (m_pipe.empty()) return;
    g_stop.store(true);
#if defined(_WIN32)
    // 打一次自己的管道把阻塞在 ConnectNamedPipe 的服务线程唤醒。
    HANDLE poke = CreateFileA(m_pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (poke != INVALID_HANDLE_VALUE) CloseHandle(poke);
#endif
    m_pipe.clear();
}

void Channel::set_gate(const std::string& reason)
{
    std::lock_guard<std::mutex> lock(g_gateMutex);
    g_gate = reason;
}

int Channel::pump(const Registry& commands)
{
    int executed = 0;
    for (;;) {
        std::shared_ptr<Pending> job;
        {
            std::lock_guard<std::mutex> lock(g_queueMutex);
            if (g_queue.empty()) break;
            job = g_queue.front();
            g_queue.pop_front();
        }
        std::string gate;
        {
            std::lock_guard<std::mutex> lock(g_gateMutex);
            gate = g_gate;
        }
        Reply reply = gate.empty() ? commands.invoke(job->command, job->args)
                                   : Reply::error(gate);
        {
            std::lock_guard<std::mutex> lock(g_queueMutex);
            job->reply = std::move(reply);
            job->done = true;
        }
        g_queueCv.notify_all();
        ++executed;
    }
    return executed;
}

Channel& channel()
{
    static Channel instance;
    return instance;
}

} // namespace diag

#endif // SR_ENABLE_TEST_HOOKS
