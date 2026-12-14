#ifndef PUBLISHER_ACCEPTANCE_CLI_HPP
#define PUBLISHER_ACCEPTANCE_CLI_HPP

#include "../support.hpp"
#include <cstdlib>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#endif

namespace publisher_acceptance {

struct CliResult {
	int exit_code = -1;
	uint64_t elapsed_milliseconds = 0;
	std::string output;
	std::string error;
};

#ifdef _WIN32
inline std::wstring wide_argument(const std::string &text)
{
	int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		text.c_str(), -1, nullptr, 0);
	if (size <= 0)
		throw std::runtime_error("Cannot decode CLI argument as UTF-8");
	std::wstring result(static_cast<size_t>(size), L'\0');
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(),
		-1, result.data(), size))
		throw std::runtime_error(
			"Cannot convert CLI argument to UTF-16");
	result.pop_back();
	return result;
}

inline std::wstring quoted_argument(const std::string &text)
{
	std::wstring result = L"\"";
	size_t slashes = 0;
	for (wchar_t character : wide_argument(text)) {
		if (character == L'\\') {
			++slashes;
			continue;
		}
		result.append(slashes * (character == L'"' ? 2 : 1), L'\\');
		if (character == L'"')
			result += L'\\';
		result += character;
		slashes = 0;
	}
	result.append(slashes * 2, L'\\');
	return result + L"\"";
}
#endif

inline CliResult run_cli(const std::vector<std::string> &options,
	const std::filesystem::path &directory, const char *executable = nullptr)
{
	if (!executable)
		executable = std::getenv("PUBLISHER_TEST_CLI");
	if (!executable || !*executable)
		throw std::runtime_error(
			"PUBLISHER_TEST_CLI must name the built CLI");
	std::vector<std::string> arguments{executable};
	arguments.insert(arguments.end(), options.begin(), options.end());
	auto output = directory / "cli-stdout";
	auto error = directory / "cli-stderr";
	CliResult result;
	auto started = std::chrono::steady_clock::now();
#ifdef _WIN32
	std::wstring command;
	for (const auto &argument : arguments) {
		if (!command.empty())
			command += L' ';
		command += quoted_argument(argument);
	}
	SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
	HANDLE out = CreateFileW(output.c_str(), GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE, &security, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	HANDLE err = CreateFileW(error.c_str(), GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE, &security, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (out == INVALID_HANDLE_VALUE || err == INVALID_HANDLE_VALUE) {
		if (out != INVALID_HANDLE_VALUE)
			CloseHandle(out);
		if (err != INVALID_HANDLE_VALUE)
			CloseHandle(err);
		throw std::runtime_error("Cannot redirect CLI output");
	}
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	startup.hStdOutput = out;
	startup.hStdError = err;
	PROCESS_INFORMATION process{};
	std::wstring application = wide_argument(executable);
	BOOL created = CreateProcessW(application.c_str(), command.data(),
		nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
		&startup, &process);
	CloseHandle(out);
	CloseHandle(err);
	if (!created)
		throw std::runtime_error("Cannot start publisher CLI");
	CloseHandle(process.hThread);
	DWORD waited = WaitForSingleObject(process.hProcess, 60000);
	if (waited != WAIT_OBJECT_0) {
		TerminateProcess(process.hProcess, 255);
		WaitForSingleObject(process.hProcess, 5000);
		CloseHandle(process.hProcess);
		throw std::runtime_error(
			"CLI did not finish within 60 seconds");
	}
	DWORD code = 0;
	BOOL obtained = GetExitCodeProcess(process.hProcess, &code);
	CloseHandle(process.hProcess);
	if (!obtained)
		throw std::runtime_error("Cannot read CLI exit status");
	result.exit_code = static_cast<int>(code);
#else
	std::vector<char *> argv;
	for (const auto &argument : arguments)
		argv.push_back(const_cast<char *>(argument.c_str()));
	argv.push_back(nullptr);
	int out = open(output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	int err = open(error.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (out < 0 || err < 0) {
		if (out >= 0)
			close(out);
		if (err >= 0)
			close(err);
		throw std::runtime_error("Cannot redirect CLI output");
	}
	pid_t process = fork();
	if (!process) {
		if (dup2(out, STDOUT_FILENO) < 0 ||
			dup2(err, STDERR_FILENO) < 0)
			_exit(127);
		close(out);
		close(err);
		execv(argv[0], argv.data());
		_exit(127);
	}
	close(out);
	close(err);
	if (process < 0)
		throw std::runtime_error("Cannot fork publisher CLI");
	bool exited = false;
	while (!exited) {
		int status = 0;
		pid_t waited = waitpid(process, &status, WNOHANG);
		if (waited == process) {
			result.exit_code = WIFEXITED(status)
				? WEXITSTATUS(status) : 128 + WTERMSIG(status);
			exited = true;
		} else if ((waited < 0 && errno != EINTR) ||
			std::chrono::steady_clock::now() - started >=
				std::chrono::seconds(60)) {
			kill(process, SIGKILL);
			while (waitpid(process, &status, 0) < 0 &&
				errno == EINTR)
				;
			throw std::runtime_error("Cannot finish publisher CLI");
		} else {
			std::this_thread::sleep_for(
				std::chrono::milliseconds(10));
		}
	}
#endif
	auto elapsed = std::chrono::steady_clock::now() - started;
	result.elapsed_milliseconds = static_cast<uint64_t>(
		std::chrono::ceil<std::chrono::milliseconds>(elapsed).count());
	result.output = publisher_test::read(output);
	result.error = publisher_test::read(error);
	return result;
}

}

#endif
