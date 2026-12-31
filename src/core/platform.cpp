#include "wmake.h"

#include <httplib.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <mutex>
#include <thread>
#else
#ifdef __APPLE__
#include <crt_externs.h>
#endif
#include <poll.h> // NOLINT(misc-include-cleaner) -- POSIX poll(2)
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#endif

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace wm {

std::expected<std::string, std::string> read_file(
    const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        return std::unexpected("Failed to open file: " + path.string());
    }
    const auto end_pos = input.tellg();
    if (end_pos >= 0) {
        std::string contents(static_cast<std::size_t>(end_pos), '\0');
        input.seekg(0, std::ios::beg);
        if (!contents.empty()) {
            input.read(contents.data(), end_pos);
            if (!input) {
                return std::unexpected("Failed to read file: " + path.string());
            }
        }
        return contents;
    }
    input.clear();
    input.seekg(0, std::ios::beg);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

std::expected<void, std::string> write_file(
    const std::filesystem::path& path, std::string_view contents)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return std::unexpected("Failed to create directory "
                + path.parent_path().string() + ": " + ec.message());
        }
    }

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return std::unexpected("Failed to write file: " + path.string());
    }

    output.write(
        contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!output) {
        return std::unexpected("Error while writing file: " + path.string());
    }
    return { };
}

std::expected<void, std::string> copy_file_overwrite(
    const std::filesystem::path& src, const std::filesystem::path& dst)
{
    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) {
            return std::unexpected("Failed to create directory "
                + dst.parent_path().string() + ": " + ec.message());
        }
    }

    std::filesystem::copy_file(
        src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return std::unexpected(
            "Failed to copy file " + src.string() + ": " + ec.message());
    }
    return { };
}

bool is_path_within(
    const std::filesystem::path& child, const std::filesystem::path& parent)
{
    const auto norm_parent = parent.lexically_normal();
    const auto norm_child  = child.lexically_normal();
    auto p_it              = norm_parent.begin();
    auto c_it              = norm_child.begin();
    while (p_it != norm_parent.end()) {
        if (p_it->empty() || *p_it == ".") {
            ++p_it;
            continue;
        }
        while (c_it != norm_child.end() && (c_it->empty() || *c_it == ".")) {
            ++c_it;
        }
        if (c_it == norm_child.end() || *c_it != *p_it) {
            return false;
        }
        ++p_it;
        ++c_it;
    }
    return true;
}

std::optional<std::string> get_env(std::string_view key)
{
    if (key.empty()) {
        return std::nullopt;
    }
    const std::string name(key);
#ifdef _WIN32
    char* raw       = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name.c_str()) != 0 || raw == nullptr) {
        return std::nullopt;
    }
    std::string val(raw);
    std::free(raw);
    return val;
#else
    const char* val = std::getenv(name.c_str());
    if (val == nullptr) {
        return std::nullopt;
    }
    return std::string(val);
#endif
}

bool is_interactive_tty() noexcept
{
#ifdef _WIN32
    return (_isatty(_fileno(stdin)) != 0) && (_isatty(_fileno(stdout)) != 0);
#else
    return (isatty(STDIN_FILENO) != 0) && (isatty(STDOUT_FILENO) != 0);
#endif
}

namespace {

    bool stream_is_tty(bool is_err) noexcept
    {
#ifdef _WIN32
        static std::once_flag vt_once;
        std::call_once(vt_once, [] {
            for (const DWORD id : { STD_OUTPUT_HANDLE, STD_ERROR_HANDLE }) {
                HANDLE h   = GetStdHandle(id);
                DWORD mode = 0;
                if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
                    SetConsoleMode(
                        h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
                }
            }
        });
        return _isatty(_fileno(is_err ? stderr : stdout)) != 0;
#else
        return isatty(is_err ? STDERR_FILENO : STDOUT_FILENO) != 0;
#endif
    }

} // namespace

std::string format_brand()
{
    if (stream_is_tty(false)) {
        return "\033[2;4mw\033[0;1;4mM\033[0;1make\033[0m";
    }
    return "wMake";
}

void print_error(std::string_view message)
{
    if (stream_is_tty(true)) {
        std::println(
            stderr, "\033[1;31merror:\033[0m \033[31m{}\033[0m", message);
    } else {
        std::println(stderr, "error: {}", message);
    }
}

void print_warning(std::string_view message)
{
    if (stream_is_tty(true)) {
        std::println(
            stderr, "\033[1;33mwarning:\033[0m \033[33m{}\033[0m", message);
    } else {
        std::println(stderr, "warning: {}", message);
    }
}

void print_ok(std::string_view message)
{
    if (stream_is_tty(false)) {
        std::println("\033[32m✓\033[0m {}", message);
    } else {
        std::println("{}", message);
    }
}

void write_stdout_raw(std::string_view data)
{
#ifdef _WIN32
    if (stream_is_tty(false)) {
        std::print("{}", data);
        return;
    }
    (void)std::fflush(stdout);
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
    if (!data.empty()) {
        (void)std::fwrite(data.data(), 1, data.size(), stdout);
    }
    (void)std::fflush(stdout);
}

#ifdef _WIN32

namespace {

    std::wstring utf8_to_wide(std::string_view input)
    {
        if (input.empty()) {
            return { };
        }
        const int needed = MultiByteToWideChar(CP_UTF8, 0, input.data(),
            static_cast<int>(input.size()), nullptr, 0);
        std::wstring out(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, input.data(),
            static_cast<int>(input.size()), out.data(), needed);
        return out;
    }

    std::wstring quote_win_arg(std::string_view arg)
    {
        const std::wstring w = utf8_to_wide(arg);
        if (!w.empty() && w.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
            return w;
        }

        std::wstring out;
        out.push_back(L'"');
        for (std::size_t i = 0; i < w.size();) {
            std::size_t backslashes = 0;
            while (i < w.size() && w[i] == L'\\') {
                ++backslashes;
                ++i;
            }
            if (i == w.size()) {
                out.append(backslashes * 2, L'\\');
            } else if (w[i] == L'"') {
                out.append(backslashes * 2 + 1, L'\\');
                out.push_back(L'"');
                ++i;
            } else {
                out.append(backslashes, L'\\');
                out.push_back(w[i]);
                ++i;
            }
        }
        out.push_back(L'"');
        return out;
    }

    std::wstring build_win_env_block(const EnvList& overrides)
    {
        std::vector<std::wstring> entries;
        wchar_t* raw = GetEnvironmentStringsW();
        if (raw != nullptr) {
            for (const wchar_t* p = raw; *p != L'\0'; p += std::wcslen(p) + 1) {
                const std::wstring_view entry(p);
                const std::size_t eq         = entry.find(L'=');
                const std::wstring_view name = eq == std::wstring_view::npos
                    ? entry
                    : entry.substr(0, eq);
                bool replaced                = false;
                for (const auto& [k, v] : overrides) {
                    if (_wcsicmp(
                            std::wstring(name).c_str(), utf8_to_wide(k).c_str())
                        == 0) {
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    entries.emplace_back(entry);
                }
            }
            FreeEnvironmentStringsW(raw);
        }

        for (const auto& [k, v] : overrides) {
            entries.push_back(utf8_to_wide(k + "=" + v));
        }

        auto env_name = [](std::wstring_view entry) -> std::wstring_view {
            const std::size_t eq
                = entry.find(L'=', entry.starts_with(L'=') ? 1 : 0);
            return eq == std::wstring_view::npos ? entry : entry.substr(0, eq);
        };
        std::ranges::sort(
            entries, [&](const std::wstring& a, const std::wstring& b) {
                const auto na = env_name(a);
                const auto nb = env_name(b);
                return CompareStringOrdinal(na.data(),
                           static_cast<int>(na.size()), nb.data(),
                           static_cast<int>(nb.size()), TRUE)
                    == CSTR_LESS_THAN;
            });

        std::wstring block;
        for (const std::wstring& e : entries) {
            block.append(e);
            block.push_back(L'\0');
        }
        block.push_back(L'\0');
        return block;
    }

} // namespace

std::expected<std::string, std::string> run_command_capture(
    const std::filesystem::path& cwd, const std::vector<std::string>& args,
    const EnvList& env)
{
    if (args.empty()) {
        return std::unexpected("Cannot run empty command");
    }

    std::vector<std::string> resolved = args;
    if (resolved[0] == "npm" || resolved[0] == "npx") {
        resolved.insert(resolved.begin(), "/C");
        resolved.insert(resolved.begin(), "cmd.exe");
    }

    std::wstring cmdline;
    for (std::size_t i = 0; i < resolved.size(); ++i) {
        if (i > 0) {
            cmdline.push_back(L' ');
        }
        cmdline.append(quote_win_arg(resolved[i]));
    }

    std::wstring env_block;
    void* env_ptr = nullptr;
    DWORD flags   = CREATE_NO_WINDOW;
    if (!env.empty()) {
        env_block = build_win_env_block(env);
        env_ptr   = env_block.data();
        flags |= CREATE_UNICODE_ENVIRONMENT;
    }

    SECURITY_ATTRIBUTES sa { };
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe  = nullptr;
    HANDLE write_pipe = nullptr;
    if (CreatePipe(&read_pipe, &write_pipe, &sa, 0) == 0) {
        return std::unexpected("Failed to create pipe for " + args[0]);
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si { };
    si.cb         = sizeof(si);
    si.dwFlags    = STARTF_USESTDHANDLES;
    si.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = write_pipe;
    si.hStdError  = write_pipe;
    PROCESS_INFORMATION pi { };

    const std::wstring cwd_w = cwd.wstring();
    const BOOL ok
        = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE, flags,
            env_ptr, cwd_w.empty() ? nullptr : cwd_w.c_str(), &si, &pi);
    CloseHandle(write_pipe);
    if (ok == 0) {
        CloseHandle(read_pipe);
        return std::unexpected("Failed to start command: " + args[0]);
    }

    std::string captured;
    std::array<char, 4096> buf { };
    DWORD bytes_read = 0;
    while (ReadFile(read_pipe, buf.data(), static_cast<DWORD>(buf.size()),
               &bytes_read, nullptr)
            != 0
        && bytes_read > 0) {
        captured.append(buf.data(), bytes_read);
    }
    CloseHandle(read_pipe);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exit_code != 0) {
        while (!captured.empty()
            && (captured.back() == '\n' || captured.back() == '\r')) {
            captured.pop_back();
        }
        if (!captured.empty()) {
            return std::unexpected(
                "Command failed (" + args[0] + "):\n" + captured);
        }
        return std::unexpected("Command failed: " + args[0]);
    }
    return captured;
}

#else

namespace {

    char**& current_environ() noexcept
    {
#ifdef __APPLE__
        return *_NSGetEnviron();
#else
        return environ;
#endif
    }

} // namespace

std::expected<std::string, std::string> run_command_capture(
    const std::filesystem::path& cwd, const std::vector<std::string>& args,
    const EnvList& env)
{
    if (args.empty()) {
        return std::unexpected("Cannot run empty command");
    }

    const std::string cwd_str = cwd.string();

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& arg : args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    std::vector<std::string> env_strings;
    std::vector<char*> envp;
    if (!env.empty()) {
        for (char** ep = current_environ(); ep != nullptr && *ep != nullptr;
            ++ep) {
            const std::string_view entry(*ep);
            const std::size_t eq = entry.find('=');
            const std::string_view name
                = eq == std::string_view::npos ? entry : entry.substr(0, eq);
            bool overridden = false;
            for (const auto& [k, v] : env) {
                if (k == name) {
                    overridden = true;
                    break;
                }
            }
            if (!overridden) {
                env_strings.emplace_back(entry);
            }
        }
        for (const auto& [k, v] : env) {
            env_strings.push_back(k + "=" + v);
        }
        envp.reserve(env_strings.size() + 1);
        for (std::string& entry : env_strings) {
            envp.push_back(entry.data());
        }
        envp.push_back(nullptr);
    }

    std::array<int, 2> pipe_fds { -1, -1 };
    if (pipe(pipe_fds.data()) != 0) {
        return std::unexpected("Failed to create pipe for " + args[0]);
    }

    const auto pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return std::unexpected("Failed to fork process for " + args[0]);
    }

    if (pid == 0) {
        close(pipe_fds[0]);
        dup2(pipe_fds[1], STDOUT_FILENO);
        dup2(pipe_fds[1], STDERR_FILENO);
        close(pipe_fds[1]);

        if (chdir(cwd_str.c_str()) != 0) {
            constexpr std::string_view MSG
                = "Failed to change working directory\n";
            const auto written = write(STDERR_FILENO, MSG.data(), MSG.size());
            (void)written;
            _exit(127);
        }

        if (!envp.empty()) {
            current_environ() = envp.data();
        }

        execvp(argv[0], argv.data());
        constexpr std::string_view MSG = "Failed to execute command\n";
        const auto written = write(STDERR_FILENO, MSG.data(), MSG.size());
        (void)written;
        _exit(127);
    }

    close(pipe_fds[1]);
    std::string captured;
    std::array<char, 4096> buf { };
    for (;;) {
        const auto n = read(pipe_fds[0], buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        captured.append(buf.data(), static_cast<std::size_t>(n));
    }
    close(pipe_fds[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return std::unexpected("Failed waiting for command: " + args[0]);
        }
    }

    // NOLINTBEGIN(misc-include-cleaner) -- POSIX wait macros provided by
    // <sys/wait.h>
    const bool exited_ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (!exited_ok) {
        while (!captured.empty()
            && (captured.back() == '\n' || captured.back() == '\r')) {
            captured.pop_back();
        }
        std::string reason;
        if (WIFEXITED(status)) {
            reason = std::format("exit code {}", WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            reason = std::format("signal {}", WTERMSIG(status));
        } else {
            reason = "unknown status";
        }
        // NOLINTEND(misc-include-cleaner)
        if (!captured.empty()) {
            return std::unexpected(std::format(
                "Command failed ({}, {}):\n{}", args[0], reason, captured));
        }
        return std::unexpected(
            std::format("Command failed ({}, {})", args[0], reason));
    }
    return captured;
}

#endif

std::expected<void, std::string> run_command(const std::filesystem::path& cwd,
    const std::vector<std::string>& args, const EnvList& env)
{
    auto res = run_command_capture(cwd, args, env);
    if (!res) {
        return std::unexpected(std::move(res.error()));
    }
    return { };
}

std::expected<std::string, std::string> fetch_url(
    std::string_view url, const HttpHeaders& headers)
{
    if (url.starts_with("http://")) {
        const std::string_view rest = url.substr(7);
        const std::size_t slash     = rest.find('/');
        const std::string host_port(
            slash == std::string_view::npos ? rest : rest.substr(0, slash));
        const std::string path(
            slash == std::string_view::npos ? "/" : rest.substr(slash));
        if (host_port.empty()) {
            return std::unexpected("Invalid URL: " + std::string(url));
        }

        httplib::Client cli("http://" + host_port);
        cli.set_follow_location(true);
        cli.set_connection_timeout(5, 0);
        cli.set_read_timeout(10, 0);

        httplib::Headers req_headers;
        for (const auto& [k, v] : headers) {
            req_headers.emplace(k, v);
        }

        auto res = cli.Get(path, req_headers);
        if (!res) {
            return std::unexpected(
                "HTTP request failed for " + std::string(url));
        }
        if (res->status < 200 || res->status >= 300) {
            return std::unexpected("HTTP " + std::to_string(res->status)
                + " fetching " + std::string(url));
        }
        return res->body;
    }

    if (url.starts_with("https://")) {
        std::vector<std::string> args = { "curl", "-fsSL", "--max-time", "10" };
        for (const auto& [k, v] : headers) {
            args.emplace_back("-H");
            args.push_back(k + ": " + v);
        }
        args.emplace_back(url);
        return run_command_capture(".", args);
    }

    return std::unexpected("Unsupported URL scheme: " + std::string(url));
}

namespace {

    std::string hash_cache_key(std::string_view seed)
    {
        std::uint64_t h1 = 14695981039346656037ULL;
        std::uint64_t h2 = 1099511628211ULL ^ 0x9e3779b97f4a7c15ULL;
        for (const unsigned char ch : seed) {
            h1 ^= ch;
            h1 *= 1099511628211ULL;
            h2 ^= static_cast<std::uint64_t>(ch) + 0x9e3779b97f4a7c15ULL
                + (h2 << 6) + (h2 >> 2);
        }
        return std::format("{:016x}{:016x}", h1, h2);
    }

    std::shared_ptr<std::mutex> cache_mutex_for(const std::string& key)
    {
        static std::mutex g_table_mutex;
        static StringMap<std::shared_ptr<std::mutex>> g_key_mutexes;
        std::scoped_lock lock(g_table_mutex);
        auto& ptr = g_key_mutexes[key];
        if (!ptr) {
            ptr = std::make_shared<std::mutex>();
        }
        return ptr;
    }

    std::expected<std::string, std::string> run_cached(std::string_view label,
        std::string_view key_seed, const std::filesystem::path& cache_dir,
        std::size_t max_age_seconds, bool offline,
        const std::function<std::expected<std::string, std::string>()>& produce)
    {
        if (!offline && max_age_seconds == 0) {
            return produce();
        }

        const std::string key             = hash_cache_key(key_seed);
        const std::filesystem::path entry = cache_dir / (key + ".cache");
        const auto entry_mtx              = cache_mutex_for(entry.string());
        std::scoped_lock lock(*entry_mtx);

        std::error_code ec;
        const bool has_file = std::filesystem::exists(entry, ec)
            && std::filesystem::is_regular_file(entry, ec);

        if (offline) {
            if (has_file) {
                return read_file(entry);
            }
            return std::unexpected(
                std::format("Offline mode: no cached response for '{}' in "
                            "'{}'.",
                    label, cache_dir.string()));
        }

        if (has_file) {
            const auto mtime = std::filesystem::last_write_time(entry, ec);
            if (!ec) {
                const auto now = std::filesystem::file_time_type::clock::now();
                const auto age = now >= mtime
                    ? std::chrono::duration_cast<std::chrono::seconds>(
                          now - mtime)
                    : std::chrono::seconds { 0 };
                if (age.count() < static_cast<std::int64_t>(max_age_seconds)) {
                    auto cached = read_file(entry);
                    if (cached.has_value()) {
                        return cached;
                    }
                }
            }
        }

        auto produced = produce();
        if (!produced) {
            return produced;
        }

        const auto tmp = cache_dir / (key + ".tmp");
        if (write_file(tmp, *produced).has_value()) {
            std::filesystem::rename(tmp, entry, ec);
            if (ec) {
                ec.clear();
                if (!write_file(entry, *produced).has_value()) {
                    ec.clear();
                }
                std::filesystem::remove(tmp, ec);
            }
        }
        return produced;
    }

    std::expected<std::string, std::string> run_shell_stdout(
        const std::filesystem::path& cwd, std::string_view cmd,
        const EnvList& env)
    {
        if (cmd.empty()) {
            return std::unexpected("Cannot run empty command");
        }

#ifdef _WIN32
        std::wstring cmdline = L"cmd.exe /C " + utf8_to_wide(cmd);

        std::wstring env_block;
        void* env_ptr = nullptr;
        DWORD flags   = CREATE_NO_WINDOW;
        if (!env.empty()) {
            env_block = build_win_env_block(env);
            env_ptr   = env_block.data();
            flags |= CREATE_UNICODE_ENVIRONMENT;
        }

        SECURITY_ATTRIBUTES sa { };
        sa.nLength        = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE out_r = nullptr;
        HANDLE out_w = nullptr;
        HANDLE err_r = nullptr;
        HANDLE err_w = nullptr;
        if (CreatePipe(&out_r, &out_w, &sa, 0) == 0) {
            return std::unexpected("Failed to create stdout pipe");
        }
        if (CreatePipe(&err_r, &err_w, &sa, 0) == 0) {
            CloseHandle(out_r);
            CloseHandle(out_w);
            return std::unexpected("Failed to create stderr pipe");
        }
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si { };
        si.cb         = sizeof(si);
        si.dwFlags    = STARTF_USESTDHANDLES;
        si.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = out_w;
        si.hStdError  = err_w;
        PROCESS_INFORMATION pi { };

        const std::wstring cwd_w = cwd.wstring();
        const BOOL ok = CreateProcessW(nullptr, cmdline.data(), nullptr,
            nullptr, TRUE, flags, env_ptr,
            cwd_w.empty() ? nullptr : cwd_w.c_str(), &si, &pi);
        CloseHandle(out_w);
        CloseHandle(err_w);
        if (ok == 0) {
            CloseHandle(out_r);
            CloseHandle(err_r);
            return std::unexpected("Failed to start shell command");
        }

        std::string stdout_buf;
        std::string stderr_buf;
        {
            std::jthread err_reader([&] {
                std::array<char, 4096> buf { };
                DWORD n = 0;
                while (ReadFile(err_r, buf.data(),
                           static_cast<DWORD>(buf.size()), &n, nullptr)
                        != 0
                    && n > 0) {
                    stderr_buf.append(buf.data(), n);
                }
            });
            std::array<char, 4096> buf { };
            DWORD n = 0;
            while (ReadFile(out_r, buf.data(), static_cast<DWORD>(buf.size()),
                       &n, nullptr)
                    != 0
                && n > 0) {
                stdout_buf.append(buf.data(), n);
            }
        }
        CloseHandle(out_r);
        CloseHandle(err_r);

        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        if (exit_code != 0) {
            std::string detail = !stderr_buf.empty() ? stderr_buf : stdout_buf;
            while (!detail.empty()
                && (detail.back() == '\n' || detail.back() == '\r')) {
                detail.pop_back();
            }
            if (!detail.empty()) {
                return std::unexpected(std::format(
                    "Command failed (exit code {}):\n{}", exit_code, detail));
            }
            return std::unexpected(
                std::format("Command failed (exit code {})", exit_code));
        }
        return stdout_buf;
#else
        std::error_code ec;
        const std::filesystem::path abs_cwd = cwd.empty()
            ? std::filesystem::current_path(ec)
            : std::filesystem::absolute(cwd, ec);
        const std::string cwd_str = ec ? std::string(".") : abs_cwd.string();

        std::string cmd_str(cmd);
        std::array<char*, 4> argv {
            const_cast<char*>("sh"),
            const_cast<char*>("-c"),
            cmd_str.data(),
            nullptr,
        };

        std::vector<std::string> env_strings;
        std::vector<char*> envp;
        if (!env.empty()) {
            if (char** cur = current_environ(); cur != nullptr) {
                for (char** p = cur; *p != nullptr; ++p) {
                    const std::string_view entry(*p);
                    const std::size_t eq         = entry.find('=');
                    const std::string_view ename = eq == std::string_view::npos
                        ? entry
                        : entry.substr(0, eq);
                    bool replaced                = false;
                    for (const auto& [k, v] : env) {
                        if (k == ename) {
                            replaced = true;
                            break;
                        }
                    }
                    if (!replaced) {
                        env_strings.emplace_back(entry);
                    }
                }
            }
            for (const auto& [k, v] : env) {
                env_strings.push_back(k + "=" + v);
            }
            envp.reserve(env_strings.size() + 1);
            for (std::string& entry : env_strings) {
                envp.push_back(entry.data());
            }
            envp.push_back(nullptr);
        }

        std::array<int, 2> out_fds { -1, -1 };
        std::array<int, 2> err_fds { -1, -1 };
        if (pipe(out_fds.data()) != 0) {
            return std::unexpected("Failed to create stdout pipe");
        }
        if (pipe(err_fds.data()) != 0) {
            close(out_fds[0]);
            close(out_fds[1]);
            return std::unexpected("Failed to create stderr pipe");
        }

        const auto pid = fork();
        if (pid < 0) {
            close(out_fds[0]);
            close(out_fds[1]);
            close(err_fds[0]);
            close(err_fds[1]);
            return std::unexpected("Failed to fork shell process");
        }

        if (pid == 0) {
            close(out_fds[0]);
            close(err_fds[0]);
            dup2(out_fds[1], STDOUT_FILENO);
            dup2(err_fds[1], STDERR_FILENO);
            close(out_fds[1]);
            close(err_fds[1]);

            if (chdir(cwd_str.c_str()) != 0) {
                constexpr std::string_view MSG
                    = "Failed to change working directory\n";
                const auto w = write(STDERR_FILENO, MSG.data(), MSG.size());
                (void)w;
                _exit(127);
            }
            if (!envp.empty()) {
                current_environ() = envp.data();
            }
            execvp("sh", argv.data());
            constexpr std::string_view MSG = "Failed to execute sh\n";
            const auto w = write(STDERR_FILENO, MSG.data(), MSG.size());
            (void)w;
            _exit(127);
        }

        close(out_fds[1]);
        close(err_fds[1]);

        std::string stdout_buf;
        std::string stderr_buf;
        // NOLINTBEGIN(misc-include-cleaner) -- POSIX poll(2) in <poll.h>
        std::array<pollfd, 2> pfds {
            pollfd { out_fds[0], POLLIN, 0 },
            pollfd { err_fds[0], POLLIN, 0 },
        };
        int open_count = 2;
        std::array<char, 4096> buf { };

        while (open_count > 0) {
            const int rc = poll(pfds.data(), pfds.size(), -1);
            if (rc < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            for (std::size_t idx = 0; idx < 2; ++idx) {
                if (pfds[idx].fd < 0
                    || (pfds[idx].revents & (POLLIN | POLLHUP | POLLERR))
                        == 0) {
                    continue;
                }
                const auto n = read(pfds[idx].fd, buf.data(), buf.size());
                if (n > 0) {
                    (idx == 0 ? stdout_buf : stderr_buf)
                        .append(buf.data(), static_cast<std::size_t>(n));
                } else if (n == 0 || errno != EINTR) {
                    close(pfds[idx].fd);
                    pfds[idx].fd = -1;
                    --open_count;
                }
            }
        }
        // NOLINTEND(misc-include-cleaner)
        if (pfds[0].fd >= 0) {
            close(pfds[0].fd);
        }
        if (pfds[1].fd >= 0) {
            close(pfds[1].fd);
        }

        int status = 0;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                return std::unexpected("Failed waiting for shell command");
            }
        }

        // NOLINTBEGIN(misc-include-cleaner) -- POSIX wait macros in
        // <sys/wait.h>
        const bool exited_ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (!exited_ok) {
            std::string detail = !stderr_buf.empty() ? stderr_buf : stdout_buf;
            while (!detail.empty()
                && (detail.back() == '\n' || detail.back() == '\r')) {
                detail.pop_back();
            }
            std::string reason;
            if (WIFEXITED(status)) {
                reason = std::format("exit code {}", WEXITSTATUS(status));
            } else if (WIFSIGNALED(status)) {
                reason = std::format("signal {}", WTERMSIG(status));
            } else {
                reason = "unknown status";
            }
            // NOLINTEND(misc-include-cleaner)
            if (!detail.empty()) {
                return std::unexpected(
                    std::format("Command failed ({}):\n{}", reason, detail));
            }
            return std::unexpected(std::format("Command failed ({})", reason));
        }
        return stdout_buf;
#endif
    }

} // namespace

std::expected<std::string, std::string> fetch_url_cached(std::string_view url,
    const std::filesystem::path& cache_dir, std::size_t max_age_seconds,
    bool offline, const HttpHeaders& headers)
{
    std::string key_seed("url:");
    key_seed.append(url);
    for (const auto& [k, v] : headers) {
        key_seed.push_back('\0');
        key_seed.append(k);
        key_seed.push_back(':');
        key_seed.append(v);
    }
    return run_cached(url, key_seed, cache_dir, max_age_seconds, offline,
        [url, &headers] { return fetch_url(url, headers); });
}

std::expected<std::string, std::string> exec_shell_cached(std::string_view cmd,
    const std::filesystem::path& cwd, const EnvList& env,
    const std::filesystem::path& cache_dir, std::size_t max_age_seconds,
    bool offline)
{
    std::string key_seed("exec:");
    key_seed.append(cmd);
    return run_cached(cmd, key_seed, cache_dir, max_age_seconds, offline,
        [&cwd, cmd, &env] { return run_shell_stdout(cwd, cmd, env); });
}

} // namespace wm
